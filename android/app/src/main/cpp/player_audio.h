// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A recording's sound played back (AAudio), and the clock the player's pictures follow. The sound
// is the AUDF blocks' PCM end to end, on the video's timeline: sample n at n / rate after the first
// frame (doc/MLV-PHONE.md). A thread of its own reads it ahead into a ring; the stream's callback
// takes it from there, silence where it isn't there yet (the clock goes on regardless); at the
// volume set (a gain: above 1 a boost, saturating), its peaks after the volume kept for the meters
// (the clipped too), muted or not.
#pragma once

#include "mlv/mlv_reader.h"

#include <aaudio/AAudio.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace mlvcam::app {

class PlayerAudio {
public:
    ~PlayerAudio();
    // The recording's sound (false: none, or no output)
    bool open(const Reader& reader);
    // Plays from sample `from` (stopping what played)
    void start(int64_t from);
    void stop();
    // The sample heard now (the first until the stream says; -1: not playing)
    int64_t position() const;
    int rate() const { return rate_; }
    int channels() const { return channels_; }
    // `gain`: 1 as recorded, above 1 a boost (to 4); muted: nothing heard, the meters still measure
    void setVolume(float gain, bool muted) {
        volume_.store(gain < 0 ? 0.0f : gain > 4 ? 4.0f : gain);
        muted_.store(muted);
    }
    // The peaks since the last call, after the volume: each channel's in dBFS (over 0 with a boost;
    // -100: silence) into db, whether any sample went over full scale into clipped; the channels
    // (0: none)
    int peaks(double db[2], bool clipped[2]);

private:
    static aaudio_data_callback_result_t Callback(AAudioStream* s, void* self, void* data, int32_t frames);
    void Feed();
    bool Read(int64_t from, int64_t count, int16_t* out);   // samples from the recording

    const Reader* reader_ = nullptr;
    AAudioStream* stream_ = nullptr;
    int rate_ = 48000, channels_ = 2;
    std::vector<Reader::Data> blocks_;   // AUDF, in order
    std::vector<int64_t> blockStart_;    // each one's first sample
    int64_t total_ = 0;                  // samples in all

    // the ring: samples by their absolute number (slot n % size)
    static constexpr int64_t kRing = 1 << 16;   // samples (~1.4 s at 48 kHz)
    std::vector<int16_t> ring_;
    int bytes_ = 2;   // (a sample's in the file: 2 or 3)
    std::atomic<int64_t> readPos_{0}, writePos_{0};   // next to play, next to read in
    std::atomic<int64_t> base_{0}, startFrames_{0};   // the first sample, the stream's frames before it
    std::atomic<bool> playing_{false};
    std::atomic<float> volume_{1.0f};
    std::atomic<bool> muted_{false};
    // (the largest magnitude since peaks() last took them, after the volume, of full scale as
    // 1 << 20; whether one went over full scale)
    std::atomic<int> peak_[2] = {0, 0};
    std::atomic<bool> clip_[2] = {false, false};
    int64_t startNs_ = 0;   // (when it started: older timestamps are the last start's)

    std::thread feeder_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false;
    int64_t generation_ = 0;   // (a new start: the feeder starts over)
};

}  // namespace mlvcam::app
