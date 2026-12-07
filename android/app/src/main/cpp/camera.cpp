// SPDX-License-Identifier: GPL-2.0-or-later
#include "camera.h"

#include "dng/dng_writer.h"
#include "mlv/mlv_blocks.h"

#include <algorithm>
#include <android/log.h>
#include <android/native_window.h>
#include <cmath>
#include <cstring>
#include <ctime>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "mlvrec", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "mlvrec", __VA_ARGS__)

namespace mlvrec::app {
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
}

Camera::~Camera() {
    close();
    {
        std::lock_guard<std::mutex> lk(mutex_);
        stillQuit_ = true;
    }
    stillCv_.notify_all();
    stillThread_.join();
    if (manager_) ACameraManager_delete(manager_);
}

void Camera::SetError(const std::string& e) {
    LOGE("%s", e.c_str());
    std::lock_guard<std::mutex> lk(mutex_);
    error_ = e;
}

bool Camera::ReadCharacteristics(const ACameraMetadata* c, std::string* error) {
    ACameraMetadata_const_entry e;
    bool raw = false;
    if (Entry(c, ACAMERA_REQUEST_AVAILABLE_CAPABILITIES, &e))
        for (uint32_t i = 0; i < e.count; ++i) raw = raw || e.data.u8[i] == ACAMERA_REQUEST_AVAILABLE_CAPABILITIES_RAW;
    // the largest RAW16 output
    rawW_ = rawH_ = 0;
    if (Entry(c, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &e))
        for (uint32_t i = 0; i + 3 < e.count; i += 4) {
            const int32_t* s = e.data.i32 + i;
            if (s[0] == AIMAGE_FORMAT_RAW16 && s[3] == ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT &&
                int64_t(s[1]) * s[2] > int64_t(rawW_) * rawH_)
                rawW_ = s[1], rawH_ = s[2];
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

    // the RAW16 frame is the pre-correction active array (as DngCreator takes it)
    int32_t area[4] = {0, 0, rawW_, rawH_};   // left, top, width, height
    if (Entry(c, ACAMERA_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, &e) && e.count >= 4) std::copy_n(e.data.i32, 4, area);
    p.activeArray[0] = area[0];
    p.activeArray[1] = area[1];
    p.activeArray[2] = area[0] + area[2];
    p.activeArray[3] = area[1] + area[3];
    p.recordedArea[0] = area[0] + offX_;
    p.recordedArea[1] = area[1] + offY_;
    p.recordedArea[2] = area[0] + offX_ + (rawW_ - 2 * offX_);
    p.recordedArea[3] = area[1] + offY_ + (rawH_ - 2 * offY_);
    if (Entry(c, ACAMERA_SENSOR_ORIENTATION, &e)) p.sensorOrientation = uint16_t(e.data.i32[0]);
    frontFacing_ = false;
    if (Entry(c, ACAMERA_LENS_FACING, &e)) {
        frontFacing_ = e.data.u8[0] == ACAMERA_LENS_FACING_FRONT;
        p.lensFacing = e.data.u8[0] == ACAMERA_LENS_FACING_FRONT ? 1 : e.data.u8[0] == ACAMERA_LENS_FACING_BACK ? 0 : 2;
    }
    if (Entry(c, ACAMERA_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &e)) p.focalLength = e.data.f[0];
    if (Entry(c, ACAMERA_LENS_INFO_AVAILABLE_APERTURES, &e)) p.aperture = e.data.f[0];
    if (Entry(c, ACAMERA_SENSOR_INFO_PHYSICAL_SIZE, &e) && e.count >= 2) p.sensorSize[0] = e.data.f[0], p.sensorSize[1] = e.data.f[1];
    mapW_ = mapH_ = 0;
    if (Entry(c, ACAMERA_LENS_INFO_SHADING_MAP_SIZE, &e) && e.count >= 2) mapW_ = e.data.i32[0], mapH_ = e.data.i32[1];
    p.manufacturer = make_;
    p.model = model_;
    p.cameraId = id_;
    p.software = "mlvrec 0.1.0";

    // the frame rate: the one asked for, if RAW16 at full size is that fast; an AE range ending there
    int64_t minDuration = 0;
    if (Entry(c, ACAMERA_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, &e))
        for (uint32_t i = 0; i + 3 < e.count; i += 4) {
            const int64_t* d = e.data.i64 + i;
            if (d[0] == AIMAGE_FORMAT_RAW16 && d[1] == rawW_ && d[2] == rawH_) minDuration = d[3];
        }
    const int maxFps = minDuration > 0 ? int(1e9 / double(minDuration) + 0.01) : fps_;
    int want = std::min(fps_, std::max(1, maxFps));
    int best[2] = {0, 0};
    if (Entry(c, ACAMERA_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, &e))
        for (uint32_t i = 0; i + 1 < e.count; i += 2) {
            const int lo = e.data.i32[i], hi = e.data.i32[i + 1];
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
         id_.c_str(), rawW_, rawH_, bits_, p.sensorCfa, offX_, offY_, fps_, fpsRange_[0], fpsRange_[1], maxFps, mapW_, mapH_);
    return true;
}

bool Camera::open(const std::string& id, const std::string& make, const std::string& model, int fps, std::string* error) {
    close();
    id_ = id;
    make_ = make;
    model_ = model;
    fps_ = fps > 0 ? fps : 30;
    ACameraMetadata* chars = nullptr;
    if (ACameraManager_getCameraCharacteristics(manager_, id.c_str(), &chars) != ACAMERA_OK) {
        if (error) *error = "no camera " + id;
        return false;
    }
    const bool ok = ReadCharacteristics(chars, error);
    ACameraMetadata_free(chars);
    if (!ok) return false;
    deviceCallbacks_.context = this;
    deviceCallbacks_.onDisconnected = OnDisconnected;
    deviceCallbacks_.onError = OnError;
    const camera_status_t st = ACameraManager_openCamera(manager_, id.c_str(), &deviceCallbacks_, &device_);
    if (st != ACAMERA_OK) {
        device_ = nullptr;
        if (error) *error = "can't open camera " + id + " (" + std::to_string(int(st)) + ")";
        return false;
    }
    std::lock_guard<std::mutex> lk(mutex_);
    error_.clear();
    results_.clear();
    frameTimes_.clear();
    return true;
}

bool Camera::startPreview(ANativeWindow* preview, std::string* error) {
    if (!device_) {
        if (error) *error = "no camera open";
        return false;
    }
    auto fail = [&](const char* what, int st) {
        if (error) *error = std::string(what) + " failed (" + std::to_string(st) + ")";
        return false;
    };
    media_status_t ms = AImageReader_new(rawW_, rawH_, AIMAGE_FORMAT_RAW16, kRawImages, &reader_);
    if (ms != AMEDIA_OK) {
        reader_ = nullptr;
        return fail("AImageReader_new", ms);
    }
    imageListener_.context = this;
    imageListener_.onImageAvailable = OnImage;
    AImageReader_setImageListener(reader_, &imageListener_);
    AImageReader_getWindow(reader_, &rawWindow_);
    ANativeWindow_acquire(rawWindow_);
    preview_ = preview;  // (the caller's reference, ours now)

    camera_status_t st;
    ACaptureSessionOutputContainer_create(&outputs_);
    ACaptureSessionOutput_create(rawWindow_, &rawOutput_);
    ACaptureSessionOutputContainer_add(outputs_, rawOutput_);
    if (preview_) {
        ACaptureSessionOutput_create(preview_, &previewOutput_);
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
    ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, fpsRange_);

    sessionCallbacks_.context = this;
    sessionCallbacks_.onClosed = OnSessionClosed;
    sessionCallbacks_.onReady = OnSessionReady;
    sessionCallbacks_.onActive = OnSessionActive;
    if ((st = ACameraDevice_createCaptureSession(device_, outputs_, &sessionCallbacks_, &session_)) != ACAMERA_OK) {
        session_ = nullptr;
        return fail("createCaptureSession", st);
    }
    captureCallbacks_ = {};
    captureCallbacks_.context = this;
    captureCallbacks_.onCaptureCompleted = OnResult;
    captureCallbacks_.onCaptureFailed = OnFailed;
    if ((st = ACameraCaptureSession_setRepeatingRequest(session_, &captureCallbacks_, 1, &request_, nullptr)) != ACAMERA_OK)
        return fail("setRepeatingRequest", st);
    return true;
}

void Camera::close() {
    if (recording_) stopRecording(nullptr);
    if (session_) {
        ACameraCaptureSession_stopRepeating(session_);
        ACameraCaptureSession_close(session_);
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
    if (device_) ACameraDevice_close(device_), device_ = nullptr;
    if (rawWindow_) ANativeWindow_release(rawWindow_), rawWindow_ = nullptr;
    if (reader_) AImageReader_delete(reader_), reader_ = nullptr;   // (waits for its listener)
    if (preview_) ANativeWindow_release(preview_), preview_ = nullptr;
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& s : stills_)
        if (s.timestamp < 0) s.timestamp = -2;   // no frame will come: dropped by the still thread
    stillCv_.notify_all();
}

// --- frames and results ---

void Camera::OnImage(void* self, AImageReader* reader) {
    auto* c = static_cast<Camera*>(self);
    AImage* image = nullptr;
    // every frame (a recording takes each one; the reader has few buffers)
    while (AImageReader_acquireNextImage(reader, &image) == AMEDIA_OK && image) {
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
                if (c->recorder_) c->recorder_->pushFrame(px + size_t(c->offY_) * stride + c->offX_, stride, ts);
            }
            {
                std::lock_guard<std::mutex> lk(c->mutex_);
                c->frameTimes_.push_back(ts);
                while (c->frameTimes_.size() > 31) c->frameTimes_.pop_front();
                for (auto& s : c->stills_) {
                    if (s.timestamp != -1) continue;
                    s.pixels.resize(size_t(c->rawW_) * c->rawH_);
                    for (int y = 0; y < c->rawH_; ++y) std::memcpy(&s.pixels[size_t(y) * c->rawW_], px + size_t(y) * stride, size_t(c->rawW_) * 2);
                    s.timestamp = ts;
                    c->stillCv_.notify_all();
                    break;   // (one still a frame)
                }
            }
        }
        AImage_delete(image);
    }
}

PhoneFrame Camera::FrameOf(const ACameraMetadata* r) const {
    PhoneFrame f;
    ACameraMetadata_const_entry e;
    if (Entry(r, ACAMERA_SENSOR_TIMESTAMP, &e)) f.sensorTimestamp = e.data.i64[0];
    if (Entry(r, ACAMERA_SENSOR_EXPOSURE_TIME, &e)) f.exposureTime = e.data.i64[0];
    if (Entry(r, ACAMERA_SENSOR_FRAME_DURATION, &e)) f.frameDuration = e.data.i64[0];
    if (Entry(r, ACAMERA_SENSOR_SENSITIVITY, &e)) f.iso = e.data.i32[0];
    if (Entry(r, ACAMERA_LENS_FOCUS_DISTANCE, &e)) f.focusDistance = e.data.f[0];
    f.focalLength = camera_.focalLength;
    if (Entry(r, ACAMERA_LENS_FOCAL_LENGTH, &e)) f.focalLength = e.data.f[0];
    f.aperture = camera_.aperture;
    if (Entry(r, ACAMERA_LENS_APERTURE, &e)) f.aperture = e.data.f[0];
    if (Entry(r, ACAMERA_SENSOR_NEUTRAL_COLOR_POINT, &e) && e.count >= 3)
        for (int i = 0; i < 3; ++i) f.asShotNeutral[i] = {e.data.r[i].numerator, e.data.r[i].denominator};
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

PhoneFrame Camera::Stored(const PhoneFrame& in) const {
    if (!offX_ && !offY_) return in;
    PhoneFrame f = in;
    // stored position (x, y) is the sensor's (x + offX, y + offY)
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 2; ++x) {
            const int from = ((y + offY_) & 1) * 2 + ((x + offX_) & 1);
            f.black[y * 2 + x] = in.black[from];
            f.noise[(y * 2 + x) * 2] = in.noise[from * 2];
            f.noise[(y * 2 + x) * 2 + 1] = in.noise[from * 2 + 1];
        }
    // a row in: the stored frame's even rows are the sensor's odd ones
    if (offY_ && !f.shading.empty()) {
        const size_t n = size_t(f.mapWidth) * f.mapHeight;
        std::swap_ranges(f.shading.begin() + n, f.shading.begin() + 2 * n, f.shading.begin() + 2 * n);
    }
    return f;
}

void Camera::OnResult(void* self, ACameraCaptureSession*, ACaptureRequest*, const ACameraMetadata* result) {
    auto* c = static_cast<Camera*>(self);
    PhoneFrame f = c->FrameOf(result);
    if (c->recording_) {
        std::lock_guard<std::mutex> lk(c->recMutex_);
        if (c->recorder_) c->recorder_->pushMetadata(c->Stored(f));
    }
    {
        std::lock_guard<std::mutex> lk(c->mutex_);
        c->results_.push_back(std::move(f));
        while (c->results_.size() > kResultsKept) c->results_.pop_front();
    }
    c->stillCv_.notify_all();
}

void Camera::OnFailed(void* self, ACameraCaptureSession*, ACaptureRequest*, ACameraCaptureFailure* failure) {
    LOGE("capture failed: frame %lld, reason %d", (long long)failure->frameNumber, failure->reason);
}

void Camera::OnDisconnected(void* self, ACameraDevice*) { static_cast<Camera*>(self)->SetError("the camera was disconnected"); }

void Camera::OnError(void* self, ACameraDevice*, int error) {
    static_cast<Camera*>(self)->SetError("camera error " + std::to_string(error));
}

// --- recording ---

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
    const PhoneFrame stored = Stored(latest);
    RecorderConfig cfg;
    RecordingInfo& i = cfg.info;
    i.width = uint16_t(rawW_ - 2 * offX_);
    i.height = uint16_t(rawH_ - 2 * offY_);
    i.bitsPerPixel = bits_;
    i.blackLevel = int(std::lround((stored.black[0] + stored.black[1] + stored.black[2] + stored.black[3]) / 4));
    i.whiteLevel = latest.white > 0 ? int(latest.white) : camera_.whiteLevel;
    i.cfa = MLV_CFA_RGGB;
    i.lj92 = o.lj92;
    i.lj92Camera = true;
    i.fpsNum = uint32_t(fps_) * 1000;
    i.fpsDen = 1000;
    i.sensorWidth = uint16_t(camera_.activeArray[2] - camera_.activeArray[0]);
    i.sensorHeight = uint16_t(camera_.activeArray[3] - camera_.activeArray[1]);
    i.offsetX = int16_t(offX_);
    i.offsetY = int16_t(offY_);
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
    i.startUnixSeconds = int64_t(std::time(nullptr));
    i.software = camera_.software;
    i.metaForm = o.nativeMeta ? MetaForm::Native : MetaForm::Debg;
    cfg.hasCamera = true;
    cfg.camera = camera_;
    cfg.ringBytes = o.ringBytes;
    cfg.file.splitBytes = o.splitBytes;
    cfg.metaWaitNs = 500'000'000;

    auto rec = std::make_unique<Recorder>();
    if (!rec->start(path, cfg, error)) return false;
    {
        std::lock_guard<std::mutex> lk(recMutex_);
        recorder_ = std::move(rec);
        recStartNs_ = Now();
    }
    recording_ = true;
    LOGI("recording %s: %dx%d %d bits %s", path.c_str(), i.width, i.height, i.bitsPerPixel, o.lj92 ? "LJ92" : "packed");
    return true;
}

std::unique_ptr<Recorder> Camera::detachRecorder() {
    recording_ = false;
    std::lock_guard<std::mutex> lk(recMutex_);
    return std::move(recorder_);
}

bool Camera::stopRecording(std::string* error) {
    std::unique_ptr<Recorder> rec = detachRecorder();
    if (!rec) {
        if (error) *error = "not recording";
        return false;
    }
    std::string err;
    const bool ok = rec->stop(&err);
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

bool Camera::takeStill(const std::string& path, bool lossless, std::string* error) {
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
    j.lossless = lossless;
    j.rotation = PictureRotation();
    stills_.push_back(std::move(j));
    return true;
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
                if (stillQuit_) return;
                if (!stills_.empty() && stills_.front().timestamp == -2) {   // the camera closed first
                    stills_.pop_front();
                    continue;
                }
                if (!stills_.empty() && stills_.front().timestamp >= 0) {
                    const int64_t ts = stills_.front().timestamp;
                    for (const auto& r : results_)
                        if (r.sensorTimestamp == ts) meta = r, haveMeta = true;
                    if (!waitedSince) waitedSince = Now();
                    if (haveMeta || Now() - waitedSince > 1'000'000'000) break;   // (without: a second on)
                }
                stillCv_.wait_for(lk, std::chrono::milliseconds(50));
            }
            job = std::move(stills_.front());
            stills_.pop_front();
        }
        if (!haveMeta) {
            meta.sensorTimestamp = job.timestamp;
            std::copy_n(blackPattern_, 4, meta.black);
            meta.white = camera_.whiteLevel;
        }
        // the bit depth that holds every value (a sensor may give some above its white level)
        uint16_t top = 0;
        for (uint16_t v : job.pixels) top = std::max(top, v);
        dng::Still s;
        s.data = job.pixels.data();
        s.width = rawW_;
        s.height = rawH_;
        s.stride = size_t(rawW_);
        s.bits = std::max(bits_, BitsOf(top));
        s.cfa = camera_.sensorCfa;
        s.camera = &camera_;
        s.frame = &meta;
        s.orientation = job.rotation;
        const std::time_t now = std::time(nullptr);
        std::tm local{};
        localtime_r(&now, &local);
        s.unixSeconds = int64_t(now) + local.tm_gmtoff;   // (EXIF's times are local)
        s.lossless = job.lossless;
        std::string err;
        const int64_t t0 = Now();
        if (dng::writeStill(job.path, s, &err)) {
            LOGI("still %s in %.0f ms", job.path.c_str(), (Now() - t0) / 1e6);
            std::lock_guard<std::mutex> lk(mutex_);
            lastStill_ = job.path;
        } else {
            SetError("still: " + err);
        }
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
    s.fps = fps_;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (frameTimes_.size() >= 2) s.measuredFps = (frameTimes_.size() - 1) * 1e9 / double(frameTimes_.back() - frameTimes_.front());
        if (!results_.empty()) s.iso = results_.back().iso, s.exposureNs = results_.back().exposureTime;
        s.lastStill = lastStill_;
        s.error = error_;
        s.stillsPending = int(stills_.size());
    }
    {
        std::lock_guard<std::mutex> lk(recMutex_);
        if (recorder_) {
            s.recording = true;
            s.rec = recorder_->stats();
            s.recordSeconds = (Now() - recStartNs_) / 1e9;
        }
    }
    return s;
}

}  // namespace mlvrec::app
