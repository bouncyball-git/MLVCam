// Plays an MLV recording onto a window: decoder threads decode and render the frames just ahead
// of the playhead (play/render.h: half size), a presenter shows each one at its time. Slower than
// the recording's rate when decoding can't keep up (status: the rate shown), never out of order.
//
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "mlv/mlv_reader.h"
#include "play/render.h"

#include <android/native_window.h>
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace mlvrec::app {

class Player {
public:
    struct Info {
        int width = 0, height = 0, bits = 0, frames = 0;   // the stored frames
        int pictureWidth = 0, pictureHeight = 0;           // shown (half size, upright)
        double fps = 0;
        std::string codec, camera;
        bool sound = false;
    };
    struct Status {
        int frame = 0;          // shown
        bool playing = false;
        double shownFps = 0;    // lately
        double decodeMs = 0;    // a frame, decoded and rendered, lately
    };

    ~Player();
    bool open(const std::string& path, std::string* error);
    const Info& info() const { return info_; }
    // (null: none; the last picture shown again on a new one)
    void setWindow(ANativeWindow* window);
    void play(bool on);
    void seek(int frame);
    void step(int delta);
    Status status();

private:
    struct Picture {
        std::vector<uint32_t> rgba;
    };
    void Worker();
    void Presenter();
    bool Show(const Picture& p);   // (under mutex_)

    Reader reader_;
    Info info_;
    int64_t frameNs_ = 33'333'333;
    std::vector<std::thread> workers_;
    std::thread presenter_;

    std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false, playing_ = false, showNeeded_ = true;
    int target_ = 0;    // the frame to show next
    int shown_ = -1;
    int ahead_ = 8;     // frames decoded ahead of target_
    uint64_t generation_ = 0;   // (a seek: pictures being made for the old place are dropped)
    std::map<int, std::shared_ptr<Picture>> ready_;
    std::set<int> making_;
    std::shared_ptr<Picture> last_;
    ANativeWindow* window_ = nullptr;
    int64_t due_ = 0;
    // figures
    std::vector<int64_t> shownTimes_;
    double decodeMs_ = 0;
};

}  // namespace mlvrec::app
