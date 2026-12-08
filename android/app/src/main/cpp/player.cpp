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

bool Player::open(const std::string& path, std::string* error) {
    if (!reader_.open(path, error, false)) return false;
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
    info_.codec = (mlvi.videoClass & MLV_VIDEO_CLASS_FLAG_JPEG2000) ? "HTJ2K"
                  : (mlvi.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92)   ? (reader_.curve().empty() ? "LJ92" : "LJ92 lossy")
                                                                    : "uncompressed";
    info_.camera = reader_.hasCamera() ? reader_.camera().model + " " + reader_.camera().cameraId : "";
    info_.sound = reader_.hasWavi() && !reader_.audio().empty();
    const play::Look l = play::makeLook(reader_.camera(), reader_.frameMeta(0), info_.width, info_.height, info_.bits);
    play::pictureSize(l, info_.width, info_.height, &info_.pictureWidth, &info_.pictureHeight);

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
        play::makeLook(reader_.camera(), reader_.frameMeta(0), info_.width, info_.height, info_.bits).rotation;   // (one for all)
    for (;;) {
        int index = -1;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            cv_.wait(lk, [&] {
                if (quit_) return true;
                const int end = std::min(target_ + ahead_, info_.frames);
                for (int i = target_; i < end; ++i)
                    if (!ready_.count(i) && !making_.count(i)) {
                        index = i;
                        return true;
                    }
                return false;
            });
            if (quit_) return;
            making_.insert(index);
        }
        const int64_t t0 = Now();
        auto pic = std::make_shared<Picture>();
        std::string err;
        if (reader_.readFrame(size_t(index), raw, &err)) {
            play::Look l = play::makeLook(reader_.camera(), reader_.frameMeta(uint32_t(index)), info_.width, info_.height, info_.bits);
            l.rotation = rotation;
            pic->rgba.resize(size_t(info_.pictureWidth) * info_.pictureHeight);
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

bool Player::Show(const Picture& p) {
    if (!window_ || p.rgba.empty()) return false;
    ANativeWindow_Buffer b;
    if (ANativeWindow_lock(window_, &b, nullptr) != 0) return false;
    const int w = std::min(info_.pictureWidth, int(b.width)), h = std::min(info_.pictureHeight, int(b.height));
    for (int y = 0; y < h; ++y)
        std::memcpy(static_cast<uint32_t*>(b.bits) + size_t(y) * b.stride, p.rgba.data() + size_t(y) * info_.pictureWidth, size_t(w) * 4);
    ANativeWindow_unlockAndPost(window_);
    return true;
}

void Player::Presenter() {
    std::unique_lock<std::mutex> lk(mutex_);
    for (;;) {
        if (quit_) return;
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
        std::shared_ptr<Picture> p = it->second;
        Show(*p);
        if (!p->rgba.empty()) last_ = p;
        shown_ = target_;
        showNeeded_ = false;
        shownTimes_.push_back(now);
        if (shownTimes_.size() > 64) shownTimes_.erase(shownTimes_.begin());
        if (playing_) {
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
    std::lock_guard<std::mutex> lk(mutex_);
    if (window_) ANativeWindow_release(window_);
    window_ = window;
    if (!window_) return;
    ANativeWindow_acquire(window_);
    ANativeWindow_setBuffersGeometry(window_, info_.pictureWidth, info_.pictureHeight, WINDOW_FORMAT_RGBA_8888);
    if (last_) Show(*last_);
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
    }
    cv_.notify_all();
}

void Player::step(int delta) {
    int from;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        playing_ = false;
        from = shown_ >= 0 ? shown_ : target_;
    }
    seek(from + delta);
}

Player::Status Player::status() {
    std::lock_guard<std::mutex> lk(mutex_);
    Status s;
    s.frame = std::max(shown_, 0);
    s.playing = playing_;
    s.decodeMs = decodeMs_;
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
