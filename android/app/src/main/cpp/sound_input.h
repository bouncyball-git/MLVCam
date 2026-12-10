// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The microphone (AAudio): sound in 10 ms chunks on a thread of its own, each with its first
// sample's capture time on a given clock (the camera's: CLOCK_BOOTTIME for REALTIME timestamps),
// to a sink; its level (the peak lately) for the meter. Taken as float, unprocessed (the
// microphone as it is: no automatic gain, no noise suppression) or as Android processes it for
// a camcorder; our gain on it (dB), a soft limiter over -1 dBFS, then 24-bit values (in 32 bits).
#pragma once

#include <aaudio/AAudio.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <functional>
#include <string>
#include <thread>

namespace mlvcam::app {

class SoundInput {
public:
    using Sink = std::function<void(const int32_t* pcm, size_t frames, int64_t timeNs)>;
    ~SoundInput() { stop(); }

    // `channels`: 2 asked for (the phone may give 1); false: no microphone (or no permission)
    // `deviceId`: the input (Android's AudioDeviceInfo id; 0: Android's choice)
    bool start(int rate, int channels, clockid_t clock, bool processed, int deviceId, Sink sink, std::string* error);
    // (at once, a recording's too)
    void setGainDb(float db) { gain_ = std::pow(10.0f, db / 20); }
    void stop();
    bool running() const { return stream_ != nullptr; }
    int rate() const { return rate_; }
    int channels() const { return channels_; }
    // The loudest sample since the last call, dBFS (-99: silence, or not running)
    double takePeakDb();
    // The meter's: each channel's loudest sample since its last call, dBFS (-99: silence); the
    // channels (0: not running). Apart from takePeakDb's: the meter reads it each screen frame.
    int takeMeterDb(double* db);
    uint64_t overruns() const { return overruns_; }   // times the input lost sound (AAudio's xruns)

private:
    void Loop();

    AAudioStream* stream_ = nullptr;
    int rate_ = 48000, channels_ = 2;
    clockid_t clock_ = CLOCK_BOOTTIME;
    Sink sink_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<int> peak_{0};
    std::atomic<int> meterPeak_[2] = {0, 0};
    std::atomic<uint64_t> overruns_{0};
    std::atomic<float> gain_{1.0f};
};

}  // namespace mlvcam::app
