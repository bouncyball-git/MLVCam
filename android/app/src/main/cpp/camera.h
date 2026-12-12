// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The camera, in native code (NDK Camera2): a RAW16 stream at the sensor's full size beside a
// preview, every raw frame straight from the image reader's buffer into the recorder (no Java, no
// copy but the recorder's own), every capture result to it as the frame's PFRM; stills taken from
// the same stream as DNGs.
//
// The frames are recorded RGGB (MLV-App takes every frame as RGGB): a sensor of another CFA has its
// frames started one column and/or row in (two columns or rows fewer), its per-CFA-position values
// (black levels, noise profile, the shading map's two greens) moved to match. Stills keep the
// whole frame and the sensor's CFA (a DNG says which).
#pragma once

#include "mlv/mlv_phone.h"
#include "rec/recorder.h"
#include "scope/scopes.h"
#include "sound_input.h"

#include <atomic>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <media/NdkImageReader.h>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace mlvcam::app {

// Opens a new file by name in the destination (a USB drive's folder through Android's documents:
// no path to open), a descriptor for reading and writing; -1 and `error` if it can't
using FileOpener = std::function<int(const std::string& name, std::string* error)>;

struct RecordOptions {
    int cropWidth = 0, cropHeight = 0;   // the recorded frame (after binning); 0: as large as it goes
    int shiftX = 0, shiftY = 0;          // its centre off the frame's (raw pixels; held inside the frame)
    int bin = 1;                         // 2: binned 2x2 (sums: two bits more)
    // 0 bit-packed, 1 LJ92, 2 LJ92 fine, 3 LJ92 small (lossy: lj92/lj92_curve.h)
    int codec = 1;
    bool nativeMeta = false;  // PCAM/PFRM as blocks of their own (else DEBG)
    size_t ringBytes = 256u << 20;
    uint64_t splitBytes = 0;
    FileOpener open;   // empty: by path
};

// Exposure: auto; locked (exposure, white balance and focus held as they are); manual (ISO and
// shutter given, the frame rate exact, focus held)
struct Exposure {
    enum Mode { kAuto = 0, kLocked = 1, kManual = 2 };
    int mode = kAuto;
    int iso = 100;
    int64_t exposureNs = 0;   // 0: half the frame (180 degrees)
};

// White balance: the camera's own (CONTROL_AWB_MODE: 1 auto, 2 to 8 its presets), a colour
// temperature (`kelvin` > 0: the lens's calibration's neutral at it), or a neutral measured
// (`neutralR`, `neutralB` > 0, green 1). The last two: AWB off, the gains of that neutral, the
// frames' as-shot neutral that (the stills' and recordings')
struct WhiteBalance {
    int awbMode = 1;
    int kelvin = 0, tint = 0;   // (tint: Adobe's, + magenta)
    float neutralR = 0, neutralB = 0;
};

// Focus, apart from exposure: continuous (AF-C), once on a tap and then held (AF-S), or set (MF)
struct Focus {
    enum Mode { kContinuous = 0, kSingle = 1, kManual = 2 };
    int mode = kContinuous;
    float diopters = 0;      // kManual: 0 infinity, up to FocusInfo::minimumDiopters (closest)
    float x = -1, y = -1;    // the point to focus on, fractions of the frame as the sensor sees it; < 0: the whole frame
};

// The open lens's focus (LENS_INFO_*)
struct FocusInfo {
    bool autofocus = false;          // AF modes besides off
    float minimumDiopters = 0;       // the closest focus (0: fixed focus)
    float hyperfocalDiopters = 0;
    int calibration = 0;             // 0 uncalibrated (diopters only roughly so), 1 approximate, 2 calibrated
};

struct Status {
    bool open = false, previewing = false, recording = false;
    int rawWidth = 0, rawHeight = 0, bits = 0, fps = 0;
    double measuredFps = 0;        // raw frames a second, lately
    int iso = 0;
    int64_t exposureNs = 0;
    float focusDiopters = 0;       // the lens's, lately
    int afState = 0;               // CONTROL_AF_STATE
    int aeState = 0;               // CONTROL_AE_STATE (2 converged, 4 converged but dark: "flash required")
    bool lensMoving = false;
    RecorderStats rec;
    double recordSeconds = 0;
    std::string lastStill, error;  // the last still written; the last error
    int stillsPending = 0;         // taken, not written yet (the one being written too: at most 4)
    double stillMs = 0;            // a still's encoding and writing, lately (0: none yet)
    bool sound = false;            // the microphone on
    int soundChannels = 0;
    double soundDb = -99;          // its peak since the last status
    uint64_t soundOverruns = 0;
    int wbKelvin = 0;              // the white balance's temperature, lately (the frames' neutral's; 0: unknown)
    double level = 0;              // the raw frames' mean over black, of white over black, lately (0 to 1)
    // the recordings stopped and still being written: how many, their bytes still to write (the
    // buffer's and the frames waiting for an encoder, about)
    int saving = 0;
    double savingBytes = 0;
};

class Camera {
public:
    Camera();
    ~Camera();

    // Opens a camera by ID; `physicalId`: one of a logical camera's own (its ultrawide, telephoto:
    // the streams from it alone, its characteristics and results), empty: the camera as Android lists
    // it. `make`, `model`: the phone's (Build.MANUFACTURER, MODEL); its RAW16 output of `rawWidth` x
    // `rawHeight` (0, or not one of its sizes: the largest). False: no RAW16 output, or it can't be opened.
    bool open(const std::string& id, const std::string& physicalId, const std::string& make, const std::string& model, int fps,
              int rawWidth, int rawHeight, std::string* error);
    // The RAW16 stream and the preview (its window: a Surface's, sized by the app), repeating
    bool startPreview(ANativeWindow* preview, std::string* error);
    // RAW and preview ended, the device kept with a small stream of its own, the microphone on (to
    // Android both still in use: no privacy chip as open() of it again takes it up)
    void standby();
    void close();

    bool startRecording(const std::string& path, const RecordOptions& options, std::string* error);
    bool stopRecording(std::string* error);
    // The recording taken off the camera (its frames no longer fed), to be stopped by the caller
    // without holding anything up: its last frames written and its files closed take a while.
    // Its frames' capture results still go to it (a result comes after its picture: the last
    // frames' would be lost, those frames without their white balance or shading) until
    // recorderStopped, which the caller calls once stop() is done, before the recorder goes.
    std::unique_ptr<Recorder> detachRecorder();
    void recorderStopped(const Recorder* r);
    // The next raw frame as a DNG at `path` (written on a thread of its own)
    // (`open`: the file opened through it, by the path's name)
    bool takeStill(const std::string& path, bool lossless, const FileOpener& open, std::string* error);

    // Applied to the running camera at once (and kept for the next start)
    bool setExposure(const Exposure& e, std::string* error);
    // `trigger`: focus now (AF-S; its point or the whole frame), then hold
    bool setFocus(const Focus& f, bool trigger, std::string* error);
    const FocusInfo& focusInfo() const { return focusInfo_; }
    // The preview magnified `factor` times about a point (fractions of the frame as the sensor sees
    // it). 1: whole. `raw`: from the raw frames (takeRawWindow: the magnifier's window of each; 8x
    // at most), the camera's crop not used; else Android's: the camera's crop region (its
    // processed picture; the digital zoom at most; AE and AWB held meanwhile, they'd measure the
    // part shown alone). `focusScale`: the focus region's growth meanwhile (its box on the screen
    // kept the size it has unmagnified: a full screen's larger picture). Returns the factor applied
    // (0: failed)
    float setMagnify(float factor, float x, float y, bool raw, float focusScale, std::string* error);
    // The magnifier's window of the raw frame (each frame while magnified): black off, at most the
    // clip, white-balanced, of the range / 4 in 16 bits; R at its (0, 0); x, y its place in the raw frame;
    // the colour matrix (white-balanced camera RGB to linear sRGB)
    struct RawWindow {
        std::vector<uint16_t> px;
        int w = 0, h = 0, x = 0, y = 0;
        int frameW = 0, frameH = 0;   // (the raw frame's it's of: a window of another session's not taken for this one's)
        float matrix[9] = {};
        int seq = 0;
    };
    // The latest, if newer than `seen`: given to `copy`; its number, or 0
    int takeRawWindow(int seen, const std::function<void(const RawWindow&)>& copy);
    // The frame rate frames come at: manual exposure's exact one, else the AE range's
    int frameRate() const { return exposure_.mode == Exposure::kManual ? wantFps_ : fps_; }

    const std::string& cameraId() const { return id_; }
    // The lens's optical stabilization (OIS) on or off (kept: applied as a session starts)
    bool setStabilization(bool on, std::string* error);
    bool setWhiteBalance(const WhiteBalance& w, std::string* error);
    // The raw frame's white in a box (`size`: its side, a fraction of the frame's height; centred on
    // x, y: fractions of the raw frame), black taken off, clipped cells left out, the lens's colour
    // shading there undone (its map, lately): {R/G, 1, B/G} of the next frame (waits for it).
    // False: no frame, or too dark or clipped
    bool measureWhite(float size, float x, float y, float out[3], std::string* error);
    double kelvinOf(const float n[3]) const;   // (a neutral's temperature by this lens's calibration; 0: none)
    const PhoneCamera& phoneCamera() const { return camera_; }   // (its calibration: set at open)
    // When the current session began, on the sensor timestamps' clock: its frames are later, the
    // last session's earlier (the preview tells them apart by it)
    int64_t sessionStartNs() const { return sessionStartNs_; }

    // The microphone, with the camera (its sound in recordings; a level meter meanwhile)
    bool setSound(bool on, std::string* error);
    // Unprocessed (the default) or Android's camcorder processing (the microphone opened again:
    // not while recording), and our gain on it, dB (at once)
    bool setSoundMode(bool processed, float gainDb, std::string* error);
    // The microphone (an AudioDeviceInfo id; 0: Android's choice); not while recording
    bool setSoundDevice(int deviceId, std::string* error);
    // The next recording's sound: 16 or 24 bits a sample
    void setSoundBits(int bits) { soundBits_ = bits == 24 ? 24 : 16; }

    // The device's rotation, degrees clockwise from its natural orientation (OrientationEventListener's)
    void setDeviceRotation(int degrees) { deviceRotation_ = degrees; }

    // Where a recording of these crop and binning would be: the frame stored (outWidth x
    // outHeight) from the raw frame's (x, y) on, `bin` times that each way
    struct Area {
        int outWidth = 0, outHeight = 0, x = 0, y = 0, bin = 1;
    };
    Area recordArea(int cropWidth, int cropHeight, int bin, int shiftX = 0, int shiftY = 0) const;

    // The exposure aids and scopes from the raw frames (scope::Sample, about ten times a second;
    // `what` 0: none): what to make, the waveform's across (0: the frame's x, 1: its y; either way)
    // (`grey`: middle grey, stops under the clip: the vectorscope's exposure)
    void setScopes(int what, int axis, bool reversed, float grey);
    // The latest, if newer than `seen` (its number; 0: none yet): copied out under the lock
    // (`copy` given the result), its number returned; else 0
    int takeScopes(int seen, const std::function<void(const scope::Result&)>& copy);

    Status status();
    std::string takeError();   // the camera's last error, once (empty: none)

private:
    static void OnImage(void* self, AImageReader* reader);
    static void OnResult(void* self, ACameraCaptureSession*, ACaptureRequest*, const ACameraMetadata* result);
    static void OnFailed(void* self, ACameraCaptureSession*, ACaptureRequest*, ACameraCaptureFailure* failure);
    // (a physical camera's: its result among the logical camera's)
    static void OnLogicalResult(void* self, ACameraCaptureSession*, ACaptureRequest*, const ACameraMetadata* result, size_t count,
                                const char** physicalIds, const ACameraMetadata** physicalResults);
    static void OnLogicalFailed(void* self, ACameraCaptureSession*, ACaptureRequest*, ALogicalCameraCaptureFailure* failure);
    void Result(PhoneFrame f);
    static void OnDisconnected(void* self, ACameraDevice*);
    static void OnError(void* self, ACameraDevice*, int error);
    // (which sessions have requests in flight: StopAndDrain waits for none)
    static void OnSessionClosed(void* self, ACameraCaptureSession* s);
    static void OnSessionReady(void* self, ACameraCaptureSession* s);
    static void OnSessionActive(void* self, ACameraCaptureSession* s);
    void StopAndDrain(ACameraCaptureSession* s);
    std::mutex busyMutex_;
    std::condition_variable busyCv_;
    std::set<ACameraCaptureSession*> busySessions_;

    bool ReadCharacteristics(const ACameraMetadata* c, std::string* error);
    // the sensor's CFA positions; what `result` lacks from `fallback` (a physical camera's: the logical's)
    PhoneFrame FrameOf(const ACameraMetadata* result, const ACameraMetadata* fallback = nullptr) const;
    PhoneFrame Stored(const PhoneFrame& f, const Area& a) const;   // moved to a recording's frame (`a`)
    void StillLoop();
    void SetError(const std::string& e);
    void CloseSession();
    void CloseIdle();
    static void OnIdleImage(void* self, AImageReader* reader);
    int PictureRotation() const;

    ACameraManager* manager_ = nullptr;
    ACameraDevice* device_ = nullptr;
    AImageReader* reader_ = nullptr;
    ANativeWindow* rawWindow_ = nullptr;   // (the reader's)
    ANativeWindow* preview_ = nullptr;
    ACaptureSessionOutputContainer* outputs_ = nullptr;
    ACaptureSessionOutput* rawOutput_ = nullptr;
    ACaptureSessionOutput* previewOutput_ = nullptr;
    ACameraOutputTarget* rawTarget_ = nullptr;
    ACameraOutputTarget* previewTarget_ = nullptr;
    ACaptureRequest* request_ = nullptr;
    ACameraCaptureSession* session_ = nullptr;
    ACameraDevice_StateCallbacks deviceCallbacks_{};
    ACameraCaptureSession_stateCallbacks sessionCallbacks_{};
    ACameraCaptureSession_captureCallbacks captureCallbacks_{};
    ACameraCaptureSession_logicalCamera_captureCallbacks logicalCallbacks_{};
    AImageReader_ImageListener imageListener_{};

    // the camera (from its characteristics)
    std::string id_, physicalId_, make_, model_;
    PhoneCamera camera_;
    int rawW_ = 0, rawH_ = 0, bits_ = 10, fps_ = 30;
    int32_t fpsRange_[2] = {30, 30};
    std::vector<std::pair<int32_t, int32_t>> fpsRanges_;   // the AE ranges there are
    int wantFps_ = 30;           // the rate asked for (within the output's fastest): manual exposure's
    Exposure exposure_;
    Focus focus_;
    FocusInfo focusInfo_;
    int32_t regionArray_[2] = {0, 0};          // the active array regions are given in (the logical camera's)
    float maxZoom_ = 1;                         // SCALER_AVAILABLE_MAX_DIGITAL_ZOOM (the logical camera's)
    std::atomic<float> magnify_{1}, magnifyX_{0.5f}, magnifyY_{0.5f};   // (the frames' thread reads them)
    std::atomic<bool> magnifyRaw_{true};
    float focusScale_ = 1;   // (setMagnify's: the focus region's growth while magnified)
    std::mutex windowMutex_;
    RawWindow window_, windowWork_;   // (the latest, under windowMutex_; the one being made)
    std::vector<uint16_t> windowLut_;   // (each CFA position's raw value to the window's: 4 tables)
    float windowLutKey_[9] = {};        // (its gains, white, blacks and first R)
    void Window(const uint16_t* px, size_t stride);
    void UpdateColour();   // (scopeGain_, scopeMatrix_ from the latest result's neutral; mutex_ held)
    // the frame shown (the RAW frame's aspect, the middle of the active array) in regionArray_: x, y, w, h
    void Shown(double* x, double* y, double* w, double* h) const;
    void SetCropEntries();                      // to request_
    std::atomic<int> afState_{0};
    std::atomic<int> aeState_{0};
    bool ApplyExposure(std::string* error);   // to request_, the repeating request again
    void SetFocusEntries(bool trigger);         // to request_
    bool Repeat(std::string* error);            // request_ as the repeating request
    bool CaptureOnce(std::string* error);       // request_ once (an AF trigger)
    float blackPattern_[4] = {};
    int offX_ = 0, offY_ = 0;   // the raw frame's first R (the recorded frames start on one)
    int wantW_ = 0, wantH_ = 0; // the RAW16 size asked for
    // the RAW16 frame on the active array: from (areaX_, areaY_), scale_ sensor pixels a raw one
    int scale_ = 1, areaX_ = 0, areaY_ = 0;
    Area area_;                 // the recording's (Stored() moves the PFRMs to it; recMutex_)
    int mapW_ = 0, mapH_ = 0;   // the lens shading map's size (0: none)
    bool frontFacing_ = false;
    std::atomic<int64_t> sessionStartNs_{0};
    // (the RAW reader's frames taken while it's open; held while a frame's callback runs)
    std::atomic<bool> readerOpen_{false};
    std::mutex imageMutex_;
    // standby's stream: small frames, let go of as they come (to Android, the camera still in use)
    AImageReader* idleReader_ = nullptr;
    AImageReader_ImageListener idleListener_{};
    ANativeWindow* idleWindow_ = nullptr;
    ACaptureSessionOutputContainer* idleOutputs_ = nullptr;
    ACaptureSessionOutput* idleOutput_ = nullptr;
    ACameraOutputTarget* idleTarget_ = nullptr;
    ACaptureRequest* idleRequest_ = nullptr;
    ACameraCaptureSession* idleSession_ = nullptr;
    ACameraCaptureSession_stateCallbacks idleCallbacks_{};
    std::atomic<bool> idleOpen_{false};
    std::mutex idleMutex_;
    std::atomic<bool> ois_{true};   // (the results' thread reads it, for its log)
    WhiteBalance wb_;
    // (the callbacks' and the request's: a temperature's neutral, else none; the camera's colour
    // transform lately, for the preview of a temperature)
    mutable std::mutex wbMutex_;
    int wbKelvinNow_ = 0;
    double wbNeutral_[3] = {1, 1, 1};
    ACameraMetadata_rational wbTransform_[9] = {};
    bool wbTransformKnown_ = false;
    void KeepTransform(const ACameraMetadata* r);
    // (measureWhite's: asked, its box's side, the result; under mutex_)
    bool measureAsked_ = false, measureDone_ = false;
    float measureSize_ = 0.125f, measureX_ = 0.5f, measureY_ = 0.5f;
    double level_ = 0;        // (the frames' mean, lately: Level, every fourth frame; under mutex_)
    unsigned levelCount_ = 0;
    void Level(const uint16_t* px, size_t stride);
    double measured_[3] = {0, 0, 0};
    void Measure(const uint16_t* px, size_t stride);
    // (the scopes': asked; the colours lately, from the results; the latest made, its number)
    std::atomic<int> scopeWhat_{0}, scopeAxis_{0};
    std::atomic<bool> scopeReversed_{false};
    std::atomic<float> scopeGrey_{-3.5f};
    int64_t scopeLastTs_ = 0;   // (OnImage's)
    float scopeGain_[3] = {1, 1, 1}, scopeMatrix_[9] = {};   // (under mutex_: Scopes)
    double scopeNeutral_[3] = {0, 0, 0};
    std::mutex scopeMutex_;
    scope::Result scopeWork_, scopeReady_;
    int scopeSeq_ = 0;
    double scopeMs_ = 0;
    // (the frame's cells gathered in the callback, a cell every 4 pixels, side by side: made into
    // the scopes on a thread of their own, the callback free meanwhile; a frame skipped while busy)
    std::thread scopeThread_;
    std::condition_variable scopeCv_;
    bool scopeQuit_ = false, scopeBusy_ = false;   // (under scopeMutex_)
    std::vector<uint16_t> scopeCells_;
    std::vector<float> scopeShading_;   // (the latest result's map, its greens as the cells')
    scope::Frame scopeFrame_;
    scope::Settings scopeSettings_;
    // (the overlay alone, or with the scopes too: `all`; false: busy, nothing taken)
    bool Scopes(const uint16_t* px, size_t stride, bool all);
    void ScopeLoop();
    std::atomic<bool> oisLogged_{false};
    std::atomic<int> oisResults_{0};
    // (the capture results taken: not while open() rewrites what FrameOf and Stored read, until
    // startPreview's session; the old session's still in flight then left out)
    std::mutex resultMutex_;
    bool resultsOpen_ = false;
    void LogOis(const ACameraMetadata* r);
    clockid_t timestampClock_ = CLOCK_MONOTONIC;   // the sensor timestamps' (REALTIME: CLOCK_BOOTTIME)
    SoundInput sound_;

public:
    // The sound meter's peaks since the last call (db[2]); its channels, 0: no sound
    int soundMeter(double* db) { return sound_.takeMeterDb(db); }

private:
    std::atomic<bool> soundWanted_{false};   // (sound in the next recording)
    bool soundProcessed_ = false;
    int soundDevice_ = 0;
    std::atomic<int> soundBits_{24};
    std::atomic<bool> recSound_{false};      // (in this one)
    std::atomic<int> deviceRotation_{0};

    // recording
    std::unique_ptr<Recorder> recorder_;
    // (detached, stopping: still given their frames' results, each with its area; recMutex_)
    std::vector<std::pair<Recorder*, Area>> closing_;
    std::atomic<bool> recording_{false};
    std::mutex recMutex_;   // recorder_ start/stop against the callbacks
    int64_t recStartNs_ = 0;

    // the latest results (stills, the status), and the frame rate
    std::mutex mutex_;
    std::deque<PhoneFrame> results_;
    std::deque<int64_t> frameTimes_;
    std::string error_, lastStill_;

    // stills
    // (the camera's as it was asked for: open() may change it while the still is written)
    struct StillJob {
        std::string path;
        FileOpener open;
        bool lossless = true;
        int rotation = 0;
        int width = 0, height = 0, bits = 0;
        float black[4] = {};
        std::shared_ptr<const PhoneCamera> camera;
        std::vector<uint16_t> pixels;
        int64_t timestamp = -1;   // -1: waiting for a frame
    };
    std::deque<StillJob> stills_;   // (under mutex_)
    double stillMs_ = 0;            // (a still's time to write, lately; mutex_)
    bool stillWriting_ = false;     // (one taken off stills_, being written; mutex_)
    std::condition_variable stillCv_;
    std::thread stillThread_;
    bool stillQuit_ = false;
};

}  // namespace mlvcam::app
