// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "sound_input.h"

#include <android/log.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "MLVCam", __VA_ARGS__)

namespace mlvcam::app {

static int64_t Ns(clockid_t c) {
    timespec ts;
    clock_gettime(c, &ts);
    return int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

bool SoundInput::start(int rate, int channels, clockid_t clock, bool processed, int deviceId, Sink sink, std::string* error) {
    stop();
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) {
        if (error) *error = "no AAudio";
        return false;
    }
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    if (deviceId > 0) AAudioStreamBuilder_setDeviceId(b, deviceId);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);   // (headroom for our gain)
    AAudioStreamBuilder_setSampleRate(b, rate);
    AAudioStreamBuilder_setChannelCount(b, channels);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    // (low latency: its sound in a few ms, where the ordinary path takes some 300; the meter's)
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setInputPreset(b, processed ? AAUDIO_INPUT_PRESET_CAMCORDER : AAUDIO_INPUT_PRESET_UNPROCESSED);
    AAudioStreamBuilder_setBufferCapacityInFrames(b, rate / 2);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream_);
    if (r != AAUDIO_OK && !processed) {
        // (no unprocessed source here: Android's processing, then)
        LOGI("sound: no unprocessed source (%s): processed", AAudio_convertResultToText(r));
        processed = true;
        AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_CAMCORDER);
        r = AAudioStreamBuilder_openStream(b, &stream_);
    }
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        stream_ = nullptr;
        if (error) *error = std::string("can't open the microphone: ") + AAudio_convertResultToText(r);
        return false;
    }
    // (the buffer all it may hold: the thread late a while, nothing lost)
    AAudioStream_setBufferSizeInFrames(stream_, AAudioStream_getBufferCapacityInFrames(stream_));
    rate_ = AAudioStream_getSampleRate(stream_);
    channels_ = AAudioStream_getChannelCount(stream_);
    if (AAudioStream_getFormat(stream_) != AAUDIO_FORMAT_PCM_FLOAT || channels_ < 1 || channels_ > 2) {
        if (error) *error = "the microphone's format isn't float mono or stereo";
        AAudioStream_close(stream_);
        stream_ = nullptr;
        return false;
    }
    if (AAudioStream_requestStart(stream_) != AAUDIO_OK) {
        if (error) *error = "can't start the microphone";
        AAudioStream_close(stream_);
        stream_ = nullptr;
        return false;
    }
    clock_ = clock;
    sink_ = std::move(sink);
    quit_ = false;
    overruns_ = 0;
    thread_ = std::thread(&SoundInput::Loop, this);
    LOGI("sound: %d Hz, %d channel(s), buffer %d of %d frames, %s (preset %d), device %d (asked %d)", rate_, channels_,
         AAudioStream_getBufferSizeInFrames(stream_), AAudioStream_getBufferCapacityInFrames(stream_), processed ? "processed" : "unprocessed",
         int(AAudioStream_getInputPreset(stream_)), int(AAudioStream_getDeviceId(stream_)), deviceId);
    return true;
}

void SoundInput::stop() {
    if (!stream_) return;
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    AAudioStream_requestStop(stream_);
    AAudioStream_close(stream_);
    stream_ = nullptr;
    peak_ = 0;
}

int SoundInput::takeMeterDb(double* db) {
    if (!stream_) return 0;
    for (int c = 0; c < channels_ && c < 2; ++c) {
        const int p = meterPeak_[c].exchange(0);
        db[c] = p > 0 ? 20 * std::log10(p / 8388608.0) : -99;
    }
    return channels_;
}

double SoundInput::takePeakDb() {
    const int p = peak_.exchange(0);
    return p > 0 ? 20 * std::log10(p / 8388608.0) : -99;
}

void SoundInput::Loop() {
    const int chunk = rate_ / 100;
    std::vector<float> in(size_t(chunk) * size_t(channels_));
    std::vector<int32_t> buf(in.size());
    // the capture time of a frame position: from AAudio's latest (position, time) pair
    bool haveRef = false;
    int64_t refPos = 0, refTime = 0;
    int32_t xruns = AAudioStream_getXRunCount(stream_);
    while (!quit_) {
        const aaudio_result_t n = AAudioStream_read(stream_, in.data(), chunk, 100'000'000);
        if (n < 0) {
            LOGI("sound: read: %s", AAudio_convertResultToText(n));
            break;
        }
        if (n == 0) continue;
        // (its times asked on CLOCK_MONOTONIC: the low-latency path gives them on it whatever is
        // asked; to the camera's clock by the clocks' difference now)
        int64_t pos, t;
        if (AAudioStream_getTimestamp(stream_, CLOCK_MONOTONIC, &pos, &t) == AAUDIO_OK) {
            haveRef = true;
            refPos = pos;
            refTime = t + (clock_ == CLOCK_MONOTONIC ? 0 : Ns(clock_) - Ns(CLOCK_MONOTONIC));
        }
        const int32_t x = AAudioStream_getXRunCount(stream_);
        if (x != xruns) {
            overruns_ += uint64_t(x - xruns);
            xruns = x;
        }
        // our gain, then over -1 dBFS a soft knee to full scale (no hard clip), then 24-bit
        const float g = gain_;
        constexpr float kKnee = 0.891f;   // -1 dBFS
        for (int i = 0; i < n * channels_; ++i) {
            float v = in[size_t(i)] * g;
            const float a = std::fabs(v);
            if (a > kKnee) v = std::copysign(kKnee + (1 - kKnee) * std::tanh((a - kKnee) / (1 - kKnee)), v);
            buf[size_t(i)] = int32_t(std::lrint(std::clamp(v, -1.0f, 1.0f) * 8388607.0f));
        }
        int peak = 0, ch[2] = {0, 0};
        for (int i = 0; i < n * channels_; ++i) {
            const int a = std::abs(int(buf[size_t(i)]));
            int& c = ch[(i % channels_) & 1];
            c = std::max(c, a);
        }
        peak = std::max(ch[0], ch[1]);
        if (peak > peak_) peak_ = peak;
        for (int c = 0; c < channels_ && c < 2; ++c)
            if (ch[c] > meterPeak_[c]) meterPeak_[c] = ch[c];
        // (no time yet, as the stream starts: the chunk is left out)
        if (!haveRef || !sink_) continue;
        const int64_t start = AAudioStream_getFramesRead(stream_) - n;   // the chunk's first frame
        const int64_t timeNs = refTime + (start - refPos) * 1'000'000'000 / rate_;
        sink_(buf.data(), size_t(n), timeNs);
    }
}

}  // namespace mlvcam::app
