// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "rec/sound.h"

#include <algorithm>
#include <cmath>

namespace mlvcam {

void SoundAligner::reset(int rate, int channels, int64_t toleranceNs, size_t maxEarlyFrames) {
    rate_ = rate > 0 ? rate : 48000;
    channels_ = channels > 0 ? channels : 1;
    tolerance_ = toleranceNs;
    maxEarly_ = maxEarlyFrames ? maxEarlyFrames : size_t(rate_) * 2;
    started_ = false;
    start_ = 0;
    position_ = 0;
    out_.clear();
    early_.clear();
    earlyFrames_ = 0;
    silence_ = skipped_ = 0;
    corrections_ = 0;
}

void SoundAligner::push(const int32_t* pcm, size_t frames, int64_t timeNs) {
    if (!frames) return;
    if (!started_) {
        // kept a while (the first frame may come a little after the sound of its time)
        early_.push_back({std::vector<int32_t>(pcm, pcm + frames * size_t(channels_)), timeNs});
        earlyFrames_ += frames;
        while (earlyFrames_ > maxEarly_ && early_.size() > 1) {
            earlyFrames_ -= early_.front().pcm.size() / size_t(channels_);
            early_.pop_front();
        }
        return;
    }
    Place(pcm, frames, timeNs);
}

void SoundAligner::start(int64_t timeNs) {
    if (started_) return;
    started_ = true;
    start_ = timeNs;
    std::deque<Early> early;
    early.swap(early_);
    earlyFrames_ = 0;
    for (const Early& e : early) Place(e.pcm.data(), e.pcm.size() / size_t(channels_), e.timeNs);
}

void SoundAligner::Silence(size_t frames) {
    out_.insert(out_.end(), frames * size_t(channels_), int32_t(0));
    position_ += frames;
}

void SoundAligner::Place(const int32_t* pcm, size_t frames, int64_t timeNs) {
    // where the chunk's first sample belongs on the timeline
    const int64_t at = int64_t(std::llround(double(timeNs - start_) * rate_ / 1e9));
    const int64_t off = at - int64_t(position_);
    const int64_t tol = std::max<int64_t>(1, int64_t(double(tolerance_) * rate_ / 1e9));
    size_t skip = 0;
    if (position_ == 0 && out_.empty()) {
        // the first sound: from the timeline's start exactly
        if (off > 0) Silence(size_t(off));
        else skip = size_t(-off);
        if (skip >= frames) return;
    } else if (off > tol) {
        Silence(size_t(off));
        silence_ += uint64_t(off);
        ++corrections_;
    } else if (off < -tol) {
        skip = std::min(frames, size_t(-off));
        skipped_ += skip;
        ++corrections_;
        if (skip >= frames) return;
    }
    const int32_t* p = pcm + skip * size_t(channels_);
    out_.insert(out_.end(), p, p + (frames - skip) * size_t(channels_));
    position_ += frames - skip;
}

void SoundAligner::take(int32_t* dst, size_t frames) {
    const size_t n = std::min(frames, ready()) * size_t(channels_);
    std::copy_n(out_.begin(), n, dst);
    out_.erase(out_.begin(), out_.begin() + std::ptrdiff_t(n));
}

void SoundAligner::finish(int64_t endNs) {
    if (!started_) start(endNs);  // (no frames: no sound)
    const uint64_t end = uint64_t(std::max<int64_t>(0, std::llround(double(endNs - start_) * rate_ / 1e9)));
    if (position_ < end) {
        Silence(size_t(end - position_));
    } else if (position_ > end) {
        const size_t cut = size_t(std::min<uint64_t>(position_ - end, ready()));
        out_.resize(out_.size() - cut * size_t(channels_));
        position_ -= cut;
    }
}

}  // namespace mlvcam
