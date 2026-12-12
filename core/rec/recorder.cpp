// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "rec/recorder.h"

#include "mlv/frame_encoder.h"
#include "rec/bayer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/uio.h>
#ifdef __linux__
#include <sched.h>
#endif

namespace mlvcam {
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
    if (info.width < 2 || info.height < 2 || (info.width & 1) || (info.height & 1) || (config_.bin != 1 && config_.bin != 2)) {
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
    if (info.audioChannels > 0 && info.audioBits != 16 && info.audioBits != 24) {
        ring_.reset();
        staging_.clear();
        if (error) *error = "sound: 16 or 24 bits";
        return false;
    }
    if (info.audioChannels > 0) {
        soundBlockFrames_ = size_t(std::max(1, info.audioRate * std::max(10, config_.soundBlockMs) / 1000));
        const size_t bytes = writer_->slotCapacity(writer_->layoutAudio(), soundBlockFrames_ * size_t(info.audioChannels) * size_t(info.audioBits / 8));
        void* s = nullptr;
        if (posix_memalign(&s, align, bytes) != 0) {
            ring_.reset();
            staging_.clear();
            if (error) *error = "out of memory";
            return false;
        }
        soundSlot_ = std::unique_ptr<uint8_t, void (*)(void*)>(static_cast<uint8_t*>(s), std::free);
        soundScratch_.resize(soundBlockFrames_ * size_t(info.audioChannels));
    }
    {
        std::lock_guard<std::mutex> lk(soundMutex_);
        sound_.reset(info.audioRate, std::max(1, info.audioChannels), config_.soundToleranceNs);
        soundDone_ = info.audioChannels <= 0;
    }
    soundNumber_ = 0;
    soundWritten_ = 0;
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
    lastTimestamp_ = -1;
    stopping_ = false;
    ringHead_ = ringUsed_ = 0;
    ringBlocks_.clear();
    allocTurn_ = 0;
    encoded_.clear();
    writerStop_ = false;
    writerTotal_ = 0;
    captured_ = dropped_ = written_ = withoutMeta_ = bytes_ = encodeNs_ = encodedN_ = 0;
    copyNs_ = copyMaxNs_ = copyN_ = ringCopyNs_ = writeNs_ = writes_ = writeBytes_ = 0;
    for (int i = 0; i < RecorderStats::kCpus; ++i) encodedOn_[i] = encodeNsOn_[i] = 0;
    failed_ = false;
    errorText_.clear();
    running_ = true;

    int n = config_.encoderThreads;
    if (n <= 0) n = std::clamp(int(std::thread::hardware_concurrency()) - 2, 1, 6);
    for (int i = 0; i < n; ++i) encoders_.emplace_back(&Recorder::EncoderLoop, this);
    encoderCount_ = n;   // (kept for the stats after stop)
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
    const int64_t c0 = SteadyNs();
    if (config_.bin == 2) binBayer2x2(data, stride, info.width, info.height, top, dst);
    else copyClipped(data, stride, info.width, info.height, top, dst);
    const uint64_t copyNs = uint64_t(SteadyNs() - c0);
    copyNs_ += copyNs;
    ++copyN_;
    for (uint64_t m = copyMaxNs_; copyNs > m && !copyMaxNs_.compare_exchange_weak(m, copyNs);) {}
    bool first = false;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (firstTimestamp_ < 0) {
            firstTimestamp_ = sensorTimestampNs;
            first = true;
        }
        lastTimestamp_ = std::max(lastTimestamp_, sensorTimestampNs);
        const int64_t rel = sensorTimestampNs - firstTimestamp_;
        ready_.push_back({accepted_++, sensorTimestampNs, SteadyNs(), uint64_t(rel > 0 ? rel / 1000 : 0), buffer});
    }
    readyCv_.notify_all();
    if (first) {
        std::lock_guard<std::mutex> lk(soundMutex_);
        if (!soundDone_) sound_.start(sensorTimestampNs);
    }
    return true;
}

void Recorder::pushSound(const int32_t* pcm, size_t frames, int64_t timeNs) {
    if (!running_) return;
    std::lock_guard<std::mutex> lk(soundMutex_);
    if (!soundDone_) sound_.push(pcm, frames, timeNs);
}

void Recorder::WriteSound(bool all) {
    if (!soundSlot_ || failed_) return;
    const int channels = config_.info.audioChannels;
    const Writer::Slot slot = writer_->layoutAudio();
    for (;;) {
        size_t n;
        uint64_t at;
        {
            std::lock_guard<std::mutex> lk(soundMutex_);
            if (!sound_.started()) return;
            n = std::min(sound_.ready(), soundBlockFrames_);
            if (!n || (!all && n < soundBlockFrames_)) return;
            at = sound_.position() - sound_.ready();
            sound_.take(soundScratch_.data(), n);
        }
        uint8_t* p = soundSlot_.get();
        // (a last block short of the size: silence after the sound)
        const size_t samples = soundBlockFrames_ * size_t(channels);
        std::fill(soundScratch_.begin() + std::ptrdiff_t(n * size_t(channels)), soundScratch_.end(), int32_t(0));
        // little-endian, as WAV: 24-bit as they are, or 16-bit rounded
        uint8_t* o = p + slot.payloadOffset;
        size_t bytes;
        if (config_.info.audioBits == 24) {
            for (size_t i = 0; i < samples; ++i, o += 3) {
                const int32_t v = std::clamp(soundScratch_[i], -(1 << 23), (1 << 23) - 1);
                o[0] = uint8_t(v), o[1] = uint8_t(v >> 8), o[2] = uint8_t(v >> 16);
            }
            bytes = samples * 3;
        } else {
            for (size_t i = 0; i < samples; ++i, o += 2) {
                const int32_t v = std::clamp((soundScratch_[i] + 128) >> 8, -32768, 32767);
                o[0] = uint8_t(v), o[1] = uint8_t(v >> 8);
            }
            bytes = samples * 2;
        }
        const uint64_t us = at * 1'000'000 / uint64_t(config_.info.audioRate);
        const size_t total = writer_->finishAudio(p, slot, soundNumber_, us, bytes);
        std::string err;
        if (!sink_.write(p, total, 0, 1, &err)) {
            Fail(err);
            return;
        }
        ++soundNumber_;
        soundWritten_ += soundBlockFrames_;
        bytes_ += total;
    }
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
                if (meta.size() > config_.maxMetaBytes) {   // (still: none, rather than past the slot)
                    meta.clear();
                    ++withoutMeta_;
                }
            }
        } else {
            ++withoutMeta_;
        }
        const bool pfrm = !meta.empty();
        int32_t roll, pitch;
        if (config_.level && meta.size() + sizeof(mlv_elvl_hdr_t) <= config_.maxMetaBytes && config_.level(s.timestamp, roll, pitch))
            Writer::level(roll, pitch, s.timeUs, meta);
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
            if (pfrm) e.pfrmNumberAt = recordBodyOffset(info.metaForm);
        }
        const uint64_t ns = uint64_t(SteadyNs() - t0);
        encodeNs_ += ns;
        ++encodedN_;
#ifdef __linux__
        const int cpu = sched_getcpu();   // (where it ended: the system may move a thread)
        if (cpu >= 0 && cpu < RecorderStats::kCpus) {
            ++encodedOn_[cpu];
            encodeNsOn_[cpu] += ns;
        }
#endif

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
        if (e.ok) {
            const int64_t r0 = SteadyNs();
            std::memcpy(ring_.get() + e.at, scratch.data(), total);  // (its room is this frame's alone)
            ringCopyNs_ += uint64_t(SteadyNs() - r0);
        }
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
            const int64_t w0 = SteadyNs();
            const bool ok = sink_.write(parts.data(), int(parts.size()), frames, 0, &err);
            writeNs_ += uint64_t(SteadyNs() - w0);
            ++writes_;
            writeBytes_ += bytes;
            if (ok) {
                written_ += frames;
                bytes_ += bytes;
            } else {
                Fail(err);
            }
            if (config_.testWriteDelayMs) std::this_thread::sleep_for(std::chrono::milliseconds(config_.testWriteDelayMs));
        }
        WriteSound(false);
        {
            std::lock_guard<std::mutex> lk(ringMutex_);
            for (const Encoded& e : run)
                if (e.ok) RingGive();
        }
        next += run.size();
        ringCv_.notify_all();
    }
    WriteSound(true);   // (finished by stop(): to the last frame's end)
}

bool Recorder::stop(std::string* error) {
    if (!running_) {
        if (error) *error = "not recording";
        return false;
    }
    uint64_t total;
    int64_t first, last;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        stopping_ = true;
        total = accepted_;
        first = firstTimestamp_;
        last = lastTimestamp_;
    }
    {
        // the sound to the last frame's end (a frame's time after its timestamp)
        std::lock_guard<std::mutex> lk(soundMutex_);
        if (!soundDone_ && first >= 0) {
            const RecordingInfo& i = config_.info;
            const int64_t frameNs = i.fpsNum ? int64_t(1e9 * i.fpsDen / i.fpsNum) : 0;
            sound_.finish(last + frameNs);
        }
        soundDone_ = true;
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
    soundSlot_.reset();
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
    s.encoders = encoderCount_;
    const uint64_t copies = copyN_, writes = writes_;
    s.copyMs = copies ? double(copyNs_) / copies / 1e6 : 0;
    s.copyMaxMs = copyMaxNs_ / 1e6;
    s.ringCopyMs = n ? double(ringCopyNs_) / n / 1e6 : 0;
    s.writes = writes;
    s.writeMs = writes ? double(writeNs_) / writes / 1e6 : 0;
    s.writeMBs = writeNs_ ? double(writeBytes_) / (writeNs_ / 1e9) / 1e6 : 0;
    for (int i = 0; i < RecorderStats::kCpus; ++i) {
        s.encodedOn[i] = encodedOn_[i];
        s.encodeMsOn[i] = encodedOn_[i] ? double(encodeNsOn_[i]) / encodedOn_[i] / 1e6 : 0;
    }
    s.soundFrames = soundWritten_;
    {
        std::lock_guard<std::mutex> lk(soundMutex_);
        s.soundSilence = sound_.silenceFrames();
        s.soundSkipped = sound_.skippedFrames();
        s.soundCorrections = sound_.corrections();
    }
    s.failed = failed_;
    return s;
}

std::string stageSummary(const RecorderStats& s) {
    char b[256];
    std::snprintf(b, sizeof b, "copy %.1f ms (max %.1f), encode %.1f ms x %d threads, ring copy %.2f ms, write %.1f ms x %llu at %.0f MB/s;",
                  s.copyMs, s.copyMaxMs, s.encodeMs, s.encoders, s.ringCopyMs, s.writeMs, (unsigned long long)s.writes, s.writeMBs);
    std::string out = b;
    out += " encoded on cpu";
    for (int i = 0; i < RecorderStats::kCpus; ++i)
        if (s.encodedOn[i]) {
            std::snprintf(b, sizeof b, " %d: %llu at %.1f ms,", i, (unsigned long long)s.encodedOn[i], s.encodeMsOn[i]);
            out += b;
        }
    if (out.back() == ',') out.pop_back();
    return out;
}

}  // namespace mlvcam
