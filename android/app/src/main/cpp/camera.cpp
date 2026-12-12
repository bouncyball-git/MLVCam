// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "camera.h"
#include "motion.h"

#include "color/white_balance.h"
#include "dng/dng_writer.h"
#include "mlv/mlv_blocks.h"

#include <algorithm>
#include <android/log.h>
#include <chrono>
#include <android/native_window.h>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <ctime>
#include <sys/resource.h>
#include <unistd.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "MLVCam", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "MLVCam", __VA_ARGS__)

namespace mlvcam::app {
namespace {

constexpr int kRawImages = 4;        // the image reader's buffers
constexpr size_t kResultsKept = 32;  // capture results kept for stills

int64_t Now() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

bool Entry(const ACameraMetadata* m, uint32_t tag, ACameraMetadata_const_entry* e) {
    return m && ACameraMetadata_getConstEntry(m, tag, e) == ACAMERA_OK && e->count > 0;
}

void Matrix(const ACameraMetadata* m, uint32_t tag, Rational* out, bool* given) {
    ACameraMetadata_const_entry e;
    if (Entry(m, tag, &e) && e.count >= 9) {
        for (int i = 0; i < 9; ++i) out[i] = {e.data.r[i].numerator, e.data.r[i].denominator};
        if (given) *given = true;
    }
}

// MLV_CFA_* (DNG's CFAPattern bytes: 0 R, 1 G, 2 B at (x & 1) + 2 (y & 1)) of Android's arrangement
uint32_t CfaOf(uint8_t arrangement) {
    switch (arrangement) {
        case ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB: return MLV_CFA_RGGB;
        case ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG: return MLV_CFA_GRBG;
        case ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GBRG: return MLV_CFA_GBRG;
        case ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_BGGR: return MLV_CFA_BGGR;
        default: return 0;
    }
}

int BitsOf(int white) {
    int bits = 8;
    while (bits < 16 && (1 << bits) <= white) ++bits;
    return bits;
}

}  // namespace

Camera::Camera() {
    manager_ = ACameraManager_create();
    stillThread_ = std::thread(&Camera::StillLoop, this);
    scopeThread_ = std::thread(&Camera::ScopeLoop, this);
}

Camera::~Camera() {
    close();
    {
        std::lock_guard<std::mutex> lk(mutex_);
        stillQuit_ = true;
    }
    stillCv_.notify_all();
    stillThread_.join();
    {
        std::lock_guard<std::mutex> lk(scopeMutex_);
        scopeQuit_ = true;
    }
    scopeCv_.notify_all();
    scopeThread_.join();
    if (manager_) ACameraManager_delete(manager_);
}

void Camera::SetError(const std::string& e) {
    LOGE("%s", e.c_str());
    std::lock_guard<std::mutex> lk(mutex_);
    error_ = e;
}

bool Camera::ReadCharacteristics(const ACameraMetadata* c, std::string* error) {
    ACameraMetadata_const_entry e;
    timestampClock_ = Entry(c, ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE, &e) && e.data.u8[0] == ACAMERA_SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME
                          ? CLOCK_BOOTTIME
                          : CLOCK_MONOTONIC;
    bool raw = false;
    if (Entry(c, ACAMERA_REQUEST_AVAILABLE_CAPABILITIES, &e))
        for (uint32_t i = 0; i < e.count; ++i) raw = raw || e.data.u8[i] == ACAMERA_REQUEST_AVAILABLE_CAPABILITIES_RAW;
    // the RAW16 output asked for, else the largest
    rawW_ = rawH_ = 0;
    bool wanted = false;
    if (Entry(c, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e))
        for (uint32_t i = 0; i + 3 < e.count; i += 4) {
            const int32_t* s = e.data.i32 + i;
            if (s[0] != AIMAGE_FORMAT_RAW16 || s[3] != ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT || wanted) continue;
            if (s[1] == wantW_ && s[2] == wantH_) rawW_ = s[1], rawH_ = s[2], wanted = true;
            else if (int64_t(s[1]) * s[2] > int64_t(rawW_) * rawH_) rawW_ = s[1], rawH_ = s[2];
        }
    if (!raw || !rawW_) {
        if (error) *error = "camera " + id_ + " has no RAW16 output";
        return false;
    }
    if (!Entry(c, ACAMERA_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT, &e) || !CfaOf(e.data.u8[0])) {
        if (error) *error = "camera " + id_ + " has no Bayer sensor";
        return false;
    }
    PhoneCamera& p = camera_;
    p = PhoneCamera();
    p.sensorCfa = CfaOf(e.data.u8[0]);
    p.storedCfa = MLV_CFA_RGGB;
    // RGGB from the cell's R on: R at (x, y) of the 2x2 cell, the recorded frame starts there
    offX_ = offY_ = 0;
    for (int k = 0; k < 4; ++k)
        if (uint8_t(p.sensorCfa >> (8 * k)) == 0) offX_ = k & 1, offY_ = k >> 1;

    p.whiteLevel = 1023;
    if (Entry(c, ACAMERA_SENSOR_INFO_WHITE_LEVEL, &e)) p.whiteLevel = uint16_t(std::clamp(e.data.i32[0], 1, 65535));
    bits_ = BitsOf(p.whiteLevel);
    if (Entry(c, ACAMERA_SENSOR_BLACK_LEVEL_PATTERN, &e) && e.count >= 4)
        for (int i = 0; i < 4; ++i) blackPattern_[i] = float(e.data.i32[i]);

    bool given2 = false, forward = false, calibration = false;
    p.illuminant1 = 21;
    if (Entry(c, ACAMERA_SENSOR_REFERENCE_ILLUMINANT1, &e)) p.illuminant1 = e.data.u8[0];
    Matrix(c, ACAMERA_SENSOR_COLOR_TRANSFORM1, p.colorMatrix1, nullptr);
    Matrix(c, ACAMERA_SENSOR_COLOR_TRANSFORM2, p.colorMatrix2, &given2);
    if (given2 && Entry(c, ACAMERA_SENSOR_REFERENCE_ILLUMINANT2, &e)) p.illuminant2 = e.data.u8[0];
    else given2 = false;
    Matrix(c, ACAMERA_SENSOR_CALIBRATION_TRANSFORM1, p.calibration1, &calibration);
    Matrix(c, ACAMERA_SENSOR_CALIBRATION_TRANSFORM2, p.calibration2, nullptr);
    Matrix(c, ACAMERA_SENSOR_FORWARD_MATRIX1, p.forward1, &forward);
    Matrix(c, ACAMERA_SENSOR_FORWARD_MATRIX2, p.forward2, nullptr);
    p.flags = (given2 ? PhoneCamera::kIlluminant2 : 0) | (forward ? PhoneCamera::kForward : 0) |
              (calibration ? PhoneCamera::kCalibration : 0);

    // The largest RAW16 frame is the pre-correction active array (as DngCreator takes it); a smaller
    // one (a sensor mode: binned, cropped) is taken as its centre at the integer scale that fits
    int32_t area[4] = {0, 0, rawW_, rawH_};   // left, top, width, height
    if (Entry(c, ACAMERA_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, &e) && e.count >= 4) std::copy_n(e.data.i32, 4, area);
    p.activeArray[0] = area[0];
    p.activeArray[1] = area[1];
    p.activeArray[2] = area[0] + area[2];
    p.activeArray[3] = area[1] + area[3];
    scale_ = std::max(1, std::min(area[2] / rawW_, area[3] / rawH_));
    areaX_ = area[0] + (area[2] - rawW_ * scale_) / 2;
    areaY_ = area[1] + (area[3] - rawH_ * scale_) / 2;
    if (Entry(c, ACAMERA_SENSOR_ORIENTATION, &e)) p.sensorOrientation = uint16_t(e.data.i32[0]);
    frontFacing_ = false;
    if (Entry(c, ACAMERA_LENS_FACING, &e)) {
        frontFacing_ = e.data.u8[0] == ACAMERA_LENS_FACING_FRONT;
        p.lensFacing = e.data.u8[0] == ACAMERA_LENS_FACING_FRONT ? 1 : e.data.u8[0] == ACAMERA_LENS_FACING_BACK ? 0 : 2;
    }
    if (Entry(c, ACAMERA_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &e)) p.focalLength = e.data.f[0];
    if (Entry(c, ACAMERA_LENS_INFO_AVAILABLE_APERTURES, &e)) p.aperture = e.data.f[0];
    if (Entry(c, ACAMERA_SENSOR_INFO_PHYSICAL_SIZE, &e) && e.count >= 2) p.sensorSize[0] = e.data.f[0], p.sensorSize[1] = e.data.f[1];
    focusInfo_ = {};
    if (Entry(c, ACAMERA_CONTROL_AF_AVAILABLE_MODES, &e))
        for (uint32_t i = 0; i < e.count; ++i) focusInfo_.autofocus = focusInfo_.autofocus || e.data.u8[i] != ACAMERA_CONTROL_AF_MODE_OFF;
    if (Entry(c, ACAMERA_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &e)) focusInfo_.minimumDiopters = e.data.f[0];
    if (Entry(c, ACAMERA_LENS_INFO_HYPERFOCAL_DISTANCE, &e)) focusInfo_.hyperfocalDiopters = e.data.f[0];
    if (Entry(c, ACAMERA_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, &e)) focusInfo_.calibration = e.data.u8[0];
    if (focusInfo_.minimumDiopters <= 0) focusInfo_.autofocus = false;   // (fixed focus)
    mapW_ = mapH_ = 0;
    if (Entry(c, ACAMERA_LENS_INFO_SHADING_MAP_SIZE, &e) && e.count >= 2) mapW_ = e.data.i32[0], mapH_ = e.data.i32[1];
    p.manufacturer = make_;
    p.model = model_;
    p.cameraId = physicalId_.empty() ? id_ : id_ + "/" + physicalId_;
    p.software = "MLVCam " MLVCAM_VERSION;

    // the frame rate: the one asked for, if RAW16 at full size is that fast; an AE range ending there
    int64_t minDuration = 0;
    if (Entry(c, ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, &e))
        for (uint32_t i = 0; i + 3 < e.count; i += 4) {
            const int64_t* d = e.data.i64 + i;
            if (d[0] == AIMAGE_FORMAT_RAW16 && d[1] == rawW_ && d[2] == rawH_) minDuration = d[3];
        }
    const int maxFps = minDuration > 0 ? int(1e9 / double(minDuration) + 0.01) : fps_;
    int want = std::min(fps_, std::max(1, maxFps));
    wantFps_ = want;
    int best[2] = {0, 0};
    fpsRanges_.clear();
    if (Entry(c, ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e))
        for (uint32_t i = 0; i + 1 < e.count; i += 2) {
            const int lo = e.data.i32[i], hi = e.data.i32[i + 1];
            fpsRanges_.emplace_back(lo, hi);
            if (hi > want) continue;
            // the highest top; then the highest bottom (a steady rate)
            if (hi > best[1] || (hi == best[1] && lo > best[0])) best[0] = lo, best[1] = hi;
        }
    if (best[1] > 0) {
        fpsRange_[0] = best[0];
        fpsRange_[1] = best[1];
        fps_ = best[1];
    } else {
        fpsRange_[0] = fpsRange_[1] = fps_ = want;
    }
    LOGI("camera %s: RAW16 %dx%d, %d bits, CFA %08x (recorded from %d,%d), %d fps (range %d-%d, sensor max %d), map %dx%d",
         p.cameraId.c_str(), rawW_, rawH_, bits_, p.sensorCfa, offX_, offY_, fps_, fpsRange_[0], fpsRange_[1], maxFps, mapW_, mapH_);
    return true;
}

bool Camera::open(const std::string& id, const std::string& physicalId, const std::string& make, const std::string& model, int fps,
                  int rawWidth, int rawHeight, std::string* error) {
    // the same camera device (another of its lenses, size or rate): kept open, its session made
    // again; so is the microphone (opening either again, Android shows its status bar a while)
    const bool keep = device_ && id == id_ && !recording_;
    {   // (the old session's results still in flight: left out, what they're read by changing now)
        std::lock_guard<std::mutex> lk(resultMutex_);
        resultsOpen_ = false;
    }
    if (keep) CloseSession();
    else close();
    wantW_ = rawWidth;
    wantH_ = rawHeight;
    id_ = id;
    physicalId_ = physicalId;
    make_ = make;
    model_ = model;
    fps_ = fps > 0 ? fps : 30;
    ACameraMetadata* chars = nullptr;
    const std::string& charsId = physicalId.empty() ? id : physicalId;
    if (ACameraManager_getCameraCharacteristics(manager_, charsId.c_str(), &chars) != ACAMERA_OK) {
        if (error) *error = "no camera " + charsId;
        return false;
    }
    bool ok = ReadCharacteristics(chars, error);
    ACameraMetadata_free(chars);
    if (!ok) return false;
    // Regions are in the active array of the camera the requests go to (a lens's: the logical one's;
    // its lenses take no focus settings of their own)
    regionArray_[0] = regionArray_[1] = 0;
    if (ACameraManager_getCameraCharacteristics(manager_, id.c_str(), &chars) == ACAMERA_OK) {
        ACameraMetadata_const_entry e;
        if (Entry(chars, ACAMERA_SENSOR_INFO_ACTIVE_ARRAY_SIZE, &e) && e.count >= 4)
            regionArray_[0] = e.data.i32[2] - e.data.i32[0], regionArray_[1] = e.data.i32[3] - e.data.i32[1];
        maxZoom_ = Entry(chars, ACAMERA_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &e) ? std::max(1.0f, e.data.f[0]) : 1.0f;
        ACameraMetadata_free(chars);
    }
    if (!keep) {
        deviceCallbacks_.context = this;
        deviceCallbacks_.onDisconnected = OnDisconnected;
        deviceCallbacks_.onError = OnError;
        const camera_status_t st = ACameraManager_openCamera(manager_, id.c_str(), &deviceCallbacks_, &device_);
        if (st != ACAMERA_OK) {
            device_ = nullptr;
            if (error) *error = "can't open camera " + id + " (" + std::to_string(int(st)) + ")";
            return false;
        }
    }
    std::lock_guard<std::mutex> lk(mutex_);
    error_.clear();
    results_.clear();
    frameTimes_.clear();
    return true;
}

bool Camera::startPreview(ANativeWindow* preview, std::string* error) {
    preview_ = preview;  // (the caller's reference, ours now: released by CloseSession, whatever fails)
    if (!device_) {
        if (error) *error = "no camera open";
        return false;
    }
    auto fail = [&](const char* what, int st) {
        if (error) *error = std::string(what) + " failed (" + std::to_string(st) + ")";
        return false;
    };
    {   // (the last session closed: its frames all earlier than now)
        timespec ts;
        clock_gettime(timestampClock_, &ts);
        sessionStartNs_ = int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
    }
    media_status_t ms = AImageReader_new(rawW_, rawH_, AIMAGE_FORMAT_RAW16, kRawImages, &reader_);
    if (ms != AMEDIA_OK) {
        reader_ = nullptr;
        return fail("AImageReader_new", ms);
    }
    imageListener_.context = this;
    imageListener_.onImageAvailable = OnImage;
    readerOpen_ = true;
    AImageReader_setImageListener(reader_, &imageListener_);
    AImageReader_getWindow(reader_, &rawWindow_);
    ANativeWindow_acquire(rawWindow_);

    camera_status_t st;
    ACaptureSessionOutputContainer_create(&outputs_);
    // (a physical camera's: both streams from it)
    auto output = [&](ANativeWindow* w, ACaptureSessionOutput** out) {
        return physicalId_.empty() ? ACaptureSessionOutput_create(w, out) : ACaptureSessionPhysicalOutput_create(w, physicalId_.c_str(), out);
    };
    if ((st = output(rawWindow_, &rawOutput_)) != ACAMERA_OK) return fail("the RAW output", st);
    ACaptureSessionOutputContainer_add(outputs_, rawOutput_);
    if (preview_) {
        if ((st = output(preview_, &previewOutput_)) != ACAMERA_OK) return fail("the preview output", st);
        ACaptureSessionOutputContainer_add(outputs_, previewOutput_);
    }
    if ((st = ACameraDevice_createCaptureRequest(device_, TEMPLATE_RECORD, &request_)) != ACAMERA_OK)
        return fail("createCaptureRequest", st);
    ACameraOutputTarget_create(rawWindow_, &rawTarget_);
    ACaptureRequest_addTarget(request_, rawTarget_);
    if (preview_) {
        ACameraOutputTarget_create(preview_, &previewTarget_);
        ACaptureRequest_addTarget(request_, previewTarget_);
    }
    const uint8_t shadingOn = ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE_ON, stabOff = ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_STATISTICS_LENS_SHADING_MAP_MODE, 1, &shadingOn);
    ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE, 1, &stabOff);
    const uint8_t ois = ois_ ? ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_ON : ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_LENS_OPTICAL_STABILIZATION_MODE, 1, &ois);
    oisLogged_ = false;
    oisResults_ = 0;
    ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, fpsRange_);

    sessionCallbacks_.context = this;
    sessionCallbacks_.onClosed = OnSessionClosed;
    sessionCallbacks_.onReady = OnSessionReady;
    sessionCallbacks_.onActive = OnSessionActive;
    if ((st = ACameraDevice_createCaptureSession(device_, outputs_, &sessionCallbacks_, &session_)) != ACAMERA_OK) {
        session_ = nullptr;
        return fail("createCaptureSession", st);
    }
    {
        std::lock_guard<std::mutex> lk(resultMutex_);
        resultsOpen_ = true;
    }
    captureCallbacks_ = {};
    captureCallbacks_.context = this;
    captureCallbacks_.onCaptureCompleted = OnResult;
    captureCallbacks_.onCaptureFailed = OnFailed;
    logicalCallbacks_ = {};
    logicalCallbacks_.context = this;
    logicalCallbacks_.onLogicalCameraCaptureCompleted = OnLogicalResult;
    logicalCallbacks_.onLogicalCameraCaptureFailed = OnLogicalFailed;
    magnify_ = 1;   // (a new camera: whole)
    SetCropEntries();
    SetFocusEntries(false);
    if (!ApplyExposure(error)) return false;
    // AF-S: focused once as it starts
    if (focus_.mode == Focus::kSingle && focusInfo_.autofocus) {
        SetFocusEntries(true);
        CaptureOnce(nullptr);
        SetFocusEntries(false);
    }
    return true;
}

bool Camera::Repeat(std::string* error) {
    const camera_status_t st = physicalId_.empty()
                                   ? ACameraCaptureSession_setRepeatingRequest(session_, &captureCallbacks_, 1, &request_, nullptr)
                                   : ACameraCaptureSession_logicalCamera_setRepeatingRequest(session_, &logicalCallbacks_, 1, &request_, nullptr);
    if (st != ACAMERA_OK) {
        if (error) *error = "setRepeatingRequest failed (" + std::to_string(int(st)) + ")";
        return false;
    }
    return true;
}

bool Camera::CaptureOnce(std::string* error) {
    const camera_status_t st = physicalId_.empty()
                                   ? ACameraCaptureSession_capture(session_, &captureCallbacks_, 1, &request_, nullptr)
                                   : ACameraCaptureSession_logicalCamera_capture(session_, &logicalCallbacks_, 1, &request_, nullptr);
    if (st != ACAMERA_OK) {
        if (error) *error = "capture failed (" + std::to_string(int(st)) + ")";
        return false;
    }
    return true;
}

void Camera::SetFocusEntries(bool trigger) {
    const Focus& f = focus_;
    if (!focusInfo_.autofocus) return;   // (fixed focus: as the camera has it)
    const uint8_t mode = f.mode == Focus::kManual   ? ACAMERA_CONTROL_AF_MODE_OFF
                         : f.mode == Focus::kSingle ? ACAMERA_CONTROL_AF_MODE_AUTO
                                                    : ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AF_MODE, 1, &mode);
    if (f.mode == Focus::kManual) {
        const float d = std::clamp(f.diopters, 0.0f, focusInfo_.minimumDiopters);
        ACaptureRequest_setEntry_float(request_, ACAMERA_LENS_FOCUS_DISTANCE, 1, &d);
    }
    // the point: a square a twelfth of the frame's short side, in the requests' active array
    if (f.mode != Focus::kManual && f.x >= 0 && f.y >= 0 && regionArray_[0] > 0 && rawW_ > 0 && rawH_ > 0) {
        const double aw = regionArray_[0], ah = regionArray_[1];
        double vx, vy, vw, vh;
        Shown(&vx, &vy, &vw, &vh);
        const double cx = vx + f.x * vw, cy = vy + f.y * vh, half = std::min(vw, vh) / 24 / magnify_ * (magnify_ > 1 ? focusScale_ : 1);   // (as shown)
        int32_t region[5] = {int32_t(std::max(0.0, cx - half)), int32_t(std::max(0.0, cy - half)), int32_t(std::min(aw - 1, cx + half)),
                             int32_t(std::min(ah - 1, cy + half)), 1000};
        ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AF_REGIONS, 5, region);
    } else {
        ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AF_REGIONS, 0, nullptr);   // (the camera's own choice)
    }
    const uint8_t t = trigger ? ACAMERA_CONTROL_AF_TRIGGER_START : ACAMERA_CONTROL_AF_TRIGGER_IDLE;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AF_TRIGGER, 1, &t);
}

void Camera::Shown(double* x, double* y, double* w, double* h) const {
    const double aw = regionArray_[0], ah = regionArray_[1], aspect = rawH_ > 0 ? double(rawW_) / rawH_ : aw / ah;
    *w = std::min(aw, ah * aspect);
    *h = *w / aspect;
    *x = (aw - *w) / 2;
    *y = (ah - *h) / 2;
}

void Camera::SetCropEntries() {
    if (regionArray_[0] <= 0) return;
    double vx, vy, vw, vh;
    Shown(&vx, &vy, &vw, &vh);
    int32_t crop[4] = {0, 0, regionArray_[0], regionArray_[1]};   // left, top, width, height
    if (magnify_ > 1 && !magnifyRaw_) {   // (Android's magnifier; the RAW one's ours: whole)
        const double w = vw / magnify_, h = vh / magnify_;
        const double l = std::clamp(vx + magnifyX_ * vw - w / 2, vx, vx + vw - w);
        const double t = std::clamp(vy + magnifyY_ * vh - h / 2, vy, vy + vh - h);
        crop[0] = int32_t(l), crop[1] = int32_t(t), crop[2] = int32_t(w), crop[3] = int32_t(h);
    }
    ACaptureRequest_setEntry_i32(request_, ACAMERA_SCALER_CROP_REGION, 4, crop);
}

float Camera::setMagnify(float factor, float x, float y, bool raw, float focusScale, std::string* error) {
    magnifyRaw_ = raw;
    focusScale_ = std::clamp(focusScale, 1.0f, 4.0f);
    magnify_ = std::clamp(factor, 1.0f, raw ? 8.0f : maxZoom_);
    magnifyX_ = std::clamp(x, 0.0f, 1.0f);
    magnifyY_ = std::clamp(y, 0.0f, 1.0f);
    if (!session_) return magnify_;
    SetCropEntries();
    SetFocusEntries(false);
    if (!ApplyExposure(error)) return 0;   // (the focus region's size, as shown; Android's: AE, AWB held)
    LOGI("magnify %.1fx at %.2f,%.2f, %s", magnify_.load(), magnifyX_.load(), magnifyY_.load(), raw ? "RAW" : "Android's");
    return magnify_;
}

bool Camera::setFocus(const Focus& f, bool trigger, std::string* error) {
    // (AF-C from AF-S: a cancel first, lest the lens stay locked)
    const bool cancel = session_ && focus_.mode == Focus::kSingle && f.mode != Focus::kSingle;
    focus_ = f;
    if (!session_) return true;
    if (cancel && focusInfo_.autofocus) {
        const uint8_t c = ACAMERA_CONTROL_AF_TRIGGER_CANCEL;
        ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AF_TRIGGER, 1, &c);
        if (!CaptureOnce(error)) return false;
    }
    if (trigger && f.mode == Focus::kSingle && focusInfo_.autofocus) {
        SetFocusEntries(true);
        if (!CaptureOnce(error)) return false;
    }
    SetFocusEntries(false);
    if (!Repeat(error)) return false;
    if (f.mode != Focus::kManual || trigger || cancel)   // (not each step of MF's bar)
        LOGI("focus: %s, point %.2f,%.2f%s", f.mode == Focus::kManual ? "MF" : f.mode == Focus::kSingle ? "AF-S" : "AF-C", f.x, f.y,
             trigger ? ", triggered" : "");
    return true;
}

bool Camera::setWhiteBalance(const WhiteBalance& w, std::string* error) {
    wb_ = w;
    if (!session_) return true;   // (applied as the session starts)
    if (!ApplyExposure(error)) return false;
    if (w.kelvin > 0) LOGI("white balance: %d K, tint %+d", w.kelvin, w.tint);
    else if (w.neutralR > 0 && w.neutralB > 0) LOGI("white balance: measured, neutral %.3f 1 %.3f", w.neutralR, w.neutralB);
    else LOGI("white balance: AWB mode %d", w.awbMode);
    return true;
}

double Camera::kelvinOf(const float n[3]) const {
    const double d[3] = {n[0], n[1], n[2]};
    return color::kelvinOf(camera_, d);
}

bool Camera::measureWhite(float size, float x, float y, float out[3], std::string* error) {
    std::unique_lock<std::mutex> lk(mutex_);
    if (!session_) {
        if (error) *error = "the camera isn't running";
        return false;
    }
    measureSize_ = std::clamp(size, 0.02f, 1.0f);
    measureX_ = std::clamp(x, 0.0f, 1.0f);
    measureY_ = std::clamp(y, 0.0f, 1.0f);
    measureAsked_ = true;
    measureDone_ = false;
    if (!stillCv_.wait_for(lk, std::chrono::seconds(2), [this] { return measureDone_; })) {
        measureAsked_ = false;
        if (error) *error = "no frame came";
        return false;
    }
    if (measured_[0] <= 0) {
        if (error) *error = "too dark or clipped: fill the box with something white or grey, lit";
        return false;
    }
    for (int i = 0; i < 3; ++i) out[i] = float(measured_[i]);
    return true;
}

void Camera::setScopes(int what, int axis, bool reversed, float grey) {
    scopeGrey_ = grey;
    scopeWhat_ = what;
    scopeAxis_ = axis;
    scopeReversed_ = reversed;
}

int Camera::takeScopes(int seen, const std::function<void(const scope::Result&)>& copy) {
    std::lock_guard<std::mutex> lk(scopeMutex_);
    if (scopeSeq_ == 0 || scopeSeq_ == seen) return 0;
    copy(scopeReady_);
    return scopeSeq_;
}

// The white balance's gains and its temperature's matrix (white-balanced camera RGB to linear
// sRGB), from the latest result's neutral, when it's a new one (mutex_ held)
void Camera::UpdateColour() {
    if (results_.empty()) return;
    const PhoneFrame& r = results_.back();
    double n[3];
    for (int i = 0; i < 3; ++i) n[i] = r.asShotNeutral[i].den ? double(r.asShotNeutral[i].num) / r.asShotNeutral[i].den : 0;
    if (!(n[0] > 0 && n[1] > 0 && n[2] > 0) ||
        (std::fabs(n[0] - scopeNeutral_[0]) <= 1e-3 && std::fabs(n[2] - scopeNeutral_[2]) <= 1e-3))
        return;
    std::copy_n(n, 3, scopeNeutral_);
    for (int i = 0; i < 3; ++i) scopeGain_[i] = float(n[1] / n[i]);
    const float nf[3] = {float(n[0]), float(n[1]), float(n[2])};
    double m[9];
    const double k = kelvinOf(nf);
    if (k > 0 && color::cameraToSrgb(camera_, k, m)) std::transform(m, m + 9, scopeMatrix_, [](double v) { return float(v); });
    else std::fill_n(scopeMatrix_, 9, 0.0f);
}

// The magnifier's window of this frame: the part shown (the raw frame over the factor, about the
// point) and a margin for the demosaic, R at its corner; each value through its CFA position's
// table (black off, at most the clip, the white balance's gain, of the range / 4)
void Camera::Window(const uint16_t* px, size_t stride) {
    const float f = magnify_;
    if (f <= 1 || rawW_ < 16 || rawH_ < 16) return;
    RawWindow& wd = windowWork_;
    wd.frameW = rawW_;
    wd.frameH = rawH_;
    wd.w = std::min(rawW_ - 2 * offX_, (int(rawW_ / f) + 16) / 2 * 2);
    wd.h = std::min(rawH_ - 2 * offY_, (int(rawH_ / f) + 16) / 2 * 2);
    wd.x = offX_ + std::clamp((int(magnifyX_ * rawW_) - wd.w / 2 - offX_) / 2 * 2, 0, (rawW_ - offX_ - wd.w) / 2 * 2);
    wd.y = offY_ + std::clamp((int(magnifyY_ * rawH_) - wd.h / 2 - offY_) / 2 * 2, 0, (rawH_ - offY_ - wd.h) / 2 * 2);
    float gain[3], white = float(camera_.whiteLevel);
    {
        std::lock_guard<std::mutex> lk(mutex_);
        UpdateColour();
        std::copy_n(scopeGain_, 3, gain);
        std::copy_n(scopeMatrix_, 9, wd.matrix);
        if (!results_.empty() && results_.back().white > 0) white = results_.back().white;
    }
    // (the tables again when the gains or the white change)
    const int top = std::max(1, int(white));
    const float key[9] = {gain[0], gain[1], gain[2], white, blackPattern_[0], blackPattern_[1], blackPattern_[2], blackPattern_[3],
                          float(offY_ * 2 + offX_)};
    if (windowLut_.size() != size_t(4) * (top + 1) || !std::equal(key, key + 9, windowLutKey_)) {
        std::copy_n(key, 9, windowLutKey_);
        windowLut_.assign(size_t(4) * (top + 1), 0);
        for (int p = 0; p < 4; ++p) {
            const float black = blackPattern_[(((p >> 1) + offY_) & 1) * 2 + (((p & 1) + offX_) & 1)];
            const float range = std::max(1.0f, white - black);
            const float g = gain[p == 0 ? 0 : p == 3 ? 2 : 1] * 65535.0f / 4 / range;
            for (int v = 0; v <= top; ++v) {
                // (the clipped at the clip itself: a jump past it rang round each clipped patch, the
                // demosaic's 5x5 having negative weights)
                const float d = std::clamp(float(v) - black, 0.0f, range);
                windowLut_[size_t(p) * (top + 1) + v] = uint16_t(std::clamp(d * g + 0.5f, 0.0f, 65535.0f));
            }
        }
    }
    wd.px.resize(size_t(wd.w) * wd.h);
    for (int y = 0; y < wd.h; ++y) {
        const uint16_t* row = px + size_t(wd.y + y) * stride + wd.x;
        const uint16_t* even = &windowLut_[size_t((y & 1) * 2) * (top + 1)];
        const uint16_t* odd = even + (top + 1);
        uint16_t* out = &wd.px[size_t(y) * wd.w];
        for (int x = 0; x < wd.w; x += 2) {
            out[x] = even[std::min<int>(row[x], top)];
            out[x + 1] = odd[std::min<int>(row[x + 1], top)];
        }
    }
    std::lock_guard<std::mutex> lk(windowMutex_);
    const int seq = window_.seq + 1;
    std::swap(window_, windowWork_);
    window_.seq = seq;
}

int Camera::takeRawWindow(int seen, const std::function<void(const RawWindow&)>& copy) {
    std::lock_guard<std::mutex> lk(windowMutex_);
    if (window_.seq == 0 || window_.seq == seen || magnify_ <= 1 || !magnifyRaw_) return 0;
    copy(window_);
    return window_.seq;
}

// One frame's overlay, and its scopes when `all` (OnImage's: the overlay each frame, the scopes
// about 25 a second, 10 while recording): its cells gathered (a 2x2 cell every 4 pixels, from the
// first red; the scopes alone, every 6: as many as fill them), each CFA position's black, the white
// balance and the colour matrix as the latest result has them; the rest on the scopes' thread, in
// four bands (two while recording: the recorder's cores mostly its own). Busy: nothing (false)
bool Camera::Scopes(const uint16_t* px, size_t stride, bool all) {
    {
        std::lock_guard<std::mutex> lk(scopeMutex_);
        if (scopeBusy_) return false;
    }
    const int every = (scopeWhat_ & scope::kOverlay) ? 4 : 6;
    const int cw = rawW_ / every, ch = rawH_ / every;
    if (cw <= 0 || ch <= 0) return false;
    scopeCells_.resize(size_t(cw) * ch * 4);
    const uint16_t* base = px + size_t(offY_) * stride + offX_;
    for (int cy = 0; cy < ch; ++cy) {
        const uint16_t* r0 = base + size_t(cy) * every * stride;
        const uint16_t* r1 = r0 + stride;
        uint16_t* d0 = &scopeCells_[size_t(2 * cy) * 2 * cw];
        uint16_t* d1 = d0 + 2 * cw;
        for (int cx = 0; cx < cw; ++cx) {
            const int x = cx * every;
            d0[2 * cx] = r0[x], d0[2 * cx + 1] = r0[x + 1];
            d1[2 * cx] = r1[x], d1[2 * cx + 1] = r1[x + 1];
        }
    }
    scope::Frame& f = scopeFrame_;
    f.pixels = scopeCells_.data();
    f.stride = size_t(2 * cw);
    f.width = 2 * cw;
    f.height = 2 * ch;
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) f.black[y * 2 + x] = blackPattern_[((y + offY_) & 1) * 2 + ((x + offX_) & 1)];
    f.white = float(camera_.whiteLevel);
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!results_.empty()) {
            const PhoneFrame& r = results_.back();
            if (r.white > 0) f.white = r.white;
        }
        UpdateColour();
        std::copy_n(scopeGain_, 3, f.gain);
        std::copy_n(scopeMatrix_, 9, f.toSrgb);
        // the read noise: the noise profile's at black (each CFA position's offset, its root; their
        // mean), of the range
        f.noise = 0;
        if (!results_.empty() && (results_.back().flags & PhoneFrame::kNoise)) {
            double sum = 0;
            for (int i = 0; i < 4; ++i) sum += std::sqrt(std::max(0.0, results_.back().noise[i * 2 + 1]));
            f.noise = float(sum / 4);
        }
        // the lens's shading map (Android's planes R, the even rows' G, the odd rows' G, B; the
        // cells' first G on the first red's row: the odd rows' when the frame starts a row in)
        f.shading = nullptr;
        f.mapW = f.mapH = 0;
        if (!results_.empty() && (results_.back().flags & PhoneFrame::kShading)) {
            const PhoneFrame& r = results_.back();
            scopeShading_ = r.shading;
            const size_t n = size_t(r.mapWidth) * r.mapHeight;
            if (offY_ && scopeShading_.size() >= 4 * n)
                std::swap_ranges(scopeShading_.begin() + n, scopeShading_.begin() + 2 * n, scopeShading_.begin() + 2 * n);
            if (scopeShading_.size() >= 4 * n && n > 0) {
                f.shading = scopeShading_.data();
                f.mapW = r.mapWidth;
                f.mapH = r.mapHeight;
            }
        }
    }
    scopeSettings_.what = all ? int(scopeWhat_) : (scopeWhat_ & scope::kOverlay);
    scopeSettings_.axis = scopeAxis_;
    scopeSettings_.reversed = scopeReversed_;
    scopeSettings_.grey = scopeGrey_;
    scopeSettings_.step = 2;   // (the cells side by side)
    scopeSettings_.threads = recording_ ? 2 : 4;
    {
        std::lock_guard<std::mutex> lk(scopeMutex_);
        scopeBusy_ = true;
    }
    scopeCv_.notify_all();
    return true;
}

void Camera::ScopeLoop() {
    // (below the recorder's threads: the overlay each frame never takes their time)
    setpriority(PRIO_PROCESS, 0, 10);
    std::unique_lock<std::mutex> lk(scopeMutex_);
    for (;;) {
        scopeCv_.wait(lk, [this] { return scopeQuit_ || scopeBusy_; });
        if (scopeQuit_) return;
        lk.unlock();
        const auto t0 = std::chrono::steady_clock::now();
        scope::Sample(scopeFrame_, scopeSettings_, scopeWork_);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        lk.lock();
        // (the overlay alone: the last scopes' kept with it, for the scope's reader)
        constexpr int kScopes = scope::kHistogram | scope::kWaveform | scope::kParade | scope::kVector;
        if (!(scopeWork_.what & kScopes) && (scopeReady_.what & kScopes)) {
            std::swap(scopeWork_.histogram, scopeReady_.histogram);
            std::swap(scopeWork_.waveform, scopeReady_.waveform);
            std::swap(scopeWork_.vector, scopeReady_.vector);
            std::copy_n(scopeReady_.clipped, 3, scopeWork_.clipped);
            scopeWork_.what |= scopeReady_.what & kScopes;
        }
        std::swap(scopeWork_, scopeReady_);
        scopeBusy_ = false;
        scopeMs_ = scopeSeq_ == 0 ? ms : scopeMs_ * 0.9 + ms * 0.1;
        if (++scopeSeq_ % 100 == 1) LOGI("scopes: %dx%d cells, %.1f ms (what %d)", scopeReady_.width, scopeReady_.height, scopeMs_, scopeSettings_.what);
    }
}

// (the frame's callback, under mutex_) The frame's mean over black, of white over black: every
// 16th pixel of every 16th row (an even step: all four colours, as they come)
void Camera::Level(const uint16_t* px, size_t stride) {
    double black = 0;
    for (float b : blackPattern_) black += b;
    black /= 4;
    const double range = double(camera_.whiteLevel) - black;
    if (range <= 0 || rawW_ < 32 || rawH_ < 32) return;
    double sum = 0;
    long n = 0;
    for (int y = offY_; y < offY_ + rawH_; y += 16) {
        const uint16_t* row = px + size_t(y) * stride;
        for (int x = offX_ + (y / 16 & 1); x < offX_ + rawW_; x += 16) sum += row[x], ++n;
    }
    if (n) level_ = std::clamp((sum / n - black) / range, 0.0, 1.0);
}

// (the frame's callback, under mutex_) The box's 2x2 cells from an R on: their R, G, B means over
// black; a cell with a value near white left out
void Camera::Measure(const uint16_t* px, size_t stride) {
    measureAsked_ = false;
    measureDone_ = true;
    measured_[0] = measured_[1] = measured_[2] = 0;
    const int side = std::min(std::max(8, int(rawH_ * measureSize_)), std::min(rawW_, rawH_) - 2) / 2 * 2;
    const int x0 = offX_ + std::clamp(int(measureX_ * rawW_) - side / 2, 0, rawW_ - side - 2) / 2 * 2;
    const int y0 = offY_ + std::clamp(int(measureY_ * rawH_) - side / 2, 0, rawH_ - side - 2) / 2 * 2;
    const float clip = float(camera_.whiteLevel) * 0.95f;
    double sum[4] = {0, 0, 0, 0};
    long cells = 0, all = 0;
    for (int y = y0; y + 1 < std::min(rawH_, y0 + side); y += 2)
        for (int x = x0; x + 1 < std::min(rawW_, x0 + side); x += 2) {
            const uint16_t v[4] = {px[size_t(y) * stride + x], px[size_t(y) * stride + x + 1], px[size_t(y + 1) * stride + x],
                                   px[size_t(y + 1) * stride + x + 1]};
            ++all;
            if (std::max({v[0], v[1], v[2], v[3]}) >= clip) continue;
            for (int k = 0; k < 4; ++k) {
                const int bx = (x + (k & 1)) & 1, by = (y + (k >> 1)) & 1;
                sum[k] += std::max(0.0f, float(v[k]) - blackPattern_[by * 2 + bx]);
            }
            ++cells;
        }
    // (R, G, G, B; at least half the box unclipped and some light in it)
    if (cells < all / 2 || cells == 0) return;
    // the lens's colour shading at the box's centre undone (its map's four gains there, bilinear)
    if (!results_.empty() && (results_.back().flags & PhoneFrame::kShading)) {
        const PhoneFrame& f = results_.back();
        const int mw = f.mapWidth, mh = f.mapHeight;
        const float fx = std::clamp((x0 + side / 2.0f) / rawW_, 0.0f, 1.0f) * float(mw - 1);
        const float fy = std::clamp((y0 + side / 2.0f) / rawH_, 0.0f, 1.0f) * float(mh - 1);
        const int ix = std::min(int(fx), mw - 2), iy = std::min(int(fy), mh - 2);
        const float ax = fx - float(ix), ay = fy - float(iy);
        const size_t n = size_t(mw) * mh;
        for (int k = 0; k < 4; ++k) {
            // (Android's planes R, the even rows' G, the odd rows' G, B; the cells' first G on the
            // first red's row: the odd rows' when the frame starts a row in)
            const int plane = offY_ && (k == 1 || k == 2) ? 3 - k : k;
            const float* p = f.shading.data() + size_t(plane) * n;
            auto at = [&](int x, int y) { return p[size_t(y) * mw + x]; };
            const float g = (1 - ay) * ((1 - ax) * at(ix, iy) + ax * at(ix + 1, iy)) + ay * ((1 - ax) * at(ix, iy + 1) + ax * at(ix + 1, iy + 1));
            if (g > 0) sum[k] *= g;
        }
    }
    const double r = sum[0] / cells, g = (sum[1] + sum[2]) / (2.0 * cells), b = sum[3] / cells;
    if (g < float(camera_.whiteLevel) * 0.02f || r <= 0 || b <= 0) return;
    measured_[0] = r / g;
    measured_[1] = 1;
    measured_[2] = b / g;
}

// The camera's colour transform while its white balance is its own (a temperature's then takes it on)
void Camera::KeepTransform(const ACameraMetadata* r) {
    ACameraMetadata_const_entry e;
    if (!Entry(r, ACAMERA_COLOR_CORRECTION_TRANSFORM, &e) || e.count < 9) return;
    std::lock_guard<std::mutex> lk(wbMutex_);
    if (wbKelvinNow_ > 0) return;
    std::copy_n(e.data.r, 9, wbTransform_);
    wbTransformKnown_ = true;
}

bool Camera::setStabilization(bool on, std::string* error) {
    ois_ = on;
    if (!session_ || !request_) return true;   // (applied as the session starts)
    const uint8_t ois = on ? ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_ON : ACAMERA_LENS_OPTICAL_STABILIZATION_MODE_OFF;
    ACaptureRequest_setEntry_u8(request_, ACAMERA_LENS_OPTICAL_STABILIZATION_MODE, 1, &ois);
    oisLogged_ = false;
    oisResults_ = 0;
    return Repeat(error);
}

bool Camera::setExposure(const Exposure& e, std::string* error) {
    exposure_ = e;
    return !session_ || ApplyExposure(error);
}

bool Camera::ApplyExposure(std::string* error) {
    const Exposure& e = exposure_;
    const uint8_t aeOn = ACAMERA_CONTROL_AE_MODE_ON, aeOff = ACAMERA_CONTROL_AE_MODE_OFF;
    // (magnified: AE and AWB would measure the part shown alone, so they hold)
    const bool hold = e.mode == Exposure::kLocked || (magnify_ > 1 && !magnifyRaw_);
    const uint8_t lock = hold ? ACAMERA_CONTROL_AE_LOCK_ON : ACAMERA_CONTROL_AE_LOCK_OFF;
    // White balance: the camera's (auto held with AE, or magnified), or a temperature: AWB off, the
    // calibration's gains at it, the camera's colour transform lately (the preview's colours alone:
    // the raw frames carry the neutral)
    if (wb_.kelvin > 0 || (wb_.neutralR > 0 && wb_.neutralB > 0)) {
        const auto n = wb_.kelvin > 0 ? color::neutralAt(camera_, wb_.kelvin, wb_.tint)
                                      : std::array<double, 3>{wb_.neutralR, 1.0, wb_.neutralB};
        const float gains[4] = {float(1 / n[0]), 1, 1, float(1 / n[2])};
        // (the preview's colours: the lens's forward matrices at the temperature, else the camera's lately)
        ACameraMetadata_rational t[9];
        double m[9];
        const double k = wb_.kelvin > 0 ? wb_.kelvin : color::kelvinOf(camera_, n.data());
        const bool own = color::cameraToSrgb(camera_, k > 0 ? k : 5000, m);
        {
            std::lock_guard<std::mutex> lk(wbMutex_);
            wbKelvinNow_ = std::max(1, wb_.kelvin);   // (1: a neutral measured)
            std::copy_n(n.data(), 3, wbNeutral_);
            for (int i = 0; i < 9; ++i)
                t[i] = own ? ACameraMetadata_rational{int32_t(std::lround(m[i] * 10000)), 10000}
                     : wbTransformKnown_ ? wbTransform_[i] : ACameraMetadata_rational{i % 4 == 0 ? 1 : 0, 1};
        }
        const uint8_t off = ACAMERA_CONTROL_AWB_MODE_OFF, manual = ACAMERA_COLOR_CORRECTION_MODE_TRANSFORM_MATRIX;
        ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AWB_MODE, 1, &off);
        ACaptureRequest_setEntry_u8(request_, ACAMERA_COLOR_CORRECTION_MODE, 1, &manual);
        ACaptureRequest_setEntry_float(request_, ACAMERA_COLOR_CORRECTION_GAINS, 4, gains);
        ACaptureRequest_setEntry_rational(request_, ACAMERA_COLOR_CORRECTION_TRANSFORM, 9, t);
    } else {
        {
            std::lock_guard<std::mutex> lk(wbMutex_);
            wbKelvinNow_ = 0;
        }
        const uint8_t mode = uint8_t(std::clamp(wb_.awbMode, 1, 8)), fast = ACAMERA_COLOR_CORRECTION_MODE_FAST;
        const uint8_t awbLock = hold ? ACAMERA_CONTROL_AWB_LOCK_ON : ACAMERA_CONTROL_AWB_LOCK_OFF;
        ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AWB_MODE, 1, &mode);
        ACaptureRequest_setEntry_u8(request_, ACAMERA_COLOR_CORRECTION_MODE, 1, &fast);
        ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AWB_LOCK, 1, &awbLock);
    }
    if (e.mode == Exposure::kManual) {
        const int64_t frame = int64_t(1e9 / wantFps_ + 0.5);
        const int64_t exposure = std::min(e.exposureNs > 0 ? e.exposureNs : frame / 2, frame);
        const int32_t iso = e.iso;
        ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AE_MODE, 1, &aeOff);
        ACaptureRequest_setEntry_i32(request_, ACAMERA_SENSOR_SENSITIVITY, 1, &iso);
        ACaptureRequest_setEntry_i64(request_, ACAMERA_SENSOR_EXPOSURE_TIME, 1, &exposure);
        ACaptureRequest_setEntry_i64(request_, ACAMERA_SENSOR_FRAME_DURATION, 1, &frame);
        // An AE range holding the rate, the lowest top, the widest: the HAL picks its sensor mode
        // by it even with AE off (the Pixel: none given, 30 fps at most), and a fixed one it would
        // hold the rate to (the Pixel: 25 fps came at 24 in 24-24). None such: none given.
        int32_t range[2] = {0, 0};
        for (const auto& r : fpsRanges_)
            if (r.first <= wantFps_ && wantFps_ <= r.second &&
                (!range[1] || r.second < range[1] || (r.second == range[1] && r.first < range[0])))
                range[0] = r.first, range[1] = r.second;
        ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, range[1] ? 2 : 0, range[1] ? range : nullptr);
    } else {
        ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AE_MODE, 1, &aeOn);
        ACaptureRequest_setEntry_u8(request_, ACAMERA_CONTROL_AE_LOCK, 1, &lock);
        ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, fpsRange_);
    }
    if (!Repeat(error)) return false;
    LOGI("exposure: %s, ISO %d, %lld ns, %d fps", e.mode == Exposure::kManual ? "manual" : e.mode == Exposure::kLocked ? "locked" : "auto",
         e.iso, (long long)e.exposureNs, frameRate());
    return true;
}

// RAW and the preview ended, the device kept open with a stream of small frames at its lowest
// rate, dropped as they come, and the microphone kept on: Android counts a camera in use only
// while it streams, and as a camera or microphone starts being used again (after 3 s) SystemUI
// shows its privacy chip and forces the status bar over the app with it. An open() of the same
// camera takes it up again. (Recording: nothing.)
void Camera::standby() {
    if (recording_) return;
    CloseSession();
    if (!device_) return;
    if (AImageReader_new(320, 240, AIMAGE_FORMAT_YUV_420_888, 3, &idleReader_) != AMEDIA_OK) {
        idleReader_ = nullptr;
        LOGE("standby: no reader");
        return;
    }
    idleListener_.context = this;
    idleListener_.onImageAvailable = OnIdleImage;
    idleOpen_ = true;
    AImageReader_setImageListener(idleReader_, &idleListener_);
    AImageReader_getWindow(idleReader_, &idleWindow_);
    ANativeWindow_acquire(idleWindow_);
    ACaptureSessionOutputContainer_create(&idleOutputs_);
    ACaptureSessionOutput_create(idleWindow_, &idleOutput_);
    ACaptureSessionOutputContainer_add(idleOutputs_, idleOutput_);
    camera_status_t st = ACameraDevice_createCaptureRequest(device_, TEMPLATE_PREVIEW, &idleRequest_);
    if (st == ACAMERA_OK) {
        ACameraOutputTarget_create(idleWindow_, &idleTarget_);
        ACaptureRequest_addTarget(idleRequest_, idleTarget_);
        // (the lowest rate it has: the lowest top, then the lowest bottom)
        int range[2] = {0, 0};
        for (const auto& [lo, hi] : fpsRanges_)
            if (!range[1] || hi < range[1] || (hi == range[1] && lo < range[0])) range[0] = lo, range[1] = hi;
        if (range[1]) ACaptureRequest_setEntry_i32(idleRequest_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, range);
        idleCallbacks_ = {this, OnSessionClosed, OnSessionReady, OnSessionActive};
        st = ACameraDevice_createCaptureSession(device_, idleOutputs_, &idleCallbacks_, &idleSession_);
        if (st != ACAMERA_OK) idleSession_ = nullptr;
        else st = ACameraCaptureSession_setRepeatingRequest(idleSession_, nullptr, 1, &idleRequest_, nullptr);
        LOGI("standby: %dx%d at %d-%d fps (%d)", 320, 240, range[0], range[1], int(st));
    }
    if (st != ACAMERA_OK) LOGE("standby: no stream (%d)", int(st));
}

void Camera::OnIdleImage(void* self, AImageReader* reader) {
    auto* c = static_cast<Camera*>(self);
    std::lock_guard<std::mutex> busy(c->idleMutex_);
    if (!c->idleOpen_) return;   // (closing: see CloseSession's reader)
    AImage* image = nullptr;
    while (AImageReader_acquireNextImage(reader, &image) == AMEDIA_OK && image) AImage_delete(image), image = nullptr;
}

void Camera::OnSessionActive(void* self, ACameraCaptureSession* s) {
    auto* c = static_cast<Camera*>(self);
    std::lock_guard<std::mutex> lk(c->busyMutex_);
    c->busySessions_.insert(s);
}

void Camera::OnSessionReady(void* self, ACameraCaptureSession* s) {
    auto* c = static_cast<Camera*>(self);
    {
        std::lock_guard<std::mutex> lk(c->busyMutex_);
        c->busySessions_.erase(s);
    }
    c->busyCv_.notify_all();
}

void Camera::OnSessionClosed(void* self, ACameraCaptureSession* s) { OnSessionReady(self, s); }

// A session's repeating request stopped, its requests in flight let finish (at most a second),
// then the session closed. (Closed at once and its reader deleted, those requests' buffers fail;
// their errors come after the next session is made without that stream, and the NDK, not knowing
// the stream, puts the whole device in error: the next open then fails, its device opened again.)
void Camera::StopAndDrain(ACameraCaptureSession* s) {
    ACameraCaptureSession_stopRepeating(s);
    {
        std::unique_lock<std::mutex> lk(busyMutex_);
        if (!busyCv_.wait_for(lk, std::chrono::seconds(1), [&] { return !busySessions_.count(s); }))
            LOGI("a session's requests not finished in 1 s: closed anyway");
    }
    ACameraCaptureSession_close(s);
    std::lock_guard<std::mutex> lk(busyMutex_);
    busySessions_.erase(s);   // (its pointer may come again: a new session's)
}

void Camera::CloseIdle() {
    if (idleSession_) {
        StopAndDrain(idleSession_);
        idleSession_ = nullptr;
    }
    if (idleRequest_) {
        if (idleTarget_) ACaptureRequest_removeTarget(idleRequest_, idleTarget_);
        ACaptureRequest_free(idleRequest_);
        idleRequest_ = nullptr;
    }
    if (idleTarget_) ACameraOutputTarget_free(idleTarget_), idleTarget_ = nullptr;
    if (idleOutputs_) {
        if (idleOutput_) ACaptureSessionOutputContainer_remove(idleOutputs_, idleOutput_);
        ACaptureSessionOutputContainer_free(idleOutputs_);
        idleOutputs_ = nullptr;
    }
    if (idleOutput_) ACaptureSessionOutput_free(idleOutput_), idleOutput_ = nullptr;
    if (idleWindow_) ANativeWindow_release(idleWindow_), idleWindow_ = nullptr;
    if (idleReader_) {
        idleOpen_ = false;
        { std::lock_guard<std::mutex> lk(idleMutex_); }
        AImageReader_delete(idleReader_);
        idleReader_ = nullptr;
    }
}

void Camera::close() {
    if (recording_) stopRecording(nullptr);
    sound_.stop();
    CloseSession();
    if (device_) ACameraDevice_close(device_), device_ = nullptr;
}

// the session, its request, outputs and RAW reader; the device and the microphone kept
void Camera::CloseSession() {
    CloseIdle();
    if (session_) {
        StopAndDrain(session_);
        session_ = nullptr;
    }
    if (request_) {
        if (rawTarget_) ACaptureRequest_removeTarget(request_, rawTarget_);
        if (previewTarget_) ACaptureRequest_removeTarget(request_, previewTarget_);
        ACaptureRequest_free(request_);
        request_ = nullptr;
    }
    if (rawTarget_) ACameraOutputTarget_free(rawTarget_), rawTarget_ = nullptr;
    if (previewTarget_) ACameraOutputTarget_free(previewTarget_), previewTarget_ = nullptr;
    if (outputs_) {
        if (rawOutput_) ACaptureSessionOutputContainer_remove(outputs_, rawOutput_);
        if (previewOutput_) ACaptureSessionOutputContainer_remove(outputs_, previewOutput_);
        ACaptureSessionOutputContainer_free(outputs_);
        outputs_ = nullptr;
    }
    if (rawOutput_) ACaptureSessionOutput_free(rawOutput_), rawOutput_ = nullptr;
    if (previewOutput_) ACaptureSessionOutput_free(previewOutput_), previewOutput_ = nullptr;
    if (rawWindow_) ANativeWindow_release(rawWindow_), rawWindow_ = nullptr;
    // The reader: its frames let go of first. (AImageReader_delete holds the reader's lock while
    // it waits for its listener's thread to end; a frame's callback asking it for the frame then
    // waits for that lock: both for ever. So none asks once it's closing, and none is asking now.)
    if (reader_) {
        readerOpen_ = false;
        { std::lock_guard<std::mutex> lk(imageMutex_); }
        AImageReader_delete(reader_);
        reader_ = nullptr;
    }
    if (preview_) ANativeWindow_release(preview_), preview_ = nullptr;
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& s : stills_)
        if (s.timestamp < 0) s.timestamp = -2;   // no frame will come: dropped by the still thread
    stillCv_.notify_all();
}

// --- frames and results ---

void Camera::OnImage(void* self, AImageReader* reader) {
    auto* c = static_cast<Camera*>(self);
    std::lock_guard<std::mutex> busy(c->imageMutex_);
    if (!c->readerOpen_) return;   // (closing: see CloseSession)
    AImage* image = nullptr;
    // every frame (a recording takes each one; the reader has few buffers)
    while (c->readerOpen_ && AImageReader_acquireNextImage(reader, &image) == AMEDIA_OK && image) {
        int64_t ts = 0;
        uint8_t* data = nullptr;
        int len = 0, rowStride = 0;
        AImage_getTimestamp(image, &ts);
        AImage_getPlaneData(image, 0, &data, &len);
        AImage_getPlaneRowStride(image, 0, &rowStride);
        const auto* px = reinterpret_cast<const uint16_t*>(data);
        const size_t stride = size_t(rowStride) / 2;
        if (data && len >= rowStride * (c->rawH_ - 1) + c->rawW_ * 2) {
            if (c->recording_) {
                std::lock_guard<std::mutex> lk(c->recMutex_);
                if (c->recorder_) c->recorder_->pushFrame(px + size_t(c->area_.y) * stride + c->area_.x, stride, ts);
            }
            // (the magnifier's window: each frame while magnified)
            if (c->magnify_ > 1 && c->magnifyRaw_) c->Window(px, stride);
            // (zebras' and false colour's overlay each frame, when asked and the last one's done;
            // the scopes about 25 a second, while recording about ten)
            const int what = c->scopeWhat_;
            const bool due = ts - c->scopeLastTs_ >= (c->recording_ ? 90'000'000 : 36'000'000);
            if (what != 0 && (due || (what & scope::kOverlay))) {
                if (c->Scopes(px, stride, due) && due) c->scopeLastTs_ = ts;
            }
            {
                std::lock_guard<std::mutex> lk(c->mutex_);
                if (c->measureAsked_) {
                    c->Measure(px, stride);
                    c->stillCv_.notify_all();
                }
                if (c->levelCount_++ % 4 == 0) c->Level(px, stride);
                c->frameTimes_.push_back(ts);
                while (c->frameTimes_.size() > 31) c->frameTimes_.pop_front();
                for (auto& s : c->stills_) {
                    if (s.timestamp != -1) continue;
                    if (s.width != c->rawW_ || s.height != c->rawH_) continue;   // (asked of another session's)
                    s.pixels.resize(size_t(s.width) * s.height);
                    for (int y = 0; y < s.height; ++y) std::memcpy(&s.pixels[size_t(y) * s.width], px + size_t(y) * stride, size_t(s.width) * 2);
                    s.timestamp = ts;
                    c->stillCv_.notify_all();
                    break;   // (one still a frame)
                }
            }
        }
        AImage_delete(image);
    }
}

PhoneFrame Camera::FrameOf(const ACameraMetadata* r, const ACameraMetadata* fallback) const {
    PhoneFrame f;
    ACameraMetadata_const_entry e;
    auto Entry = [&](const ACameraMetadata* m, uint32_t tag, ACameraMetadata_const_entry* out) {
        return ::mlvcam::app::Entry(m, tag, out) || ::mlvcam::app::Entry(fallback, tag, out);
    };
    if (Entry(r, ACAMERA_SENSOR_TIMESTAMP, &e)) f.sensorTimestamp = e.data.i64[0];
    if (Entry(r, ACAMERA_SENSOR_EXPOSURE_TIME, &e)) f.exposureTime = e.data.i64[0];
    if (Entry(r, ACAMERA_SENSOR_FRAME_DURATION, &e)) f.frameDuration = e.data.i64[0];
    if (Entry(r, ACAMERA_SENSOR_SENSITIVITY, &e)) f.iso = e.data.i32[0];
    if (Entry(r, ACAMERA_LENS_FOCUS_DISTANCE, &e)) f.focusDistance = e.data.f[0];
    if (Entry(r, ACAMERA_LENS_STATE, &e) && e.data.u8[0] == ACAMERA_LENS_STATE_MOVING) f.flags |= PhoneFrame::kLensMoving;
    f.focalLength = camera_.focalLength;
    if (Entry(r, ACAMERA_LENS_FOCAL_LENGTH, &e)) f.focalLength = e.data.f[0];
    f.aperture = camera_.aperture;
    if (Entry(r, ACAMERA_LENS_APERTURE, &e)) f.aperture = e.data.f[0];
    if (Entry(r, ACAMERA_SENSOR_NEUTRAL_COLOR_POINT, &e) && e.count >= 3)
        for (int i = 0; i < 3; ++i) f.asShotNeutral[i] = {e.data.r[i].numerator, e.data.r[i].denominator};
    {
        // (a temperature set: its neutral, not what the camera says)
        std::lock_guard<std::mutex> lk(wbMutex_);
        if (wbKelvinNow_ > 0)
            for (int i = 0; i < 3; ++i) f.asShotNeutral[i] = {int32_t(std::lround(wbNeutral_[i] * 1e6)), 1000000};
    }
    std::copy_n(blackPattern_, 4, f.black);
    if (Entry(r, ACAMERA_SENSOR_DYNAMIC_BLACK_LEVEL, &e) && e.count >= 4) std::copy_n(e.data.f, 4, f.black);
    f.white = camera_.whiteLevel;
    if (Entry(r, ACAMERA_SENSOR_DYNAMIC_WHITE_LEVEL, &e) && e.data.i32[0] > 0) f.white = float(e.data.i32[0]);
    f.orientation = uint16_t(deviceRotation_.load());
    // the noise profile per CFA position (as DngCreator reads it)
    if (Entry(r, ACAMERA_SENSOR_NOISE_PROFILE, &e) && e.count >= 8) {
        std::copy_n(e.data.d, 8, f.noise);
        f.flags |= PhoneFrame::kNoise;
    }
    if (mapW_ >= 2 && mapH_ >= 2 && Entry(r, ACAMERA_STATISTICS_LENS_SHADING_MAP, &e) && e.count == uint32_t(mapW_ * mapH_ * 4)) {
        // Android's: four gains a point (R, Geven, Godd, B); ours: four planes
        f.mapWidth = uint16_t(mapW_);
        f.mapHeight = uint16_t(mapH_);
        const size_t n = size_t(mapW_) * mapH_;
        f.shading.resize(n * 4);
        for (size_t i = 0; i < n; ++i)
            for (int p = 0; p < 4; ++p) f.shading[size_t(p) * n + i] = e.data.f[i * 4 + p];
        f.flags |= PhoneFrame::kShading;
    }
    return f;
}

PhoneFrame Camera::Stored(const PhoneFrame& in, const Area& area) const {
    PhoneFrame f = in;
    // stored position (x, y) is the raw frame's (x + offX, y + offY)
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
            const int from = ((y + offY_) & 1) * 2 + ((x + offX_) & 1);
            f.black[y * 2 + x] = in.black[from];
            f.noise[(y * 2 + x) * 2] = in.noise[from * 2];
            f.noise[(y * 2 + x) * 2 + 1] = in.noise[from * 2 + 1];
        }
    // a row in: the stored frame's even rows are the raw frame's odd ones
    if (offY_ && !f.shading.empty()) {
        const size_t n = size_t(f.mapWidth) * f.mapHeight;
        std::swap_ranges(f.shading.begin() + n, f.shading.begin() + 2 * n, f.shading.begin() + 2 * n);
    }
    // binned: a value the sum of four (the levels four times; the noise, of the four's mean, a
    // quarter: var (x1 + .. + x4) / 4 / 4 of the normalized signal)
    if (area.bin == 2) {
        for (float& b : f.black) b *= 4;
        f.white *= 4;
        for (double& n : f.noise) n /= 4;
    }
    return f;
}

// (once a session or a change, its 30th result on: the frames asked before it past; the lens's
// stabilization as the camera says it did it)
void Camera::LogOis(const ACameraMetadata* r) {
    if (oisLogged_ || ++oisResults_ < 30) return;
    oisLogged_ = true;
    ACameraMetadata_const_entry e;
    LOGI("OIS: asked %s, the result says %s", ois_ ? "on" : "off",
         Entry(r, ACAMERA_LENS_OPTICAL_STABILIZATION_MODE, &e) ? (e.data.u8[0] ? "on" : "off") : "nothing");
}

void Camera::OnResult(void* self, ACameraCaptureSession*, ACaptureRequest*, const ACameraMetadata* result) {
    auto* c = static_cast<Camera*>(self);
    std::lock_guard<std::mutex> open(c->resultMutex_);
    if (!c->resultsOpen_) return;
    ACameraMetadata_const_entry e;
    if (Entry(result, ACAMERA_CONTROL_AF_STATE, &e)) c->afState_ = e.data.u8[0];
    if (Entry(result, ACAMERA_CONTROL_AE_STATE, &e)) c->aeState_ = e.data.u8[0];
    c->LogOis(result);
    c->KeepTransform(result);
    c->Result(c->FrameOf(result));
}

void Camera::OnLogicalResult(void* self, ACameraCaptureSession*, ACaptureRequest*, const ACameraMetadata* result, size_t count,
                             const char** physicalIds, const ACameraMetadata** physicalResults) {
    auto* c = static_cast<Camera*>(self);
    std::lock_guard<std::mutex> open(c->resultMutex_);
    if (!c->resultsOpen_) return;
    const ACameraMetadata* mine = nullptr;
    for (size_t i = 0; i < count; ++i)
        if (physicalIds[i] && c->physicalId_ == physicalIds[i]) mine = physicalResults[i];
    ACameraMetadata_const_entry e;
    if (Entry(mine, ACAMERA_CONTROL_AF_STATE, &e) || Entry(result, ACAMERA_CONTROL_AF_STATE, &e)) c->afState_ = e.data.u8[0];
    if (Entry(mine, ACAMERA_CONTROL_AE_STATE, &e) || Entry(result, ACAMERA_CONTROL_AE_STATE, &e)) c->aeState_ = e.data.u8[0];
    c->LogOis(mine ? mine : result);
    c->KeepTransform(mine ? mine : result);
    c->Result(mine ? c->FrameOf(mine, result) : c->FrameOf(result));
}

void Camera::OnLogicalFailed(void*, ACameraCaptureSession*, ACaptureRequest*, ALogicalCameraCaptureFailure* failure) {
    LOGE("capture failed: frame %lld, reason %d, camera %s", (long long)failure->captureFailure.frameNumber,
         failure->captureFailure.reason, failure->physicalCameraId ? failure->physicalCameraId : "-");
}

void Camera::Result(PhoneFrame f) {
    {
        // (the recording's, and the one stopping's: its last frames' results come after their pictures)
        std::lock_guard<std::mutex> lk(recMutex_);
        if (recorder_) recorder_->pushMetadata(Stored(f, area_));
        for (auto& [r, a] : closing_) r->pushMetadata(Stored(f, a));
    }
    {
        std::lock_guard<std::mutex> lk(mutex_);
        results_.push_back(std::move(f));
        while (results_.size() > kResultsKept) results_.pop_front();
    }
    stillCv_.notify_all();
}

void Camera::OnFailed(void* self, ACameraCaptureSession*, ACaptureRequest*, ACameraCaptureFailure* failure) {
    LOGE("capture failed: frame %lld, reason %d", (long long)failure->frameNumber, failure->reason);
}

void Camera::OnDisconnected(void* self, ACameraDevice*) { static_cast<Camera*>(self)->SetError("the camera was disconnected"); }

void Camera::OnError(void* self, ACameraDevice*, int error) {
    static_cast<Camera*>(self)->SetError("camera error " + std::to_string(error));
}

// --- recording ---

Camera::Area Camera::recordArea(int cropWidth, int cropHeight, int bin, int shiftX, int shiftY) const {
    Area a;
    a.bin = bin == 2 ? 2 : 1;
    // as large as it goes from the first R on, symmetric (a column or row in: as many fewer at the end)
    const int availW = rawW_ - 2 * offX_, availH = rawH_ - 2 * offY_;
    const int unit = 2 * a.bin;   // (binned: whole 4x4 blocks)
    int w = availW / unit * unit, h = availH / unit * unit;
    if (cropWidth > 0) w = std::min(w, cropWidth * a.bin / unit * unit);
    if (cropHeight > 0) h = std::min(h, cropHeight * a.bin / unit * unit);
    a.outWidth = w / a.bin;
    a.outHeight = h / a.bin;
    // centred, then moved as asked (inside the frame), on an R
    a.x = offX_ + std::clamp((availW - w) / 2 + shiftX, 0, availW - w) / 2 * 2;
    a.y = offY_ + std::clamp((availH - h) / 2 + shiftY, 0, availH - h) / 2 * 2;
    return a;
}

bool Camera::startRecording(const std::string& path, const RecordOptions& o, std::string* error) {
    if (!session_) {
        if (error) *error = "the camera isn't running";
        return false;
    }
    if (recording_) {
        if (error) *error = "already recording";
        return false;
    }
    PhoneFrame latest;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (!results_.empty()) latest = results_.back();
        else std::copy_n(blackPattern_, 4, latest.black);
    }
    const Area area = recordArea(o.cropWidth, o.cropHeight, o.bin, o.shiftX, o.shiftY);
    if (area.outWidth < 16 || area.outHeight < 16) {
        if (error) *error = "the crop is too small";
        return false;
    }
    const PhoneFrame stored = Stored(latest, area);
    RecorderConfig cfg;
    cfg.bin = area.bin;
    RecordingInfo& i = cfg.info;
    i.width = uint16_t(area.outWidth);
    i.height = uint16_t(area.outHeight);
    // the bits that hold the sensor's white level (this mode's, if the results say), two more binned
    const int white = std::max<int>(camera_.whiteLevel, int(latest.white));
    i.bitsPerPixel = std::min(16, BitsOf(white) + (area.bin == 2 ? 2 : 0));
    i.blackLevel = int(std::lround((stored.black[0] + stored.black[1] + stored.black[2] + stored.black[3]) / 4));
    i.whiteLevel = int(stored.white > 0 ? stored.white : white * area.bin * area.bin);
    i.cfa = MLV_CFA_RGGB;
    i.lj92 = o.codec >= 1 && o.codec <= 3;
    i.lj92Camera = true;
    if (o.codec == 2 || o.codec == 3) {
        // lossy: through a curve of steps of half the noise (fine) or the noise (small), the noise
        // the camera's profile now (this ISO's)
        if (!(stored.flags & PhoneFrame::kNoise)) {
            if (error) *error = "lossy LJ92 needs the camera's noise profile, and there is none yet";
            return false;
        }
        i.lj92Curve = lj92::noiseCurve(i.blackLevel, i.whiteLevel, i.bitsPerPixel, stored.noise, o.codec == 2 ? 0.5 : 1.0);
        LOGI("lossy LJ92 (%s): %zu codes in %d bits, noise S %.3g O %.3g", o.codec == 2 ? "fine" : "small",
             size_t(i.lj92Curve.encode.empty() ? 0 : i.lj92Curve.encode.back() + 1), i.lj92Curve.bits, stored.noise[2], stored.noise[3]);
    }
    // the rate asked for, unless the frames come at another (a HAL that keeps a frame duration of its own)
    i.fpsNum = uint32_t(frameRate()) * 1000;
    i.fpsDen = 1000;
    if (latest.frameDuration > 0) {
        const double actual = 1e9 / double(latest.frameDuration);
        if (std::fabs(actual - frameRate()) > 0.005 * frameRate()) {
            i.fpsNum = uint32_t(std::lround(actual * 1000));
            LOGI("frames come at %.3f fps, not %d", actual, frameRate());
        }
    }
    i.sensorWidth = uint16_t(camera_.activeArray[2] - camera_.activeArray[0]);
    i.sensorHeight = uint16_t(camera_.activeArray[3] - camera_.activeArray[1]);
    // on the active array: the raw frame's place and scale, then the crop and binning
    const int sx = areaX_ + area.x * scale_, sy = areaY_ + area.y * scale_;
    i.offsetX = int16_t(sx - camera_.activeArray[0]);
    i.offsetY = int16_t(sy - camera_.activeArray[1]);
    i.binX = i.binY = uint8_t(scale_ * area.bin);
    // RAWI's one matrix: the D65 one (MLV-App's), else the first
    const bool d65second = (camera_.flags & PhoneCamera::kIlluminant2) && camera_.illuminant2 == 21 && camera_.illuminant1 != 21;
    std::copy_n(d65second ? camera_.colorMatrix2 : camera_.colorMatrix1, 9, i.colorMatrix);
    i.calibrationIlluminant = d65second ? camera_.illuminant2 : camera_.illuminant1;
    i.cameraName = make_ + " " + model_;
    char lens[96];
    std::snprintf(lens, sizeof lens, "camera %s %.2fmm f/%.2f", id_.c_str(), camera_.focalLength, camera_.aperture);
    i.lensName = lens;
    i.focalLength = latest.focalLength;
    i.aperture = latest.aperture;
    i.iso = uint32_t(std::max(0, latest.iso));
    i.shutterUs = uint64_t(std::max<int64_t>(0, latest.exposureTime) / 1000);
    std::copy_n(latest.asShotNeutral, 3, i.asShotNeutral);
    i.kelvin = uint32_t(std::max(0, wb_.kelvin));
    if (!i.kelvin && wb_.neutralR > 0 && wb_.neutralB > 0) {
        const double n[3] = {wb_.neutralR, 1, wb_.neutralB};
        i.kelvin = uint32_t(std::lround(color::kelvinOf(camera_, n)));
    }
    i.startUnixSeconds = int64_t(std::time(nullptr));
    i.software = camera_.software;
    i.metaForm = o.nativeMeta ? MetaForm::Native : MetaForm::Debg;
    recSound_ = sound_.running() && soundWanted_;
    if (recSound_) {
        i.audioChannels = sound_.channels();
        i.audioRate = sound_.rate();
        i.audioBits = soundBits_;
    }
    cfg.hasCamera = true;
    cfg.camera = camera_;
    cfg.camera.recordedArea[0] = sx;
    cfg.camera.recordedArea[1] = sy;
    cfg.camera.recordedArea[2] = sx + area.outWidth * area.bin * scale_;
    cfg.camera.recordedArea[3] = sy + area.outHeight * area.bin * scale_;
    cfg.camera.binX = cfg.camera.binY = uint8_t(scale_ * area.bin);
    cfg.ringBytes = o.ringBytes;
    cfg.file.splitBytes = o.splitBytes;
    cfg.file.open = o.open;
    cfg.metaWaitNs = 500'000'000;
    // the tilt (ELVL), an MLV v2.1's alone: from the gravity sensor while the recorder lives (its
    // encoders ask it)
    if (o.nativeMeta) {
        auto motion = std::make_shared<Motion>(camera_.sensorOrientation, frontFacing_, timestampClock_);
        if (motion->start())
            cfg.level = [motion](int64_t t, int32_t& roll, int32_t& pitch) { return motion->levelAt(t, roll, pitch); };
    }

    auto rec = std::make_unique<Recorder>();
    if (!rec->start(path, cfg, error)) return false;
    {
        std::lock_guard<std::mutex> lk(recMutex_);
        area_ = area;
        recorder_ = std::move(rec);
        recStartNs_ = Now();
    }
    recording_ = true;
    LOGI("recording %s: %dx%d %d bits %s, from %d,%d of the %dx%d raw frame%s, %d fps", path.c_str(), i.width, i.height,
         i.bitsPerPixel, !i.lj92 ? "packed" : o.codec == 2 ? "LJ92 fine" : o.codec == 3 ? "LJ92 small" : "LJ92", area.x, area.y, rawW_, rawH_, area.bin == 2 ? " binned 2x2" : "", frameRate());
    return true;
}

bool Camera::setSound(bool on, std::string* error) {
    soundWanted_ = on;   // (a recording keeps its sound, or its silence, to its end)
    if (!on) {
        if (!recording_) sound_.stop();
        return true;
    }
    if (sound_.running()) return true;
    return sound_.start(48000, 2, timestampClock_, soundProcessed_, soundDevice_,
                        [this](const int32_t* pcm, size_t frames, int64_t timeNs) {
                            if (!recording_ || !recSound_) return;
                            std::lock_guard<std::mutex> lk(recMutex_);
                            if (recorder_) recorder_->pushSound(pcm, frames, timeNs);
                        },
                        error);
}

bool Camera::setSoundMode(bool processed, float gainDb, std::string* error) {
    sound_.setGainDb(gainDb);
    if (processed == soundProcessed_) return true;
    if (recording_) {
        if (error) *error = "not while recording";
        return false;
    }
    soundProcessed_ = processed;
    if (!sound_.running()) return true;   // (taken as it starts)
    sound_.stop();
    return setSound(true, error);
}

bool Camera::setSoundDevice(int deviceId, std::string* error) {
    if (deviceId == soundDevice_) return true;
    if (recording_) {
        if (error) *error = "not while recording";
        return false;
    }
    soundDevice_ = deviceId;
    if (!sound_.running()) return true;   // (taken as it starts)
    sound_.stop();
    return setSound(true, error);
}

std::unique_ptr<Recorder> Camera::detachRecorder() {
    recording_ = false;
    std::lock_guard<std::mutex> lk(recMutex_);
    if (recorder_) closing_.emplace_back(recorder_.get(), area_);
    return std::move(recorder_);
}

void Camera::recorderStopped(const Recorder* r) {
    std::lock_guard<std::mutex> lk(recMutex_);
    for (auto it = closing_.begin(); it != closing_.end(); ++it)
        if (it->first == r) {
            closing_.erase(it);
            break;
        }
}

bool Camera::stopRecording(std::string* error) {
    std::unique_ptr<Recorder> rec = detachRecorder();
    if (!rec) {
        if (error) *error = "not recording";
        return false;
    }
    std::string err;
    const bool ok = rec->stop(&err);
    recorderStopped(rec.get());
    const RecorderStats s = rec->stats();
    LOGI("recorded %llu frames (%llu dropped), %.1f MB", (unsigned long long)s.written, (unsigned long long)s.dropped, s.bytes / 1e6);
    if (!ok) {
        SetError("recording: " + err);
        if (error) *error = err;
    }
    return ok;
}

// --- stills ---

int Camera::PictureRotation() const {
    const int device = (deviceRotation_.load() + 45) / 90 * 90 % 360;
    return frontFacing_ ? (camera_.sensorOrientation - device + 360) % 360 : (camera_.sensorOrientation + device) % 360;
}

bool Camera::takeStill(const std::string& path, bool lossless, const FileOpener& open, std::string* error) {
    if (!session_) {
        if (error) *error = "the camera isn't running";
        return false;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    if (stills_.size() >= 3) {
        if (error) *error = "still busy";
        return false;
    }
    StillJob j;
    j.path = path;
    j.open = open;
    j.lossless = lossless;
    j.rotation = PictureRotation();
    j.width = rawW_;
    j.height = rawH_;
    j.bits = bits_;
    std::copy_n(blackPattern_, 4, j.black);
    j.camera = std::make_shared<const PhoneCamera>(camera_);
    stills_.push_back(std::move(j));
    return true;
}

// A still through a FileOpener (a USB drive's): encoded, then written to the file it opens
static bool WriteStillTo(const FileOpener& open, const std::string& path, const dng::Still& s, std::string* error) {
    std::vector<uint8_t> file;
    if (!dng::encodeStill(s, file, error)) return false;
    const size_t slash = path.find_last_of('/');
    const int fd = open(slash == std::string::npos ? path : path.substr(slash + 1), error);
    if (fd < 0) return false;
    size_t done = 0;
    int err = 0;
    while (done < file.size()) {
        const ssize_t n = ::write(fd, file.data() + done, file.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            err = n < 0 ? errno : ENOSPC;
            break;
        }
        done += size_t(n);
    }
    if (!err && ::fsync(fd) != 0) err = errno;
    ::close(fd);
    const bool ok = !err;
    if (!ok && error) *error = std::string("can't write ") + path + ": " + std::strerror(err);
    return ok;
}

void Camera::StillLoop() {
    for (;;) {
        StillJob job;
        PhoneFrame meta;
        bool haveMeta = false;
        {
            std::unique_lock<std::mutex> lk(mutex_);
            int64_t waitedSince = 0;
            for (;;) {
                // (closing: those whose frame was taken still written, the rest dropped)
                if (stillQuit_ && (stills_.empty() || stills_.front().timestamp < 0)) return;
                if (!stills_.empty() && stills_.front().timestamp == -2) {   // the camera closed first
                    stills_.pop_front();
                    continue;
                }
                if (!stills_.empty() && stills_.front().timestamp >= 0) {
                    const int64_t ts = stills_.front().timestamp;
                    for (const auto& r : results_)
                        if (r.sensorTimestamp == ts) meta = r, haveMeta = true;
                    if (!waitedSince) waitedSince = Now();
                    // (without: a second on, or at once when closing: no more results come)
                    if (haveMeta || stillQuit_ || Now() - waitedSince > 1'000'000'000) break;
                }
                stillCv_.wait_for(lk, std::chrono::milliseconds(50));
            }
            job = std::move(stills_.front());
            stills_.pop_front();
            stillWriting_ = true;
        }
        const PhoneCamera& cam = *job.camera;
        if (!haveMeta) {
            meta.sensorTimestamp = job.timestamp;
            std::copy_n(job.black, 4, meta.black);
            meta.white = cam.whiteLevel;
        }
        // the bit depth that holds every value (a sensor may give some above its white level)
        uint16_t top = 0;
        for (uint16_t v : job.pixels) top = std::max(top, v);
        dng::Still s;
        s.data = job.pixels.data();
        s.width = job.width;
        s.height = job.height;
        s.stride = size_t(job.width);
        s.bits = std::max(job.bits, BitsOf(top));
        s.cfa = cam.sensorCfa;
        s.camera = &cam;
        s.frame = &meta;
        s.orientation = job.rotation;
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        s.unixSeconds = int64_t(now) + local.tm_gmtoff;   // (EXIF's times are local)
        s.lossless = job.lossless;
        std::string err;
        const int64_t t0 = Now();
        const bool ok = job.open ? WriteStillTo(job.open, job.path, s, &err) : dng::writeStill(job.path, s, &err);
        const double ms = (Now() - t0) / 1e6;
        {
            std::lock_guard<std::mutex> lk(mutex_);
            stillWriting_ = false;
            if (ok) {
                lastStill_ = job.path;
                stillMs_ = stillMs_ > 0 ? stillMs_ * 0.7 + ms * 0.3 : ms;
            }
        }
        if (ok) LOGI("still %s in %.0f ms", job.path.c_str(), ms);
        else SetError("still: " + err);
    }
}

std::string Camera::takeError() {
    std::lock_guard<std::mutex> lk(mutex_);
    std::string e;
    e.swap(error_);
    return e;
}

Status Camera::status() {
    Status s;
    s.open = device_ != nullptr;
    s.previewing = session_ != nullptr;
    s.rawWidth = rawW_;
    s.rawHeight = rawH_;
    s.bits = bits_;
    s.fps = frameRate();
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (frameTimes_.size() >= 2) s.measuredFps = (frameTimes_.size() - 1) * 1e9 / double(frameTimes_.back() - frameTimes_.front());
        s.level = level_;
        if (!results_.empty()) {
            const PhoneFrame& f = results_.back();
            s.iso = f.iso, s.exposureNs = f.exposureTime;
            s.focusDiopters = f.focusDistance;
            s.lensMoving = f.flags & PhoneFrame::kLensMoving;
            const double n[3] = {f.asShotNeutral[0].value(), f.asShotNeutral[1].value(), f.asShotNeutral[2].value()};
            s.wbKelvin = int(std::lround(color::kelvinOf(camera_, n)));
        }
        s.afState = afState_;
        s.aeState = aeState_;
        s.lastStill = lastStill_;
        s.error = error_;
        s.stillsPending = int(stills_.size()) + (stillWriting_ ? 1 : 0);
        s.stillMs = stillMs_;
    }
    s.sound = sound_.running();
    s.soundChannels = sound_.channels();
    s.soundDb = sound_.takePeakDb();
    s.soundOverruns = sound_.overruns();
    {
        std::lock_guard<std::mutex> lk(recMutex_);
        if (recorder_) {
            s.recording = true;
            s.rec = recorder_->stats();
            s.recordSeconds = (Now() - recStartNs_) / 1e9;
        }
        for (auto& [r, a] : closing_) {
            const RecorderStats c = r->stats();
            const double frame = c.written ? double(c.bytes) / c.written : 0;
            ++s.saving;
            s.savingBytes += double(c.ringUsed) + c.stagingUsed * frame;
        }
    }
    return s;
}

}  // namespace mlvcam::app
