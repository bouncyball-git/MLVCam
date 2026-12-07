// SPDX-License-Identifier: GPL-2.0-or-later
#include "rec/recorder.h"

#include "mlv/frame_encoder.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sys/uio.h>

namespace mlvrec {
namespace {

int64_t SteadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Put32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }

constexpr size_t kVidfNumberAt = 16;  // VIDF's frameNumber (after type, size, timestamp)

}  // namespace

Recorder::Recorder() = default;

Recorder::~Recorder() {
    if (running_) stop(nullptr);
}

bool Recorder::start(const std::string& path, const RecorderConfig& config, std::string* error) {
    if (running_) {
        if (error) *error = "already recording";
        return false;
    }
    config_ = config;
    const RecordingInfo& info = config_.info;
    if (info.width < 2 || info.height < 2 || (info.width & 1) || (info.height & 1)) {
        if (error) *error = "bad frame size";
        return false;
    }
    writer_ = std::make_unique<Writer>(info, config_.hasCamera ? &config_.camera : nullptr);
    const size_t align = writer_->info().blockAlign;
    const size_t slot = writer_->slotCapacity(writer_->layoutVideo(config_.maxMetaBytes), writer_->maxFrameBytes());
    if (config_.ringBytes < 2 * slot) config_.ringBytes = 2 * slot;
    ringSize_ = (config_.ringBytes + align - 1) / align * align;

    // the memory first (a recording that can't have it doesn't start)
    try {
        staging_.assign(size_t(std::max(2, config_.stagingFrames)), std::vector<uint16_t>(size_t(info.width) * info.height));
    } catch (const std::bad_alloc&) {
        if (error) *error = "not enough memory for the staging buffers";
        return false;
    }
    void* mem = nullptr;
    if (posix_memalign(&mem, align, ringSize_) != 0) {
        staging_.clear();
        if (error) *error = "not enough memory for the buffer (" + std::to_string(ringSize_ >> 20) + " MB)";
        return false;
    }
    ring_ = std::unique_ptr<uint8_t, void (*)(void*)>(static_cast<uint8_t*>(mem), std::free);
    if (!sink_.open(path, *writer_, config_.file, error)) {
        ring_.reset();
        staging_.clear();
        return false;
    }

    freeStaging_.clear();
    for (int i = 0; i < int(staging_.size()); ++i) freeStaging_.push_back(i);
    ready_.clear();
    meta_.clear();
    accepted_ = 0;
    firstTimestamp_ = -1;
    stopping_ = false;
    ringHead_ = ringUsed_ = 0;
    ringBlocks_.clear();
    allocTurn_ = 0;
    encoded_.clear();
    writerStop_ = false;
    writerTotal_ = 0;
    captured_ = dropped_ = written_ = withoutMeta_ = bytes_ = encodeNs_ = encodedN_ = 0;
    failed_ = false;
    errorText_.clear();
    running_ = true;

    int n = config_.encoderThreads;
    if (n <= 0) n = std::clamp(int(std::thread::hardware_concurrency()) - 2, 1, 6);
    for (int i = 0; i < n; ++i) encoders_.emplace_back(&Recorder::EncoderLoop, this);
    writerThread_ = std::thread(&Recorder::WriterLoop, this);
    return true;
}

bool Recorder::pushFrame(const uint16_t* data, size_t stride, int64_t sensorTimestampNs) {
    if (!running_) return false;
    const RecordingInfo& info = config_.info;
    int buffer;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (stopping_) return false;
        ++captured_;
        if (freeStaging_.empty() || failed_) {
            ++dropped_;
            return false;
        }
        buffer = freeStaging_.back();
        freeStaging_.pop_back();
    }
    // the copy outside the lock (the encoders go on meanwhile), every value within the bit depth
    // (a sensor's values above its white level would break the stream: LJ92's precision, the packing)
    uint16_t* dst = staging_[size_t(buffer)].data();
    const uint16_t top = uint16_t((1u << info.bitsPerPixel) - 1);
    for (int y = 0; y < info.height; ++y) {
        const uint16_t* src = data + size_t(y) * stride;
        uint16_t* out = dst + size_t(y) * info.width;
        for (int x = 0; x < info.width; ++x) out[x] = std::min(src[x], top);   // (vectorized: a copy's speed)
    }
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (firstTimestamp_ < 0) firstTimestamp_ = sensorTimestampNs;
        const int64_t rel = sensorTimestampNs - firstTimestamp_;
        ready_.push_back({accepted_++, sensorTimestampNs, SteadyNs(), uint64_t(rel > 0 ? rel / 1000 : 0), buffer});
    }
    readyCv_.notify_all();
    return true;
}

void Recorder::pushMetadata(const PhoneFrame& meta) {
    if (!running_) return;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        meta_[meta.sensorTimestamp] = meta;
        while (meta_.size() > 256) meta_.erase(meta_.begin());  // (results of frames never seen)
    }
    readyCv_.notify_all();
}

void Recorder::Fail(const std::string& what) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (errorText_.empty()) errorText_ = what;
    }
    failed_ = true;
    ringCv_.notify_all();
}

size_t Recorder::RingTake(size_t bytes) {
    if (bytes > ringSize_) return SIZE_MAX;
    if (ringBlocks_.empty()) {
        ringHead_ = 0;
    } else {
        const size_t tail = ringBlocks_.front().first;
        if (ringHead_ > tail) {
            // used: tail .. head; free: head .. end, then 0 .. tail
            if (ringSize_ - ringHead_ < bytes) {
                if (tail < bytes) return SIZE_MAX;
                ringHead_ = 0;  // (the end left unused until the ring comes round)
            }
        } else if (tail - ringHead_ < bytes) {  // wrapped: free head .. tail
            return SIZE_MAX;
        }
    }
    const size_t at = ringHead_;
    ringHead_ += bytes;
    ringUsed_ += bytes;
    ringBlocks_.emplace_back(at, bytes);
    return at;
}

void Recorder::RingGive() {
    ringUsed_ -= ringBlocks_.front().second;
    ringBlocks_.pop_front();
}

void Recorder::EncoderLoop() {
    const RecordingInfo& info = writer_->info();
    FrameEncoder encoder(*writer_);
    const size_t maxFrame = writer_->maxFrameBytes();
    std::vector<uint8_t> scratch(writer_->slotCapacity(writer_->layoutVideo(config_.maxMetaBytes), maxFrame));
    std::vector<uint8_t> meta;
    for (;;) {
        // the oldest frame, with its result or once it has waited long enough
        Staged s;
        PhoneFrame pf;
        bool haveMeta = false;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            for (;;) {
                if (ready_.empty()) {
                    if (stopping_) return;
                    readyCv_.wait(lk);
                    continue;
                }
                const Staged& f = ready_.front();
                auto it = meta_.find(f.timestamp);
                const int64_t now = SteadyNs(), deadline = f.arrivedNs + config_.metaWaitNs;
                // Android's results come in frame order: one for a later frame says this one's won't
                const bool none = it == meta_.end() && !meta_.empty() && meta_.rbegin()->first > f.timestamp;
                if (it != meta_.end() || none || now >= deadline) {
                    s = f;
                    ready_.pop_front();
                    if (it != meta_.end()) {
                        pf = std::move(it->second);
                        haveMeta = true;
                    }
                    meta_.erase(meta_.begin(), meta_.upper_bound(s.timestamp));  // (none older is needed)
                    break;
                }
                readyCv_.wait_for(lk, std::chrono::nanoseconds(deadline - now));
            }
        }

        // its PFRM, data and headers in the scratch slot
        const int64_t t0 = SteadyNs();
        meta.clear();
        if (haveMeta) {
            writer_->frameMeta(pf, s.timeUs, meta);
            if (meta.size() > config_.maxMetaBytes) {  // a map too large for the room: without it
                pf.flags &= ~uint32_t(PhoneFrame::kShading | PhoneFrame::kShadingSameAsPrevious);
                pf.shading.clear();
                writer_->frameMeta(pf, s.timeUs, meta);
            }
        } else {
            ++withoutMeta_;
        }
        const Writer::Slot slot = writer_->layoutVideo(meta.size());
        const lj92::Image image{staging_[size_t(s.buffer)].data(), info.width, info.height, size_t(info.width), info.bitsPerPixel};
        const size_t bytes = failed_ ? 0 : encoder.encode(image, scratch.data() + slot.payloadOffset, maxFrame);
        {
            std::lock_guard<std::mutex> lk(mutex_);
            freeStaging_.push_back(s.buffer);
        }
        Encoded e;
        size_t total = 0;
        if (bytes) {
            total = writer_->finishVideo(scratch.data(), slot, meta.empty() ? nullptr : meta.data(), 0, s.timeUs, bytes);
            e.ok = true;
            e.bytes = total;
            e.vidfAt = slot.vidfOffset;
            if (!meta.empty()) e.pfrmNumberAt = recordBodyOffset(info.metaForm);
        }
        encodeNs_ += uint64_t(SteadyNs() - t0);
        ++encodedN_;

        // room in the ring, in the frames' order
        {
            std::unique_lock<std::mutex> lk(ringMutex_);
            ringCv_.wait(lk, [&] { return allocTurn_ == s.seq; });
            if (e.ok) {
                for (;;) {
                    if (failed_) {
                        e.ok = false;
                        break;
                    }
                    const size_t at = RingTake(total);
                    if (at != SIZE_MAX) {
                        e.at = at;
                        break;
                    }
                    ringCv_.wait(lk);
                }
            }
            ++allocTurn_;
        }
        ringCv_.notify_all();
        if (e.ok) std::memcpy(ring_.get() + e.at, scratch.data(), total);  // (its room is this frame's alone)
        {
            std::lock_guard<std::mutex> lk(ringMutex_);
            encoded_[s.seq] = e;
        }
        encodedCv_.notify_all();
    }
}

void Recorder::WriterLoop() {
    uint64_t next = 0;
    uint32_t number = 0;
    std::vector<iovec> parts;
    std::vector<Encoded> run;
    for (;;) {
        run.clear();
        {
            std::unique_lock<std::mutex> lk(ringMutex_);
            encodedCv_.wait(lk, [&] { return encoded_.count(next) || (writerStop_ && next >= writerTotal_); });
            if (!encoded_.count(next)) break;  // all written
            // a run: the frames encoded from `next` on, up to a write's bytes
            size_t bytes = 0;
            for (auto it = encoded_.find(next); it != encoded_.end() && it->first == next + run.size(); it = encoded_.find(next + run.size())) {
                if (!run.empty() && bytes + it->second.bytes > config_.maxWriteBytes) break;
                bytes += it->second.bytes;
                run.push_back(it->second);
                encoded_.erase(it);
            }
        }
        // numbered as they go out; the frames side by side in the ring are one part
        parts.clear();
        uint32_t frames = 0;
        uint64_t bytes = 0;
        for (const Encoded& e : run) {
            if (!e.ok) {
                ++dropped_;
                continue;
            }
            uint8_t* p = ring_.get() + e.at;
            Put32(p + e.vidfAt + kVidfNumberAt, number);
            if (e.pfrmNumberAt != SIZE_MAX) Put32(p + e.pfrmNumberAt, number);
            ++number;
            ++frames;
            bytes += e.bytes;
            if (!parts.empty() && static_cast<uint8_t*>(parts.back().iov_base) + parts.back().iov_len == p) parts.back().iov_len += e.bytes;
            else parts.push_back({p, e.bytes});
        }
        if (frames && !failed_) {
            std::string err;
            if (sink_.write(parts.data(), int(parts.size()), frames, 0, &err)) {
                written_ += frames;
                bytes_ += bytes;
            } else {
                Fail(err);
            }
            if (config_.testWriteDelayMs) std::this_thread::sleep_for(std::chrono::milliseconds(config_.testWriteDelayMs));
        }
        {
            std::lock_guard<std::mutex> lk(ringMutex_);
            for (const Encoded& e : run)
                if (e.ok) RingGive();
        }
        next += run.size();
        ringCv_.notify_all();
    }
}

bool Recorder::stop(std::string* error) {
    if (!running_) {
        if (error) *error = "not recording";
        return false;
    }
    uint64_t total;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        stopping_ = true;
        total = accepted_;
    }
    readyCv_.notify_all();
    for (auto& t : encoders_) t.join();
    encoders_.clear();
    {
        std::lock_guard<std::mutex> lk(ringMutex_);
        writerStop_ = true;
        writerTotal_ = total;
    }
    encodedCv_.notify_all();
    writerThread_.join();

    uint32_t flags = 0;
    if (dropped_) flags |= MLV_FILE_FLAG_DROPPED_FRAMES;
    if (failed_) flags |= MLV_FILE_FLAG_STOPPED_BY_ERROR;
    std::string err;
    if (!sink_.close(flags, &err)) Fail(err);
    running_ = false;
    staging_.clear();
    ring_.reset();
    if (failed_) {
        std::lock_guard<std::mutex> lk(mutex_);
        if (error) *error = errorText_;
        return false;
    }
    return true;
}

RecorderStats Recorder::stats() const {
    RecorderStats s;
    s.captured = captured_;
    s.dropped = dropped_;
    s.written = written_;
    s.withoutMeta = withoutMeta_;
    s.bytes = bytes_;
    {
        std::lock_guard<std::mutex> lk(ringMutex_);
        s.ringUsed = ringUsed_;
        s.ringSize = ringSize_;
    }
    {
        std::lock_guard<std::mutex> lk(mutex_);
        s.stagingSize = int(staging_.size());
        s.stagingUsed = s.stagingSize - int(freeStaging_.size());
        s.errorText = errorText_;
    }
    const uint64_t n = encodedN_;
    s.encodeMs = n ? double(encodeNs_) / n / 1e6 : 0;
    s.failed = failed_;
    return s;
}

}  // namespace mlvrec
