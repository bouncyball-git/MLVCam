// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "player.h"

#include "mlv/mlv_blocks.h"

#include <algorithm>
#include <android/data_space.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_window.h>
#include <chrono>
#include <cmath>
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
    if (scoper_.joinable()) scoper_.join();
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

    rotation_ = l.rotation;
    const int cores = int(std::thread::hardware_concurrency());
    const int n = std::clamp(cores - 2, 2, 6);
    ahead_ = 2 * n;
    for (int i = 0; i < n; ++i) workers_.emplace_back(&Player::Worker, this);
    presenter_ = std::thread(&Player::Presenter, this);
    scoper_ = std::thread(&Player::ScopeLoop, this);
    LOGI("play %s: %dx%d %s, %d frames at %.3f fps, %d decoders", path.c_str(), info_.width, info_.height, info_.codec.c_str(),
         info_.frames, info_.fps, n);
    return true;
}

void Player::Worker() {
    std::vector<uint16_t> raw;
    const int rotation = rotation_;   // (one for all)
    for (;;) {
        int index = -1;
        bool full = false;
        uint64_t key = 0;
        int gen = 0;
        play::Adjust adjust;
        std::shared_ptr<const std::vector<uint16_t>> kept;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            int64_t waitFull = 0;   // (the full picture due then: woken for it)
            auto ready = [&] {
                waitFull = 0;
                if (quit_) return true;
                // paused on a frame: it at full size, first (the look at rest a moment)
                if (!playing_ && !showNeeded_ && shown_ >= 0 && shown_ == target_ && fullFrame_ != shown_ && !fullBusy_) {
                    if (Now() < fullAfter_) {
                        waitFull = fullAfter_;
                    } else {
                        index = shown_;
                        full = true;
                        return true;
                    }
                }
                const int end = std::min(target_ + ahead_, info_.frames);
                for (int i = target_; i < end; ++i)
                    if (!ready_.count(i) && !making_.count(i)) {
                        index = i;
                        return true;
                    }
                return false;
            };
            while (!ready()) {
                if (waitFull) cv_.wait_for(lk, std::chrono::nanoseconds(std::max<int64_t>(waitFull - Now(), 1000000)));
                else cv_.wait(lk);
            }
            if (quit_) return;
            if (index == keptFrame_) kept = keptRaw_;
            key = scopeKey_;
            gen = lookGen_;
            adjust = look_;
            if (full) {
                fullBusy_ = true;
            } else {
                making_.insert(index);
            }
        }
        if (full) {
            MakeFull(index, gen, adjust, kept);
            continue;
        }
        const int64_t t0 = Now();
        auto pic = std::make_shared<Picture>();
        pic->gen = gen;
        std::string err;
        // (the paused frame's raw values kept: not decoded again)
        if (kept || reader_.readFrame(size_t(index), raw, &err)) {
            const std::vector<uint16_t>& in = kept ? *kept : raw;
            play::Look l = play::makeLook(reader_.camera(), reader_.frameMetaNearest(uint32_t(index)), info_.width, info_.height, info_.bits);
            l.rotation = rotation;
            play::setDisplay(l, display_, greyStops_, adjust);
            pic->display = display_;
            pic->width = info_.pictureWidth;
            pic->height = info_.pictureHeight;
            pic->rgba.resize(size_t(pic->width) * pic->height);
            play::renderHalf(in.data(), info_.width, info_.height, l, pic->rgba.data(), info_.pictureWidth);
            pic->index = index;
            pic->scopes = MakeScopes(in, index, key);
            pic->scopeKey = key;
        } else {
            LOGI("play: frame %d: %s", index, err.c_str());   // (an empty picture: skipped)
        }
        const double ms = (Now() - t0) / 1e6;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            making_.erase(index);
            // (of an older look: kept still, if the shown frame's, so a slider's move is seen as
            // it goes; the presenter has it made again)
            if (index >= target_ && index < target_ + ahead_ && (gen == lookGen_ || (index == target_ && showNeeded_)))
                ready_[index] = std::move(pic);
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
    Publish(*p);
}

// (the picture's (Look) bit (63), what, the look's generation (16 bits: Look's only), grey's
// hundredths)
uint64_t Player::ScopeKey(int what, float grey, bool look) const {
    if (what == 0) return 0;
    return (look ? kScopeLook : 0) | uint64_t(uint32_t(what)) << 32 | (look ? uint64_t(uint32_t(lookGen_) & 0xFFFF) << 16 : 0) |
           uint32_t(int(std::lround(grey * 100)) & 0xFFFF);
}

void Player::setScopes(int what, float grey, bool look) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        const uint64_t key = ScopeKey(what, grey, look);
        if (key == scopeKey_) return;
        scopeKey_ = key;
        scopeTried_ = false;
    }
    cv_.notify_all();
}

int Player::takeScopes(int seen, const std::function<void(const scope::Result&)>& copy) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (!scopes_ || scopeSeq_ == seen || scopeShownKey_ != scopeKey_) return 0;
    copy(*scopes_);
    return scopeSeq_;
}

// (under mutex_) A picture shown: its scopes given out, made as now asked; else, paused, the
// scopes' thread makes them
void Player::Publish(const Picture& p) {
    if (p.index < 0 || scopeKey_ == 0) return;
    if (p.scopes && p.scopeKey == scopeKey_) {
        scopes_ = p.scopes;
        scopeFrame_ = p.index;
        scopeShownKey_ = p.scopeKey;
        ++scopeSeq_;
    }
    cv_.notify_all();
}

// A frame's scopes (as the camera's: the raw frame's 2x2 cells, a cell every few pixels, some
// 250 thousand of them), its levels, white balance, colour matrix, lens shading and noise as its
// look; the waveform across the picture as it's shown (turned upright)
// A raw frame's scopes, a clip's or a still's (as the camera's: its 2x2 cells, a cell every few
// pixels, some 250 thousand of them): `l` its look (makeLook's: levels, white balance, colour
// matrix, lens shading), `meta` its metadata (the noise); the waveform across the picture as it's
// shown (turned by `rotation`). `adjust`: the picture's values (Look: the look's for `display`,
// grey `grey` stops under the clip); null: the raw's
std::shared_ptr<const scope::Result> RawScopes(const uint16_t* raw, int width, int height, const play::Look& l, const PhoneFrame* meta,
                                               int rotation, int what, float grey, const play::Adjust* adjust, play::Display display,
                                               int threads) {
    if (what == 0 || !raw) return nullptr;
    scope::Frame f;
    f.pixels = raw;
    f.stride = size_t(width);
    f.width = width;
    f.height = height;
    std::copy_n(l.black, 4, f.black);
    // (the look's scale: the white balance over the range, green 1)
    f.white = l.black[1] + 1.0f / std::max(1e-9f, l.scale[1]);
    f.gain[0] = l.scale[0] * (f.white - l.black[0]);
    f.gain[1] = 1;
    f.gain[2] = l.scale[3] * (f.white - l.black[3]);
    std::copy_n(l.matrix, 9, f.toSrgb);
    // the shading map over the frame (the look's is over the sensor's active area: sampled at the
    // frame's places, its corners on the frame's)
    std::vector<float> shading;
    if (!l.shading.empty() && l.mapWidth >= 2 && l.mapHeight >= 2) {
        const int mw = l.mapWidth, mh = l.mapHeight;
        const size_t n = size_t(mw) * mh;
        shading.resize(4 * n);
        const double cellsW = width / 2, cellsH = height / 2;
        for (int j = 0; j < mh; ++j) {
            const double my = std::clamp(l.mapY0 + double(j) / (mh - 1) * cellsH * l.mapDy, 0.0, double(mh - 1));
            const int y0 = std::min(int(my), mh - 2);
            const double ay = my - y0;
            for (int i = 0; i < mw; ++i) {
                const double mx = std::clamp(l.mapX0 + double(i) / (mw - 1) * cellsW * l.mapDx, 0.0, double(mw - 1));
                const int x0 = std::min(int(mx), mw - 2);
                const double ax = mx - x0;
                for (int p = 0; p < 4; ++p) {
                    const float* g = l.shading.data() + size_t(p) * n;
                    const double top = g[size_t(y0) * mw + x0] * (1 - ax) + g[size_t(y0) * mw + x0 + 1] * ax;
                    const double bottom = g[size_t(y0 + 1) * mw + x0] * (1 - ax) + g[size_t(y0 + 1) * mw + x0 + 1] * ax;
                    shading[size_t(p) * n + size_t(j) * mw + i] = float(top * (1 - ay) + bottom * ay);
                }
            }
        }
        f.shading = shading.data();
        f.mapW = mw;
        f.mapH = mh;
    }
    // the read noise: the noise profile's at black (each CFA position's offset, its root; their mean)
    if (meta && (meta->flags & PhoneFrame::kNoise)) {
        double sum = 0;
        for (int i = 0; i < 4; ++i) sum += std::sqrt(std::max(0.0, meta->noise[i * 2 + 1]));
        f.noise = float(sum / 4);
    }
    scope::Settings s;
    s.what = what;
    s.grey = grey;
    // Look: the picture's values (the screen's encoding, the look's), the vectorscope with the look;
    // RAW: the data's
    struct Picture : scope::Develop {
        play::Developer d;
        explicit Picture(const play::Look& l) : d(l) {}
        void operator()(float rgb[3]) const override { d(rgb); }
    };
    std::unique_ptr<Picture> develop;
    if (adjust) {
        const play::Adjust& a = *adjust;
        s.saturation = a.saturation, s.vibrance = a.vibrance, s.contrast = a.contrast, s.exposure = a.exposure;
        s.grade = a.grade;
        play::Look shown = l;
        play::setDisplay(shown, display, grey, a);
        develop = std::make_unique<Picture>(shown);
        s.develop = develop.get();
    }
    s.step = 4;
    while (double(width / s.step) * (height / s.step) > 250000.0) s.step += 2;
    s.threads = threads;
    // (the waveform's across: the picture's left to right, the frame turned by `rotation` clockwise)
    switch (rotation) {
        case 90: s.axis = 1, s.reversed = true; break;
        case 180: s.axis = 0, s.reversed = true; break;
        case 270: s.axis = 1, s.reversed = false; break;
        default: s.axis = 0, s.reversed = false; break;
    }
    auto out = std::make_shared<scope::Result>();
    scope::Sample(f, s, *out);
    return out;
}

// A frame's scopes, as asked (`key`)
std::shared_ptr<const scope::Result> Player::MakeScopes(const std::vector<uint16_t>& raw, int index, uint64_t key, int threads) {
    if (key == 0 || raw.size() < size_t(info_.width) * info_.height) return nullptr;
    const PhoneFrame* meta = reader_.frameMetaNearest(uint32_t(index));
    const play::Look l = play::makeLook(reader_.camera(), meta, info_.width, info_.height, info_.bits);
    play::Adjust a;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        a = look_;
    }
    return RawScopes(raw.data(), info_.width, info_.height, l, meta, rotation_, int((key & ~kScopeLook) >> 32),
                     float(int16_t(key & 0xFFFF)) / 100.0f, (key & kScopeLook) ? &a : nullptr, display_, threads);
}

// Paused, the scopes asked anew (or not made with the frame shown): the shown frame's made again
void Player::ScopeLoop() {
    std::vector<uint16_t> raw;
    std::unique_lock<std::mutex> lk(mutex_);
    for (;;) {
        cv_.wait(lk, [&] {
            return quit_ || (!playing_ && shown_ >= 0 && scopeKey_ != 0 && !scopeTried_ &&
                             !(scopeFrame_ == shown_ && scopeShownKey_ == scopeKey_));
        });
        if (quit_) return;
        const int frame = shown_;
        const uint64_t key = scopeKey_;
        scopeTried_ = true;
        lk.unlock();
        std::string err;
        std::shared_ptr<const scope::Result> r;
        // (paused: the frame's scopes in four bands; while playing, the decoders each make their own)
        if (reader_.readFrame(size_t(frame), raw, &err)) r = MakeScopes(raw, frame, key, 4);
        lk.lock();
        if (r && shown_ == frame && scopeKey_ == key) {
            scopes_ = r;
            scopeFrame_ = frame;
            scopeShownKey_ = key;
            ++scopeSeq_;
        }
    }
}

// The window's buffers for a picture: its size (half or full), its pixels' form (8 or 10 bits)
// and its colours, told to Android (it maps them to the screen: its gamut, its HDR headroom)
void Player::Fit(const Picture& p) {
    const int format = play::tenBits(p.display) ? AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM : WINDOW_FORMAT_RGBA_8888;
    if (p.width == windowWidth_ && p.height == windowHeight_ && format == windowFormat_) return;
    ANativeWindow_setBuffersGeometry(window_, p.width, p.height, format);
    const int32_t space = p.display == play::Display::Hlg  ? ADATASPACE_BT2020_HLG
                          : p.display == play::Display::P3 ? ADATASPACE_DISPLAY_P3
                                                           : ADATASPACE_SRGB;
    if (format != windowFormat_ && ANativeWindow_setBuffersDataSpace(window_, space) != 0)
        LOGI("play: the window takes no data space %d", space);
    if (format != windowFormat_) LOGI("play: pictures for the %s screen", p.display == play::Display::Hlg ? "HDR (HLG)" : p.display == play::Display::P3 ? "wide-colour (P3)" : "sRGB");
    windowWidth_ = p.width;
    windowHeight_ = p.height;
    windowFormat_ = format;
}

void Player::Draw(const Picture& p) {
    if (!window_ || p.rgba.empty()) return;
    Fit(p);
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
        scopeTried_ = false;   // (a new frame: its scopes, paused, if it came without)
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
        scopeTried_ = false;   // (a new frame: its scopes, paused, if it came without)
        shownTimes_.push_back(now);
        if (shownTimes_.size() > 64) shownTimes_.erase(shownTimes_.begin());
        if (target_ != frame) continue;   // (a seek while it was drawn: that one next)
        if (p->gen != lookGen_ && !playing_) {   // (of an older look: made again with this one)
            ready_.erase(frame);
            cv_.notify_all();
            continue;
        }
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
    windowWidth_ = windowHeight_ = windowFormat_ = 0;
    if (!window_) return;
    Picture first;   // (the buffers as the pictures will be, before one's drawn)
    first.width = info_.pictureWidth;
    first.height = info_.pictureHeight;
    first.display = display_;
    Fit(first);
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

void Player::setLook(const play::Adjust& a) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (a == look_) return;
        look_ = a;
        ++lookGen_;
        if (scopeKey_ & kScopeLook) {   // (the picture's scopes: made again with the look's generation)
            scopeKey_ = (scopeKey_ & ~(uint64_t(0xFFFF) << 16)) | uint64_t(uint32_t(lookGen_) & 0xFFFF) << 16;
            scopeTried_ = false;
        }
        // (the pictures made again: those ready, the paused one at full size; the shown frame
        // shown again)
        // (those of an older look being made: shown as they come, the newest after)
        ready_.clear();
        fullFrame_ = -1;
        fullPicture_.reset();
        fullShown_ = false;
        if (shown_ >= 0) target_ = shown_;
        showNeeded_ = true;
        due_ = Now();
        fullAfter_ = Now() + 300'000'000;   // (a slider moving: the quick pictures only)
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
void Player::MakeFull(int frame, int gen, const play::Adjust& adjust, std::shared_ptr<const std::vector<uint16_t>> kept) {
    std::string err;
    auto pic = std::make_shared<Picture>();
    pic->gen = gen;
    const int64_t t0 = Now();
    if (!kept) {   // (decoded, and kept: the look made again on it)
        auto raw = std::make_shared<std::vector<uint16_t>>();
        if (reader_.readFrame(size_t(frame), *raw, &err)) kept = raw;
        std::lock_guard<std::mutex> lk(mutex_);
        if (kept) keptRaw_ = kept, keptFrame_ = frame;
    }
    if (kept) {
        const std::vector<uint16_t>& raw = *kept;
        play::Look l = play::makeLook(reader_.camera(), reader_.frameMetaNearest(uint32_t(frame)), info_.width, info_.height, info_.bits);
        l.rotation = play::makeLook(reader_.camera(), reader_.frameMetaNearest(0), info_.width, info_.height, info_.bits).rotation;
        play::setDisplay(l, display_, greyStops_, adjust);
        pic->display = display_;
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
        if (gen == lookGen_) {   // (else of a look gone: made again)
            fullFrame_ = frame;   // (failed: not tried again on this frame)
            fullPicture_ = pic;
            fullShown_ = false;
        }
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
