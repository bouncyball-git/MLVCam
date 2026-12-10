// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// Sound on the video's timeline: its sample 0 at the first frame's sensor timestamp, sample n at
// n / rate after it, as a player puts them (the frames at their timestamps). The sound comes in
// chunks, each with its first sample's capture time on the frames' clock (Android: CLOCK_BOOTTIME
// for a camera of REALTIME timestamps; AAudio's getTimestamp gives it). A chunk where the sound so
// far puts it within `tolerance` is just appended (the two clocks drift a few ppm: the sound is
// moved back to its place in one step as the drift passes the tolerance); one further on (sound
// lost: an input overrun) has silence before it; one earlier on has its overlap skipped. Sound
// before the first frame is left out; at the end the sound is cut or padded with silence to the
// last frame's end.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace mlvcam {

class SoundAligner {
public:
    SoundAligner() = default;
    void reset(int rate, int channels, int64_t toleranceNs = 5'000'000, size_t maxEarlyFrames = 0);

    // `frames` sample frames (interleaved, `channels` a frame), the first one captured at `timeNs`
    void push(const int32_t* pcm, size_t frames, int64_t timeNs);
    // The first video frame's timestamp: the timeline's start (sound pushed before it waits)
    void start(int64_t timeNs);
    bool started() const { return started_; }
    // Sample frames on the timeline, ready (from position() - ready() on)
    size_t ready() const { return out_.size() / size_t(channels_); }
    // Takes `frames` of them (no more than ready()) into `dst`
    void take(int32_t* dst, size_t frames);
    // The end: the timeline `endNs` long from start() (what is ready cut or padded to it, as far as
    // it can be: sound taken stays)
    void finish(int64_t endNs);

    uint64_t position() const { return position_; }     // sample frames on the timeline so far
    uint64_t silenceFrames() const { return silence_; }  // put in for sound missing
    uint64_t skippedFrames() const { return skipped_; }  // left out as overlapping (not the lead-in)
    int corrections() const { return corrections_; }     // chunks moved

private:
    void Place(const int32_t* pcm, size_t frames, int64_t timeNs);
    void Silence(size_t frames);

    int rate_ = 48000, channels_ = 2;
    int64_t tolerance_ = 5'000'000;
    size_t maxEarly_ = 0;
    bool started_ = false;
    int64_t start_ = 0;
    uint64_t position_ = 0;  // the next sample frame's place on the timeline
    std::deque<int32_t> out_;
    struct Early {
        std::vector<int32_t> pcm;
        int64_t timeNs;
    };
    std::deque<Early> early_;  // before start()
    size_t earlyFrames_ = 0;
    uint64_t silence_ = 0, skipped_ = 0;
    int corrections_ = 0;
};

}  // namespace mlvcam
