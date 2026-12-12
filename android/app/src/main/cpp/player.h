// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// Plays an MLV recording onto a window: decoder threads decode and render the frames just ahead
// of the playhead (play/render.h: half size), a presenter shows each one at its time. With sound
// (player_audio.h) the pictures follow its clock, each at its frame's capture time (one late is
// skipped: the sound goes on); without, slower than the recording's rate when decoding can't keep
// up (status: the rate shown), never out of order. Paused, the frame shown is made again at full
// size (renderFull, on several threads) and shown so. Asked for (setScopes), each frame's scopes
// (core/scope: the histogram, the waveform or parade, the vectorscope) from its raw values, as
// the camera's: made by the decoder with its picture, given out as it's shown; paused, the frame
// shown's made again when they're asked for anew (a thread of their own).
#pragma once

#include "mlv/mlv_reader.h"
#include "play/render.h"
#include "player_audio.h"
#include "scope/scopes.h"

#include <android/native_window.h>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace mlvcam::app {

// A raw frame's scopes, a clip's or a still's: `l` its look (makeLook's), `meta` its metadata, the
// picture turned by `rotation`; `what` (scope::What), `grey` (stops under the clip); `adjust`: the
// picture's values (Look: the look's, for `display`), null: the raw's; in `threads` bands of rows
std::shared_ptr<const scope::Result> RawScopes(const uint16_t* raw, int width, int height, const play::Look& l, const PhoneFrame* meta,
                                               int rotation, int what, float grey, const play::Adjust* adjust, play::Display display, int threads = 1);

class Player {
public:
    struct Info {
        int width = 0, height = 0, bits = 0, frames = 0;   // the stored frames
        int pictureWidth = 0, pictureHeight = 0;           // shown (half size, upright)
        double fps = 0;
        std::string codec, camera;
        std::string version;   // (MLVI's, "v2.0")
        bool sound = false;
    };
    struct Status {
        int frame = 0;          // shown
        bool playing = false;
        double shownFps = 0;    // lately
        double decodeMs = 0;    // a frame, decoded and rendered, lately
        bool full = false;      // the frame shown at full size
    };

    ~Player();
    // `openFile`: each of the recording's files by name (a drive's documents), else by path
    bool open(const std::string& path, std::string* error, const std::function<int(const std::string&)>& openFile = {});
    // The screen the pictures are made for (before open: every picture made for it), middle grey's
    // stops under the clip (the recordings' exposure: Assist's setting)
    void setDisplay(play::Display d, float greyStops) { display_ = d, greyStops_ = greyStops; }
    // A look over the data (neutral: the data's own); the pictures and the scopes made again
    void setLook(const play::Adjust& a);
    const Info& info() const { return info_; }
    // (null: none; the last picture shown again on a new one; the player keeps the reference)
    void setWindow(ANativeWindow* window);
    void play(bool on);
    void seek(int frame);
    void step(int delta);
    Status status();
    // The scopes asked for (scope::What, or'ed; 0: none) and middle grey (the vectorscope's)
    // `look`: the picture's values (its encoding and the look; the vectorscope with the look), not
    // the raw's (its stops; the vectorscope as the data's)
    void setScopes(int what, float grey, bool look);
    // The shown frame's scopes, if newer than `seen`: copied by `copy`; their number, or 0
    int takeScopes(int seen, const std::function<void(const scope::Result&)>& copy);
    // The sound's: its volume (a gain, above 1 a boost; muted: none heard), its peaks since the
    // last call after the volume (channels, dBFS each, any over full scale)
    void setVolume(float gain, bool muted) { audio_.setVolume(gain, muted); }
    int peaks(double db[2], bool clipped[2]) { return sound_ ? audio_.peaks(db, clipped) : 0; }

private:
    struct Picture {
        std::vector<uint32_t> rgba;
        int width = 0, height = 0;
        play::Display display = play::Display::Srgb;   // (the screen it's made for: its pixels' form)
        int index = -1;                                // the frame's
        std::shared_ptr<const scope::Result> scopes;   // (as asked when it was made: scopeKey)
        uint64_t scopeKey = 0;
        int gen = 0;                                   // (the look's it's made with)
    };
    // (what and grey, as one: a result's, the asked's)
    static constexpr uint64_t kScopeLook = uint64_t(1) << 63;   // (the key's: the picture's)
    uint64_t ScopeKey(int what, float grey, bool look) const;   // (mutex_: the look's generation in it, Look's)
    // A frame's scopes from its raw values (null: none asked)
    std::shared_ptr<const scope::Result> MakeScopes(const std::vector<uint16_t>& raw, int index, uint64_t key, int threads = 1);
    void ScopeLoop();
    void Publish(const Picture& p);   // (under mutex_: a shown picture's scopes, if as asked)
    // (a worker's, mutex_ not held; the look it's made with; `kept`: the frame's raw values, or
    // null: decoded, and kept)
    void MakeFull(int frame, int gen, const play::Adjust& adjust, std::shared_ptr<const std::vector<uint16_t>> kept);
    void Worker();
    void Presenter();
    void Show(const std::shared_ptr<Picture>& p, std::unique_lock<std::mutex>& lk);   // (lets mutex_ go meanwhile)
    void Fit(const Picture& p);    // (under windowMutex_)
    void Draw(const Picture& p);   // (under windowMutex_)
    void PresentWithSound(std::unique_lock<std::mutex>& lk);
    int64_t SampleOf(int frame) const;   // a frame's sound sample (its capture time)
    void StartSound();                   // (under mutex_: from target_)

    Reader reader_;
    Info info_;
    PlayerAudio audio_;
    bool sound_ = false;               // the sound plays (open)
    std::vector<int64_t> frameUs_;     // each frame's capture time after the first's
    int64_t frameNs_ = 33'333'333;
    std::vector<std::thread> workers_;
    std::thread presenter_, scoper_;
    int rotation_ = 0;   // (the pictures': the first frame's)
    play::Display display_ = play::Display::Srgb;
    float greyStops_ = -3.5f;
    play::Adjust look_;   // (mutex_)
    int lookGen_ = 0;     // (mutex_: a picture of an older look shown, then made again; the scopes' key has it)
    int64_t fullAfter_ = 0;   // (mutex_: the paused frame at full size not before: the look at rest a moment)
    // (mutex_: the paused frame's raw values, kept: a look made again on it without decoding)
    std::shared_ptr<const std::vector<uint16_t>> keptRaw_;
    int keptFrame_ = -1;

    std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false, playing_ = false, showNeeded_ = true;
    int target_ = 0;    // the frame to show next
    int shown_ = -1;
    int ahead_ = 8;     // frames decoded ahead of target_
    std::map<int, std::shared_ptr<Picture>> ready_;
    std::set<int> making_;
    // paused: the shown frame at full size
    int fullFrame_ = -1;               // the frame fullPicture_ is of
    bool fullBusy_ = false, fullShown_ = false;
    std::shared_ptr<Picture> fullPicture_;
    int fullWidth_ = 0, fullHeight_ = 0;
    // the scopes (under mutex_): asked (0: none), the latest given out (its frame, key, number)
    uint64_t scopeKey_ = 0;
    std::shared_ptr<const scope::Result> scopes_;
    int scopeFrame_ = -1, scopeSeq_ = 0;
    uint64_t scopeShownKey_ = 0;
    bool scopeTried_ = false;   // (the shown frame's tried by the scopes' thread, the key as asked)
    // the window, drawn into under a lock of its own: its buffer waits on the display, and nothing
    // else waits on that (the UI's status and seeks, the decoders)
    std::mutex windowMutex_;
    ANativeWindow* window_ = nullptr;
    int windowWidth_ = 0, windowHeight_ = 0;   // the window's buffers'
    int windowFormat_ = 0;                     // (their format, and their colours: the pictures')
    std::shared_ptr<Picture> last_;            // the latest drawn (for a new window)
    int64_t due_ = 0;
    // figures
    std::vector<int64_t> shownTimes_;
    double decodeMs_ = 0;
};

}  // namespace mlvcam::app
