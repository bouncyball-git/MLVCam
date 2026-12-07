// The camera, in native code (NDK Camera2): a RAW16 stream at the sensor's full size beside a
// preview, every raw frame straight from the image reader's buffer into the recorder (no Java, no
// copy but the recorder's own), every capture result to it as the frame's PFRM; stills taken from
// the same stream as DNGs.
//
// The frames are recorded RGGB (MLV-App takes every frame as RGGB): a sensor of another CFA has its
// frames started one column and/or row in (two columns or rows fewer), its per-CFA-position values
// (black levels, noise profile, the shading map's two greens) moved to match. Stills keep the
// whole frame and the sensor's CFA (a DNG says which).
//
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "mlv/mlv_phone.h"
#include "rec/recorder.h"

#include <atomic>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <condition_variable>
#include <deque>
#include <media/NdkImageReader.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mlvrec::app {

struct RecordOptions {
    bool lj92 = true;
    bool nativeMeta = false;  // PCAM/PFRM as blocks of their own (else DEBG)
    size_t ringBytes = 256u << 20;
    uint64_t splitBytes = 0;
};

struct Status {
    bool open = false, previewing = false, recording = false;
    int rawWidth = 0, rawHeight = 0, bits = 0, fps = 0;
    double measuredFps = 0;        // raw frames a second, lately
    int iso = 0;
    int64_t exposureNs = 0;
    RecorderStats rec;
    double recordSeconds = 0;
    std::string lastStill, error;  // the last still written; the last error
    int stillsPending = 0;
};

class Camera {
public:
    Camera();
    ~Camera();

    // Opens a camera by ID; `make`, `model`: the phone's (Build.MANUFACTURER, MODEL). False: no
    // RAW16 output, or it can't be opened.
    bool open(const std::string& id, const std::string& make, const std::string& model, int fps, std::string* error);
    // The RAW16 stream and the preview (its window: a Surface's, sized by the app), repeating
    bool startPreview(ANativeWindow* preview, std::string* error);
    void close();

    bool startRecording(const std::string& path, const RecordOptions& options, std::string* error);
    bool stopRecording(std::string* error);
    // The recording taken off the camera (its frames no longer fed), to be stopped by the caller
    // without holding anything up: its last frames written and its files closed take a while
    std::unique_ptr<Recorder> detachRecorder();
    // The next raw frame as a DNG at `path` (written on a thread of its own)
    bool takeStill(const std::string& path, bool lossless, std::string* error);

    // The device's rotation, degrees clockwise from its natural orientation (OrientationEventListener's)
    void setDeviceRotation(int degrees) { deviceRotation_ = degrees; }

    Status status();
    std::string takeError();   // the camera's last error, once (empty: none)
    int rawWidth() const { return rawW_; }
    int rawHeight() const { return rawH_; }

private:
    static void OnImage(void* self, AImageReader* reader);
    static void OnResult(void* self, ACameraCaptureSession*, ACaptureRequest*, const ACameraMetadata* result);
    static void OnFailed(void* self, ACameraCaptureSession*, ACaptureRequest*, ACameraCaptureFailure* failure);
    static void OnDisconnected(void* self, ACameraDevice*);
    static void OnError(void* self, ACameraDevice*, int error);
    static void OnSessionClosed(void*, ACameraCaptureSession*) {}
    static void OnSessionReady(void*, ACameraCaptureSession*) {}
    static void OnSessionActive(void*, ACameraCaptureSession*) {}

    bool ReadCharacteristics(const ACameraMetadata* c, std::string* error);
    PhoneFrame FrameOf(const ACameraMetadata* result) const;  // the sensor's CFA positions
    PhoneFrame Stored(const PhoneFrame& f) const;             // moved to the recorded frame's
    void StillLoop();
    void SetError(const std::string& e);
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
    AImageReader_ImageListener imageListener_{};

    // the camera (from its characteristics)
    std::string id_, make_, model_;
    PhoneCamera camera_;
    int rawW_ = 0, rawH_ = 0, bits_ = 10, fps_ = 30;
    int32_t fpsRange_[2] = {30, 30};
    float blackPattern_[4] = {};
    int offX_ = 0, offY_ = 0;   // where the recorded (RGGB) frame starts in the raw one
    int mapW_ = 0, mapH_ = 0;   // the lens shading map's size (0: none)
    bool frontFacing_ = false;
    std::atomic<int> deviceRotation_{0};

    // recording
    std::unique_ptr<Recorder> recorder_;
    std::atomic<bool> recording_{false};
    std::mutex recMutex_;   // recorder_ start/stop against the callbacks
    int64_t recStartNs_ = 0;

    // the latest results (stills, the status), and the frame rate
    std::mutex mutex_;
    std::deque<PhoneFrame> results_;
    std::deque<int64_t> frameTimes_;
    std::string error_, lastStill_;

    // stills
    struct StillJob {
        std::string path;
        bool lossless = true;
        int rotation = 0;
        std::vector<uint16_t> pixels;
        int64_t timestamp = -1;   // -1: waiting for a frame
    };
    std::deque<StillJob> stills_;   // (under mutex_)
    std::condition_variable stillCv_;
    std::thread stillThread_;
    bool stillQuit_ = false;
};

}  // namespace mlvrec::app
