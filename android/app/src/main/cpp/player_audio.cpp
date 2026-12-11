// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "player_audio.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <android/log.h>
#include <cstring>
#include <ctime>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "MLVCam", __VA_ARGS__)

namespace mlvcam::app {
namespace {

int64_t Now() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

}  // namespace

PlayerAudio::~PlayerAudio() {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (feeder_.joinable()) feeder_.join();
    if (stream_) {
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
    }
}

bool PlayerAudio::open(const Reader& reader) {
    const auto& w = reader.wavi();
    if (!reader.hasWavi() || reader.audio().empty() || (w.bitsPerSample != 16 && w.bitsPerSample != 24) || w.channels < 1 ||
        w.channels > 2 || !w.samplingRate)
        return false;
    bytes_ = w.bitsPerSample / 8;   // (24-bit played as 16)
    reader_ = &reader;
    rate_ = int(w.samplingRate);
    channels_ = w.channels;
    blocks_ = reader.audio();
    std::sort(blocks_.begin(), blocks_.end(), [](const Reader::Data& a, const Reader::Data& b) { return a.number < b.number; });
    for (const auto& b : blocks_) {
        blockStart_.push_back(total_);
        total_ += b.size / (bytes_ * channels_);
    }

    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSampleRate(b, rate_);
    AAudioStreamBuilder_setChannelCount(b, channels_);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_MOVIE);
    AAudioStreamBuilder_setDataCallback(b, &PlayerAudio::Callback, this);
    const aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream_);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        LOGI("play: no sound out: %s", AAudio_convertResultToText(r));
        stream_ = nullptr;
        return false;
    }
    if (AAudioStream_getSampleRate(stream_) != rate_ || AAudioStream_getChannelCount(stream_) != channels_) {
        LOGI("play: sound out at %d Hz x %d, not the recording's", AAudioStream_getSampleRate(stream_), AAudioStream_getChannelCount(stream_));
        AAudioStream_close(stream_);
        stream_ = nullptr;
        return false;
    }
    ring_.assign(size_t(kRing) * channels_, 0);
    feeder_ = std::thread(&PlayerAudio::Feed, this);
    LOGI("play: sound %d Hz x %d, %.2f s in %zu blocks", rate_, channels_, double(total_) / rate_, blocks_.size());
    return true;
}

bool PlayerAudio::Read(int64_t from, int64_t count, int16_t* out) {
    std::vector<uint8_t> data;
    while (count > 0) {
        size_t k = size_t(std::upper_bound(blockStart_.begin(), blockStart_.end(), from) - blockStart_.begin());
        if (k == 0 || from >= total_) {   // (past the end: silence)
            std::fill_n(out, size_t(count) * channels_, int16_t(0));
            return true;
        }
        --k;
        if (!reader_->readData(blocks_[k], data, nullptr)) return false;
        const int64_t inBlock = int64_t(data.size()) / (bytes_ * channels_);
        const int64_t at = from - blockStart_[k], n = std::min(count, inBlock - at);
        if (n <= 0) return false;
        if (bytes_ == 2) {
            std::memcpy(out, data.data() + size_t(at) * 2 * channels_, size_t(n) * 2 * channels_);
        } else {
            // 24-bit little-endian: its top 16 bits
            const uint8_t* p = data.data() + size_t(at) * 3 * channels_;
            for (int64_t i = 0; i < n * channels_; ++i, p += 3) out[i] = int16_t(uint16_t(p[1] | p[2] << 8));
        }
        out += n * channels_;
        from += n;
        count -= n;
    }
    return true;
}

void PlayerAudio::Feed() {
    constexpr int64_t kChunk = 4096;
    std::vector<int16_t> buf(size_t(kChunk) * channels_);
    std::unique_lock<std::mutex> lk(mutex_);
    while (!quit_) {
        const int64_t read = readPos_.load(), write = std::max(writePos_.load(), read);
        const int64_t count = std::min(kChunk, kRing - (write - read));
        if (!playing_ || count < kChunk / 4 || write >= total_) {
            cv_.wait_for(lk, std::chrono::milliseconds(20));   // (the callback takes it away: no notice of it)
            continue;
        }
        const int64_t gen = generation_;
        lk.unlock();
        // (the sound unreadable there, a damaged file: silence, and on: not read again and again)
        if (!Read(write, count, buf.data())) std::fill(buf.begin(), buf.end(), int16_t(0));
        lk.lock();
        if (gen != generation_) continue;   // (a new start meanwhile)
        for (int64_t i = 0; i < count; ++i)
            std::memcpy(&ring_[size_t((write + i) % kRing) * channels_], &buf[size_t(i) * channels_], size_t(channels_) * 2);
        writePos_.store(write + count);
    }
}

aaudio_data_callback_result_t PlayerAudio::Callback(AAudioStream*, void* self, void* data, int32_t frames) {
    auto* a = static_cast<PlayerAudio*>(self);
    auto* out = static_cast<int16_t*>(data);
    const int c = a->channels_;
    const int64_t pos = a->readPos_.load(), have = std::clamp<int64_t>(a->writePos_.load() - pos, 0, frames);
    for (int64_t i = 0; i < have; ++i) std::memcpy(out + i * c, &a->ring_[size_t((pos + i) % kRing) * c], size_t(c) * 2);
    std::fill(out + have * c, out + int64_t(frames) * c, int16_t(0));   // (not there yet: silence, the clock goes on)
    // the volume (a boost saturating at full scale), the meters' peaks after it, then the mute
    const float g = a->volume_.load();
    const bool muted = a->muted_.load();
    float top[2] = {0, 0};
    bool over[2] = {false, false};
    for (int64_t i = 0; i < have; ++i)
        for (int k = 0; k < c; ++k) {
            const float x = float(out[i * c + k]) * g;
            const float m = std::fabs(x);
            const int ch = std::min(k, 1);
            if (m > top[ch]) top[ch] = m;
            if (m > 32767.0f) over[ch] = true;
            out[i * c + k] = muted ? int16_t(0) : int16_t(std::clamp(std::lround(x), -32768L, 32767L));
        }
    for (int k = 0; k < 2; ++k) {
        const int p = int(std::min(top[k] * 32.0f, 2.0e9f));   // (full scale: 1 << 20)
        int was = a->peak_[k].load();
        while (p > was && !a->peak_[k].compare_exchange_weak(was, p)) {}
        if (over[k]) a->clip_[k].store(true);
    }
    a->readPos_.store(pos + frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

int PlayerAudio::peaks(double db[2], bool clipped[2]) {
    if (!stream_) return 0;
    for (int k = 0; k < 2; ++k) {
        const int p = peak_[k].exchange(0);
        db[k] = p > 0 ? 20.0 * std::log10(p / double(1 << 20)) : -100.0;
        clipped[k] = clip_[k].exchange(false);
    }
    if (channels_ < 2) db[1] = db[0], clipped[1] = clipped[0];
    return channels_;
}

void PlayerAudio::start(int64_t from) {
    if (!stream_) return;
    stop();
    from = std::clamp<int64_t>(from, 0, total_);
    {
        std::lock_guard<std::mutex> lk(mutex_);
        ++generation_;
        // the first quarter second in place before the stream asks for it
        const int64_t first = std::min<int64_t>(rate_ / 4, total_ - from);
        std::vector<int16_t> buf(size_t(std::max<int64_t>(first, 0)) * channels_);
        if (first > 0 && Read(from, first, buf.data()))
            for (int64_t i = 0; i < first; ++i)
                std::memcpy(&ring_[size_t((from + i) % kRing) * channels_], &buf[size_t(i) * channels_], size_t(channels_) * 2);
        readPos_.store(from);
        writePos_.store(from + std::max<int64_t>(first, 0));
        base_.store(from);
        startFrames_.store(AAudioStream_getFramesWritten(stream_));
        startNs_ = Now();
        playing_ = true;
    }
    cv_.notify_all();
    AAudioStream_requestStart(stream_);
}

void PlayerAudio::stop() {
    if (!stream_ || !playing_) return;
    playing_ = false;
    AAudioStream_requestPause(stream_);
    aaudio_stream_state_t state = AAUDIO_STREAM_STATE_UNINITIALIZED;
    AAudioStream_waitForStateChange(stream_, AAUDIO_STREAM_STATE_PAUSING, &state, 200'000'000);
    AAudioStream_requestFlush(stream_);
}

int64_t PlayerAudio::position() const {
    if (!stream_ || !playing_) return -1;
    int64_t frame = 0, ns = 0;
    const int64_t now = Now();
    // a timestamp of this start's (one from before it, as AAudio may give at first, would put the
    // clock far ahead): the frame heard at `ns`, on to now (a little at most)
    if (AAudioStream_getTimestamp(stream_, CLOCK_MONOTONIC, &frame, &ns) == AAUDIO_OK && ns >= startNs_ &&
        frame >= startFrames_.load())
        return base_.load() + (frame - startFrames_.load()) + std::clamp<int64_t>(now - ns, 0, 200'000'000) * rate_ / 1000000000;
    return base_.load();   // (none yet: nothing heard yet)
}

}  // namespace mlvcam::app
