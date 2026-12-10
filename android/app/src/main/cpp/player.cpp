// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "player.h"

#include "mlv/mlv_blocks.h"

#include <algorithm>
#include <android/log.h>
#include <chrono>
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

Player::~Player() {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    for (auto& t : workers_) t.join();
    if (presenter_.joinable()) presenter_.join();
    if (window_) ANativeWindow_release(window_);
}

bool Player::open(const std::string& path, std::string* error, const std::function<int(const std::string&)>& openFile) {
    if (!(openFile ? reader_.open(path, openFile, error, false) : reader_.open(path, error, false))) return false;
    if (reader_.frames().empty()) {
        if (error) *error = "no frames";
        return false;
    }
    const auto& rawi = reader_.rawi();
    const auto& mlvi = reader_.mlvi();
    info_.width = rawi.xRes;
    info_.height = rawi.yRes;
    info_.bits = rawi.raw_info.bits_per_pixel;
    info_.frames = int(reader_.frames().size());
    info_.fps = mlvi.sourceFpsDenom ? double(mlvi.sourceFpsNom) / mlvi.sourceFpsDenom : 30.0;
    if (info_.fps > 0) frameNs_ = int64_t(1e9 / info_.fps);
    info_.codec = (mlvi.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92) ? (reader_.curve().empty() ? "LJ92" : "LJ92 lossy") : "uncompressed";
    info_.camera = reader_.hasCamera() ? reader_.camera().model + " " + reader_.camera().cameraId : "";
    info_.version.assign(reinterpret_cast<const char*>(mlvi.versionString),
                         strnlen(reinterpret_cast<const char*>(mlvi.versionString), sizeof mlvi.versionString));
    info_.sound = reader_.hasWavi() && !reader_.audio().empty();
    for (const auto& f : reader_.frames()) frameUs_.push_back(int64_t(f.timestamp) - int64_t(reader_.frames()[0].timestamp));
    sound_ = info_.sound && audio_.open(reader_);
    const play::Look l = play::makeLook(reader_.camera(), reader_.frameMetaNearest(0), info_.width, info_.height, info_.bits);
    play::pictureSize(l, info_.width, info_.height, &info_.pictureWidth, &info_.pictureHeight);
    play::fullPictureSize(l, info_.width, info_.height, &fullWidth_, &fullHeight_);

    const int cores = int(std::thread::hardware_concurrency());
    const int n = std::clamp(cores - 2, 2, 6);
    ahead_ = 2 * n;
    for (int i = 0; i < n; ++i) workers_.emplace_back(&Player::Worker, this);
    presenter_ = std::thread(&Player::Presenter, this);
    LOGI("play %s: %dx%d %s, %d frames at %.3f fps, %d decoders", path.c_str(), info_.width, info_.height, info_.codec.c_str(),
         info_.frames, info_.fps, n);
    return true;
}

void Player::Worker() {
    std::vector<uint16_t> raw;
    const int rotation =
        play::makeLook(reader_.camera(), reader_.frameMetaNearest(0), info_.width, info_.height, info_.bits).rotation;   // (one for all)
    for (;;) {
        int index = -1;
        bool full = false;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            cv_.wait(lk, [&] {
                if (quit_) return true;
                // paused on a frame: it at full size, first
                if (!playing_ && !showNeeded_ && shown_ >= 0 && shown_ == target_ && fullFrame_ != shown_ && !fullBusy_) {
                    index = shown_;
                    full = true;
                    return true;
                }
                const int end = std::min(target_ + ahead_, info_.frames);
                for (int i = target_; i < end; ++i)
                    if (!ready_.count(i) && !making_.count(i)) {
                        index = i;
                        return true;
                    }
                return false;
            });
            if (quit_) return;
            if (full) {
                fullBusy_ = true;
            } else {
                making_.insert(index);
            }
        }
        if (full) {
            MakeFull(index);
            continue;
        }
        const int64_t t0 = Now();
        auto pic = std::make_shared<Picture>();
        std::string err;
        if (reader_.readFrame(size_t(index), raw, &err)) {
            play::Look l = play::makeLook(reader_.camera(), reader_.frameMetaNearest(uint32_t(index)), info_.width, info_.height, info_.bits);
            l.rotation = rotation;
            pic->width = info_.pictureWidth;
            pic->height = info_.pictureHeight;
            pic->rgba.resize(size_t(pic->width) * pic->height);
            play::renderHalf(raw.data(), info_.width, info_.height, l, pic->rgba.data(), info_.pictureWidth);
        } else {
            LOGI("play: frame %d: %s", index, err.c_str());   // (an empty picture: skipped)
        }
        const double ms = (Now() - t0) / 1e6;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            making_.erase(index);
            if (index >= target_ && index < target_ + ahead_) ready_[index] = std::move(pic);
            decodeMs_ = decodeMs_ > 0 ? decodeMs_ * 0.9 + ms * 0.1 : ms;
        }
        cv_.notify_all();
    }
}

// A picture to the window, mutex_ let go while it's drawn (a seek meanwhile: the caller sees
// target_ moved)
void Player::Show(const std::shared_ptr<Picture>& p, std::unique_lock<std::mutex>& lk) {
    lk.unlock();
    {
        std::lock_guard<std::mutex> wl(windowMutex_);
        Draw(*p);
        if (!p->rgba.empty()) last_ = p;
    }
    lk.lock();
}

void Player::Draw(const Picture& p) {
    if (!window_ || p.rgba.empty()) return;
    if (p.width != windowWidth_ || p.height != windowHeight_) {   // (half or full: the buffers' size)
        ANativeWindow_setBuffersGeometry(window_, p.width, p.height, WINDOW_FORMAT_RGBA_8888);
        windowWidth_ = p.width;
        windowHeight_ = p.height;
    }
    ANativeWindow_Buffer b;
    if (ANativeWindow_lock(window_, &b, nullptr) != 0) return;
    const int w = std::min(p.width, int(b.width)), h = std::min(p.height, int(b.height));
    for (int y = 0; y < h; ++y)
        std::memcpy(static_cast<uint32_t*>(b.bits) + size_t(y) * b.stride, p.rgba.data() + size_t(y) * p.width, size_t(w) * 4);
    ANativeWindow_unlockAndPost(window_);
}

int64_t Player::SampleOf(int frame) const {
    return frameUs_[size_t(std::clamp(frame, 0, info_.frames - 1))] * audio_.rate() / 1000000;
}

void Player::StartSound() {
    if (sound_ && playing_) audio_.start(SampleOf(target_));
}

// Playing with sound: the frame of the sample heard now; one not decoded by its time is skipped
// (the decoders go on from the one wanted)
void Player::PresentWithSound(std::unique_lock<std::mutex>& lk) {
    const int64_t pos = audio_.position();
    const int64_t nowUs = pos < 0 ? frameUs_[size_t(target_)] : pos * 1000000 / audio_.rate();
    const int want = int(std::upper_bound(frameUs_.begin(), frameUs_.end(), nowUs) - frameUs_.begin()) - 1;
    if (want > target_ && shown_ == target_) {   // (the next one's time: on)
        target_ = std::min(want, info_.frames - 1);
        ready_.erase(ready_.begin(), ready_.lower_bound(target_));
        cv_.notify_all();
    } else if (want > target_ + 1) {   // (behind: skip to it)
        target_ = want;
        ready_.erase(ready_.begin(), ready_.lower_bound(target_));
        cv_.notify_all();
    }
    auto it = ready_.find(target_);
    if (shown_ != target_ && it != ready_.end()) {
        const int64_t now = Now();
        const int frame = target_;
        const std::shared_ptr<Picture> p = it->second;   // (a copy: ready_ may drop it meanwhile)
        Show(p, lk);
        fullShown_ = false;
        shown_ = frame;
        shownTimes_.push_back(now);
        if (shownTimes_.size() > 64) shownTimes_.erase(shownTimes_.begin());
        if (target_ != frame || quit_ || !playing_) return;   // (moved, paused or ended meanwhile)
    }
    if (shown_ == target_ && target_ + 1 >= info_.frames) {   // (the end)
        playing_ = false;
        audio_.stop();
        return;
    }
    // until the next frame's time (or a decoder's frame)
    const int64_t nextUs = target_ + 1 < info_.frames ? frameUs_[size_t(target_) + 1] : nowUs + 10000;
    cv_.wait_for(lk, std::chrono::microseconds(std::clamp<int64_t>(nextUs - nowUs, 500, 20000)));
}

void Player::Presenter() {
    std::unique_lock<std::mutex> lk(mutex_);
    for (;;) {
        if (quit_) return;
        if (playing_ && sound_ && !showNeeded_) {
            PresentWithSound(lk);
            continue;
        }
        if (!playing_ && !showNeeded_ && fullPicture_ && fullFrame_ == shown_ && !fullShown_) {   // (paused: full size)
            fullShown_ = true;   // (before: another made meanwhile clears it, and is shown)
            const std::shared_ptr<Picture> p = fullPicture_;
            Show(p, lk);
            continue;
        }
        auto it = ready_.find(target_);
        if (it == ready_.end() || (!showNeeded_ && !playing_)) {
            cv_.wait(lk);
            continue;
        }
        const int64_t now = Now();
        if (playing_ && !showNeeded_ && now < due_) {
            cv_.wait_for(lk, std::chrono::nanoseconds(due_ - now));
            continue;
        }
        const std::shared_ptr<Picture> p = it->second;
        const int frame = target_;
        Show(p, lk);
        fullShown_ = false;
        shown_ = frame;
        shownTimes_.push_back(now);
        if (shownTimes_.size() > 64) shownTimes_.erase(shownTimes_.begin());
        if (target_ != frame) continue;   // (a seek while it was drawn: that one next)
        showNeeded_ = false;
        if (playing_ && !sound_) {   // (with sound: its clock moves on, PresentWithSound)
            if (target_ + 1 < info_.frames) {
                ++target_;
                // on time: the next a frame on; late (decoding behind): from now, nothing skipped
                due_ = now > due_ + frameNs_ ? now + frameNs_ : due_ + frameNs_;
            } else {
                playing_ = false;   // (the end)
            }
        }
        ready_.erase(ready_.begin(), ready_.lower_bound(target_));
        cv_.notify_all();
    }
}

void Player::setWindow(ANativeWindow* window) {
    std::lock_guard<std::mutex> wl(windowMutex_);
    if (window_) ANativeWindow_release(window_);
    window_ = window;   // (ANativeWindow_fromSurface's reference, kept)
    windowWidth_ = windowHeight_ = 0;
    if (!window_) return;
    ANativeWindow_setBuffersGeometry(window_, info_.pictureWidth, info_.pictureHeight, WINDOW_FORMAT_RGBA_8888);
    windowWidth_ = info_.pictureWidth;
    windowHeight_ = info_.pictureHeight;
    if (last_) Draw(*last_);
}

void Player::play(bool on) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (on && !playing_ && shown_ >= info_.frames - 1) {   // (at the end: from the start)
            target_ = 0;
            ready_.clear();
        }
        playing_ = on;
        due_ = Now();
        if (on) StartSound();
        else audio_.stop();
    }
    cv_.notify_all();
}

void Player::seek(int frame) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        target_ = std::clamp(frame, 0, info_.frames - 1);
        for (auto it = ready_.begin(); it != ready_.end();)
            it = it->first < target_ || it->first >= target_ + ahead_ ? ready_.erase(it) : std::next(it);
        showNeeded_ = true;
        due_ = Now();
        StartSound();   // (playing: the sound from there)
    }
    cv_.notify_all();
}

void Player::step(int delta) {
    int from;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        playing_ = false;
        audio_.stop();
        from = shown_ >= 0 ? shown_ : target_;
    }
    seek(from + delta);
}

// The paused frame at full size: decoded again, its picture made on four threads (rows apart)
void Player::MakeFull(int frame) {
    std::vector<uint16_t> raw;
    std::string err;
    auto pic = std::make_shared<Picture>();
    const int64_t t0 = Now();
    if (reader_.readFrame(size_t(frame), raw, &err)) {
        play::Look l = play::makeLook(reader_.camera(), reader_.frameMetaNearest(uint32_t(frame)), info_.width, info_.height, info_.bits);
        l.rotation = play::makeLook(reader_.camera(), reader_.frameMetaNearest(0), info_.width, info_.height, info_.bits).rotation;
        pic->width = fullWidth_;
        pic->height = fullHeight_;
        pic->rgba.resize(size_t(pic->width) * pic->height);
        constexpr int kParts = 4;
        const int rows = (info_.height / kParts + 15) / 16 * 16;   // (whole bands each)
        std::vector<std::thread> parts;
        for (int k = 1; k < kParts; ++k)
            parts.emplace_back([&, k] {
                play::renderFull(raw.data(), info_.width, info_.height, l, pic->rgba.data(), pic->width, k * rows,
                                 k + 1 < kParts ? (k + 1) * rows : -1);
            });
        play::renderFull(raw.data(), info_.width, info_.height, l, pic->rgba.data(), pic->width, 0, rows);
        for (auto& t : parts) t.join();
        LOGI("play: frame %d at full size, %d x %d, %.0f ms", frame, pic->width, pic->height, (Now() - t0) / 1e6);
    } else {
        LOGI("play: frame %d: %s", frame, err.c_str());
        pic.reset();
    }
    {
        std::lock_guard<std::mutex> lk(mutex_);
        fullBusy_ = false;
        fullFrame_ = frame;   // (failed: not tried again on this frame)
        fullPicture_ = pic;
        fullShown_ = false;
    }
    cv_.notify_all();
}

Player::Status Player::status() {
    std::lock_guard<std::mutex> lk(mutex_);
    Status s;
    s.frame = std::max(shown_, 0);
    s.playing = playing_;
    s.decodeMs = decodeMs_;
    s.full = fullShown_ && !playing_;
    const int64_t now = Now();
    int n = 0;
    int64_t first = 0;
    for (int64_t t : shownTimes_)
        if (now - t < 1'000'000'000) {
            if (!n) first = t;
            ++n;
        }
    s.shownFps = n > 1 ? (n - 1) * 1e9 / double(shownTimes_.back() - first) : 0;
    return s;
}

}  // namespace mlvcam::app
