// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The app's native calls (org.mlvcam.app.Native): one camera at a time.
#include "camera.h"
#include "color/white_balance.h"
#include "player.h"
#include "dng/dng_reader.h"
#include "mlv/mlv_blocks.h"
#include "mlv/mlv_reader.h"
#include "play/render.h"

#include <android/bitmap.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using mlvcam::app::Camera;

namespace {

std::mutex gMutex;   // the camera's calls, one at a time
std::unique_ptr<Camera> gCamera;
std::mutex gTextMutex;   // the texts below
std::string gError, gCameraError, gLastStill;
std::atomic<int> gRotation{0};
mlvcam::app::Exposure gExposure;   // (under gMutex)
mlvcam::app::Focus gFocus;         // (under gMutex)
bool gOis = true;                   // (under gMutex)
mlvcam::app::WhiteBalance gWb;      // (under gMutex)
// the open lens's calibration, for white balance's sums (its own lock: a measure holds gMutex a while)
std::mutex gCalibMutex;
mlvcam::PhoneCamera gCalib;
bool gCalibKnown = false;
bool gSoundProcessed = false;       // (under gMutex)
float gSoundGain = 0;               // (dB; under gMutex)
int gSoundDevice = 0;               // (the microphone's AudioDeviceInfo id, 0 Android's; under gMutex)
std::atomic<int> gScopeWhat{0}, gScopeAxis{0};   // (the scopes asked: kept for the next camera)
std::atomic<bool> gScopeReversed{false};
std::atomic<float> gScopeGrey{-3.5f};
int gSoundBits = 24;                // (under gMutex)
bool gSound = false;                // (under gMutex)

JavaVM* gVm = nullptr;

// Text between Java (UTF-16) and C++ (UTF-8), converted here: JNI's own "UTF" is modified UTF-8
// (an emoji six bytes, not four: a path with one names no file), and NewStringUTF aborts on bytes
// that aren't (CheckJNI) where a file's names may be anything; those read as U+FFFD
std::string Str(JNIEnv* env, jstring s) {
    if (!s) return {};
    const jsize n = env->GetStringLength(s);
    std::u16string u(size_t(n), u'\0');
    env->GetStringRegion(s, 0, n, reinterpret_cast<jchar*>(u.data()));
    std::string out;
    out.reserve(u.size());
    for (size_t i = 0; i < u.size(); ++i) {
        uint32_t cp = u[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < u.size() && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (u[++i] - 0xDC00);
        else if (cp >= 0xD800 && cp < 0xE000)
            cp = 0xFFFD;   // (a lone surrogate)
        if (cp < 0x80) {
            out += char(cp);
        } else if (cp < 0x800) {
            out += char(0xC0 | cp >> 6), out += char(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += char(0xE0 | cp >> 12), out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xF0 | cp >> 18), out += char(0x80 | ((cp >> 12) & 0x3F));
            out += char(0x80 | ((cp >> 6) & 0x3F)), out += char(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

jstring JStr(JNIEnv* env, const std::string& s) {
    std::u16string u;
    u.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = uint8_t(s[i]);
        const int len = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        uint32_t cp = len == 1 ? c : len == 2 ? c & 0x1Fu : len == 3 ? c & 0x0Fu : c & 0x07u;
        bool ok = len > 0 && i + size_t(len) <= s.size();
        for (int k = 1; ok && k < len; ++k) {
            const uint8_t d = uint8_t(s[i + size_t(k)]);
            ok = (d & 0xC0) == 0x80;
            cp = cp << 6 | (d & 0x3Fu);
        }
        // (no overlong forms, surrogates or past U+10FFFF)
        if (ok && ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp < 0xE000))) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF))))
            ok = false;
        if (!ok) {
            u += u'\uFFFD';
            ++i;
            continue;
        }
        if (cp >= 0x10000) {
            u += char16_t(0xD800 + ((cp - 0x10000) >> 10));
            u += char16_t(0xDC00 + ((cp - 0x10000) & 0x3FF));
        } else {
            u += char16_t(cp);
        }
        i += size_t(len);
    }
    return env->NewString(reinterpret_cast<const jchar*>(u.data()), jsize(u.size()));
}

// A FileOpener calling `opener` (org.mlvcam.app.FileOpener: open(name) -> a detached descriptor or
// -1), from any thread (attached for the call, as the recorder's writer thread isn't)
mlvcam::app::FileOpener Opener(JNIEnv* env, jobject opener) {
    if (!opener) return {};
    env->GetJavaVM(&gVm);
    struct Ref {
        jobject obj;
        jmethodID open;
        ~Ref() {
            JNIEnv* e = nullptr;
            const bool attach = gVm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK;
            if (attach && gVm->AttachCurrentThread(&e, nullptr) != JNI_OK) return;
            e->DeleteGlobalRef(obj);
            if (attach) gVm->DetachCurrentThread();
        }
    };
    auto ref = std::make_shared<Ref>();
    ref->obj = env->NewGlobalRef(opener);
    ref->open = env->GetMethodID(env->GetObjectClass(opener), "open", "(Ljava/lang/String;)I");
    return [ref](const std::string& name, std::string* error) -> int {
        JNIEnv* e = nullptr;
        const bool attach = gVm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK;
        if (attach && gVm->AttachCurrentThread(&e, nullptr) != JNI_OK) {
            if (error) *error = "can't attach to the VM";
            return -1;
        }
        jstring n = JStr(e, name);
        int fd = e->CallIntMethod(ref->obj, ref->open, n);
        if (e->ExceptionCheck()) {
            e->ExceptionClear();
            fd = -1;
        }
        e->DeleteLocalRef(n);
        if (attach) gVm->DetachCurrentThread();
        if (fd < 0 && error) *error = "the drive refused it";
        return fd;
    };
}

jboolean Fail(const std::string& e) {
    std::lock_guard<std::mutex> lk(gTextMutex);
    gError = e;
    return JNI_FALSE;
}

}  // namespace

extern "C" {

// Opens camera `id` and starts its RAW16 stream and preview (on `surface`). False: lastError().
// The one open already (another of its lenses, sizes or rates): kept open, its session made again.
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_open(JNIEnv* env, jclass, jstring id, jstring physicalId, jstring make, jstring model, jint fps,
                                                           jint rawWidth, jint rawHeight, jobject surface) {
    std::lock_guard<std::mutex> lk(gMutex);
    std::unique_ptr<Camera> cam;
    if (gCamera && gCamera->cameraId() == Str(env, id)) cam = std::move(gCamera);
    gCamera.reset();
    if (!cam) cam = std::make_unique<Camera>();
    std::string err;
    if (!cam->open(Str(env, id), Str(env, physicalId), Str(env, make), Str(env, model), fps, rawWidth, rawHeight, &err)) return Fail(err);
    ANativeWindow* window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    cam->setDeviceRotation(gRotation);
    cam->setExposure(gExposure, nullptr);   // (kept: applied as the preview starts)
    cam->setStabilization(gOis, nullptr);
    cam->setWhiteBalance(gWb, nullptr);
    cam->setScopes(gScopeWhat, gScopeAxis, gScopeReversed, gScopeGrey);
    {
        std::lock_guard<std::mutex> cl(gCalibMutex);
        gCalib = cam->phoneCamera();
        gCalibKnown = true;
    }
    gFocus.x = gFocus.y = -1;               // (a point of the last camera's: none)
    cam->setFocus(gFocus, false, nullptr);
    if (!cam->startPreview(window, &err)) return Fail(err);
    cam->setSoundMode(gSoundProcessed, gSoundGain, nullptr);
    cam->setSoundDevice(gSoundDevice, nullptr);
    cam->setSoundBits(gSoundBits);
    if (gSound && !cam->setSound(true, &err)) Fail(err);   // (the camera works without)
    gCamera = std::move(cam);
    return JNI_TRUE;
}

// The camera idle: no RAW frames, the device kept open with a small stream, the microphone kept
// (open() of it again resumes: to Android both still in use, so no privacy chip, and its status
// bar, as it resumes)
JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_standby(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(gMutex);
    if (gCamera) gCamera->standby();
}

JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_close(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(gMutex);
    gCamera.reset();
}

// The lens's optical stabilization on or off (kept for the next open). False: lastError()
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_setStabilization(JNIEnv*, jclass, jboolean on) {
    std::lock_guard<std::mutex> lk(gMutex);
    gOis = on;
    if (!gCamera) return JNI_TRUE;
    std::string err;
    return gCamera->setStabilization(on, &err) ? JNI_TRUE : Fail(err);
}

// White balance: AWB mode (1 auto, 2-8 the camera's presets), or a temperature (kelvin > 0); kept
// for the next open. False: lastError()
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_setWhiteBalance(JNIEnv*, jclass, jint awbMode, jint kelvin, jint tint,
                                                                      jfloat neutralR, jfloat neutralB) {
    std::lock_guard<std::mutex> lk(gMutex);
    gWb.awbMode = awbMode;
    gWb.kelvin = kelvin;
    gWb.tint = tint;
    gWb.neutralR = neutralR;
    gWb.neutralB = neutralB;
    if (!gCamera) return JNI_TRUE;
    std::string err;
    return gCamera->setWhiteBalance(gWb, &err) ? JNI_TRUE : Fail(err);
}

// The white of a box (its side a fraction of the height, centred on x, y: fractions of the raw frame): {R/G, 1, B/G, its
// temperature (K, 0: off the scale)}; empty: none (lastError())
JNIEXPORT jfloatArray JNICALL Java_org_mlvcam_app_Native_measureWhite(JNIEnv* env, jclass, jfloat size, jfloat x, jfloat y) {
    std::lock_guard<std::mutex> lk(gMutex);
    float n[3];
    std::string err;
    if (!gCamera) Fail("no camera open");
    else if (!gCamera->measureWhite(size, x, y, n, &err)) Fail(err);
    else {
        const double d[3] = {n[0], n[1], n[2]};
        const auto t = mlvcam::color::temperatureOf(gCamera->phoneCamera(), d);
        const float v[5] = {n[0], n[1], n[2], float(t.kelvin), float(t.tint)};
        jfloatArray a = env->NewFloatArray(5);
        env->SetFloatArrayRegion(a, 0, 5, v);
        return a;
    }
    return env->NewFloatArray(0);
}

// The open lens's neutral at a temperature and tint: {R/G, 1, B/G}; empty: no lens open yet
JNIEXPORT jfloatArray JNICALL Java_org_mlvcam_app_Native_wbNeutral(JNIEnv* env, jclass, jfloat kelvin, jfloat tint) {
    std::lock_guard<std::mutex> lk(gCalibMutex);
    if (!gCalibKnown) return env->NewFloatArray(0);
    const auto n = mlvcam::color::neutralAt(gCalib, kelvin, tint);
    const float v[3] = {float(n[0]), 1, float(n[2])};
    jfloatArray a = env->NewFloatArray(3);
    env->SetFloatArrayRegion(a, 0, 3, v);
    return a;
}

// A neutral's temperature and tint by the open lens's calibration: {K, tint}; empty: none
JNIEXPORT jfloatArray JNICALL Java_org_mlvcam_app_Native_wbTemperature(JNIEnv* env, jclass, jfloat r, jfloat b) {
    std::lock_guard<std::mutex> lk(gCalibMutex);
    const double n[3] = {r, 1, b};
    const auto t = gCalibKnown ? mlvcam::color::temperatureOf(gCalib, n) : mlvcam::color::Temperature{};
    if (t.kelvin <= 0) return env->NewFloatArray(0);
    const float v[2] = {float(t.kelvin), float(t.tint)};
    jfloatArray a = env->NewFloatArray(2);
    env->SetFloatArrayRegion(a, 0, 2, v);
    return a;
}

// When the current session began, on the sensor timestamps' clock (0: none open)
JNIEXPORT jlong JNICALL Java_org_mlvcam_app_Native_sessionStart(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(gMutex);
    return gCamera ? jlong(gCamera->sessionStartNs()) : 0;
}

JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_startRecording(JNIEnv* env, jclass, jstring path, jint cropWidth,
                                                                     jint cropHeight, jint shiftX, jint shiftY, jint bin, jint codec,
                                                                     jboolean nativeMeta,
                                                                     jint ringMb, jlong splitBytes, jobject opener) {
    std::lock_guard<std::mutex> lk(gMutex);
    if (!gCamera) return Fail("no camera open");
    mlvcam::app::RecordOptions o;
    o.cropWidth = cropWidth;
    o.cropHeight = cropHeight;
    o.shiftX = shiftX;
    o.shiftY = shiftY;
    o.bin = bin;
    o.codec = codec;
    o.nativeMeta = nativeMeta;
    o.ringBytes = size_t(std::max(64, int(ringMb))) << 20;
    o.splitBytes = uint64_t(std::max<jlong>(0, splitBytes));
    o.open = Opener(env, opener);
    std::string err;
    return gCamera->startRecording(Str(env, path), o, &err) ? JNI_TRUE : Fail(err);
}

// {width, height, x, y, bin} of a recording of these crop, shift and binning
// (zeros: no camera open)
JNIEXPORT jintArray JNICALL Java_org_mlvcam_app_Native_recordArea(JNIEnv* env, jclass, jint cropWidth, jint cropHeight, jint shiftX,
                                                                  jint shiftY, jint bin) {
    mlvcam::app::Camera::Area a;
    a.bin = 0;
    {
        // (the camera busy a moment, its lock held: said so, -1, not "no camera")
        std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);
        if (!lk.owns_lock()) a.bin = -1;
        else if (gCamera) a = gCamera->recordArea(cropWidth, cropHeight, bin, shiftX, shiftY);
    }
    const jint v[5] = {a.outWidth, a.outHeight, a.x, a.y, a.bin};
    jintArray r = env->NewIntArray(5);
    env->SetIntArrayRegion(r, 0, 5, v);
    return r;
}

// Stops the recording: its last frames written, its files closed (a while), the camera free
// meanwhile (stills, the status, even another recording's start)
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_stopRecording(JNIEnv*, jclass) {
    std::unique_ptr<mlvcam::Recorder> rec;
    {
        std::lock_guard<std::mutex> lk(gMutex);
        if (gCamera) rec = gCamera->detachRecorder();
    }
    if (!rec) return Fail("not recording");
    std::string err;
    const bool ok = rec->stop(&err);
    {
        // (no more results to it: it goes at the end of this)
        std::lock_guard<std::mutex> lk(gMutex);
        if (gCamera) gCamera->recorderStopped(rec.get());
    }
    const mlvcam::RecorderStats s = rec->stats();
    __android_log_print(ANDROID_LOG_INFO, "MLVCam", "recorded %llu frames (%llu dropped), %.1f MB; sound %.3f s (%llu frames fixed, %d corrections)",
                        (unsigned long long)s.written, (unsigned long long)s.dropped, s.bytes / 1e6, s.soundFrames / 48000.0,
                        (unsigned long long)(s.soundSilence + s.soundSkipped), s.soundCorrections);
    __android_log_print(ANDROID_LOG_INFO, "MLVCam", "stages: %s", mlvcam::stageSummary(s).c_str());
    return ok ? JNI_TRUE : Fail("recording: " + err);
}

JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_takeStill(JNIEnv* env, jclass, jstring path, jboolean lossless, jobject opener) {
    std::lock_guard<std::mutex> lk(gMutex);
    if (!gCamera) return Fail("no camera open");
    std::string err;
    return gCamera->takeStill(Str(env, path), lossless, Opener(env, opener), &err) ? JNI_TRUE : Fail(err);
}

// Exposure: mode 0 auto, 1 locked, 2 manual (ISO, exposure ns: 0 half the frame); on the running
// camera at once, and for its next opening (open() takes it from here)
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_setExposure(JNIEnv*, jclass, jint mode, jint iso, jlong exposureNs) {
    std::lock_guard<std::mutex> lk(gMutex);
    gExposure.mode = mode;
    gExposure.iso = iso;
    gExposure.exposureNs = exposureNs;
    if (!gCamera) return JNI_TRUE;
    std::string err;
    return gCamera->setExposure(gExposure, &err) ? JNI_TRUE : Fail(err);
}

// Focus: mode 0 AF-C, 1 AF-S, 2 MF (`diopters`); the point (x, y: fractions of the frame as the
// sensor sees it; negative: the whole frame); `trigger`: AF-S focuses now. Kept for the next open.
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_setFocus(JNIEnv*, jclass, jint mode, jfloat diopters, jfloat x, jfloat y,
                                                               jboolean trigger) {
    std::lock_guard<std::mutex> lk(gMutex);
    gFocus.mode = mode;
    gFocus.diopters = diopters;
    gFocus.x = x;
    gFocus.y = y;
    if (!gCamera) return JNI_TRUE;
    std::string err;
    return gCamera->setFocus(gFocus, trigger, &err) ? JNI_TRUE : Fail(err);
}

// The preview magnified (1: whole) about a point (fractions of the frame as the sensor sees it);
// the factor applied (the camera's digital zoom at most; 0: failed, lastError())
JNIEXPORT jfloat JNICALL Java_org_mlvcam_app_Native_setMagnify(JNIEnv*, jclass, jfloat factor, jfloat x, jfloat y, jboolean raw,
                                                                jfloat focusScale) {
    std::lock_guard<std::mutex> lk(gMutex);
    if (!gCamera) return 1;
    std::string err;
    const float f = gCamera->setMagnify(factor, x, y, raw, focusScale, &err);
    if (f == 0) Fail(err);
    return f;
}

// The open lens's focus: {autofocus (0/1), closest (diopters; 0: fixed focus), hyperfocal (diopters),
// calibration (0 uncalibrated, 1 approximate, 2 calibrated)}; zeros: none open
JNIEXPORT jfloatArray JNICALL Java_org_mlvcam_app_Native_focusInfo(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lk(gMutex);
    float v[4] = {};
    if (gCamera) {
        const auto& i = gCamera->focusInfo();
        v[0] = i.autofocus, v[1] = i.minimumDiopters, v[2] = i.hyperfocalDiopters, v[3] = float(i.calibration);
    }
    jfloatArray a = env->NewFloatArray(4);
    env->SetFloatArrayRegion(a, 0, 4, v);
    return a;
}

// The microphone on or off (kept for the next open). False: lastError() (no microphone, no permission)
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_setSound(JNIEnv*, jclass, jboolean on) {
    std::lock_guard<std::mutex> lk(gMutex);
    gSound = on;
    if (!gCamera) return JNI_TRUE;
    std::string err;
    return gCamera->setSound(on, &err) ? JNI_TRUE : Fail(err);
}

// The next recordings' sound: 16 or 24 bits a sample
JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_setSoundBits(JNIEnv*, jclass, jint bits) {
    std::lock_guard<std::mutex> lk(gMutex);
    gSoundBits = bits == 24 ? 24 : 16;
    if (gCamera) gCamera->setSoundBits(gSoundBits);
}

// The microphone unprocessed or Android's processing, our gain (dB). False: lastError()
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_setSoundMode(JNIEnv*, jclass, jboolean processed, jfloat gainDb) {
    std::lock_guard<std::mutex> lk(gMutex);
    if (!gCamera) {
        gSoundProcessed = processed;
        gSoundGain = gainDb;
        return JNI_TRUE;
    }
    std::string err;
    if (!gCamera->setSoundMode(processed, gainDb, &err)) {
        gSoundGain = gainDb;
        return Fail(err);
    }
    gSoundProcessed = processed;
    gSoundGain = gainDb;
    return JNI_TRUE;
}

// The microphone: an AudioDeviceInfo id (0: Android's choice). False: lastError() (while recording)
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_setMicrophone(JNIEnv*, jclass, jint deviceId) {
    std::lock_guard<std::mutex> lk(gMutex);
    std::string err;
    if (gCamera && !gCamera->setSoundDevice(deviceId, &err)) return Fail(err);
    gSoundDevice = deviceId;
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_setDeviceRotation(JNIEnv*, jclass, jint degrees) {
    gRotation = degrees;
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);   // (else set when the camera opens)
    if (lk.owns_lock() && gCamera) gCamera->setDeviceRotation(degrees);
}

// The exposure aids and scopes asked (scope::What, or'ed; 0: none), the waveform's across (0: the
// raw frame's x, 1: its y; reversed: the other way), middle grey (stops under the clip: the
// vectorscope's exposure); kept for the next camera
JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_setScopes(JNIEnv*, jclass, jint what, jint axis, jboolean reversed, jfloat grey) {
    gScopeGrey = grey;
    gScopeWhat = what;
    gScopeAxis = axis;
    gScopeReversed = reversed;
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);   // (else set when the camera opens)
    if (lk.owns_lock() && gCamera) gCamera->setScopes(what, axis, reversed, grey);
}

// The latest overlay, if newer than `seen`: into `buffer` (direct, width x height RGBA, if it
// fits); info: {width, height}. Its number, or 0 (nothing new; never waits for the camera)
JNIEXPORT jint JNICALL Java_org_mlvcam_app_Native_takeScopeOverlay(JNIEnv* env, jclass, jint seen, jobject buffer, jintArray info) {
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);
    if (!lk.owns_lock() || !gCamera) return 0;
    auto* dst = static_cast<uint8_t*>(env->GetDirectBufferAddress(buffer));
    const jlong cap = env->GetDirectBufferCapacity(buffer);
    jint wh[2] = {0, 0};
    const int n = gCamera->takeScopes(seen, [&](const mlvcam::scope::Result& r) {
        if (r.overlay.empty() || !dst || jlong(r.overlay.size()) > cap) return;
        std::memcpy(dst, r.overlay.data(), r.overlay.size());
        wh[0] = r.width, wh[1] = r.height;
    });
    if (n) env->SetIntArrayRegion(info, 0, 2, wh);
    return n;
}

// The magnifier's latest raw window, if newer than `seen`: its values (16 bits, w x h) into `buffer`,
// info {w, h, x, y}, the colour matrix (row by row) into `matrix`. Its number, or 0
JNIEXPORT jint JNICALL Java_org_mlvcam_app_Native_takeRawWindow(JNIEnv* env, jclass, jint seen, jobject buffer, jintArray info, jfloatArray matrix) {
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);
    if (!lk.owns_lock() || !gCamera) return 0;
    auto* dst = static_cast<uint8_t*>(env->GetDirectBufferAddress(buffer));
    const jlong cap = env->GetDirectBufferCapacity(buffer);
    jint head[6] = {0, 0, 0, 0, 0, 0};
    float m[9] = {};
    const int n = gCamera->takeRawWindow(seen, [&](const Camera::RawWindow& w) {
        head[0] = w.w, head[1] = w.h, head[2] = w.x, head[3] = w.y, head[4] = w.frameW, head[5] = w.frameH;
        std::copy_n(w.matrix, 9, m);
        if (!dst || jlong(w.px.size() * 2) > cap) { head[0] = head[1] = 0; return; }
        std::memcpy(dst, w.px.data(), w.px.size() * 2);
    });
    if (n) {
        env->SetIntArrayRegion(info, 0, std::min<jsize>(6, env->GetArrayLength(info)), head);
        env->SetFloatArrayRegion(matrix, 0, 9, m);
    }
    return n;
}

}  // extern "C"

namespace {
// A scope's result as takeScopeData gives it: head {what, cells, the noise floor in hundredths of
// a stop, 1 if the picture's values (0 .. 1: Look), middle grey's level then in thousandths}; out:
// the histogram and its clipped, or the waveform, or the vectorscope
constexpr int kScopeHead = 5;
void PackScopes(const mlvcam::scope::Result& r, jint head[kScopeHead], std::vector<jint>& out) {
    head[0] = r.what, head[1] = jint(r.cells), head[2] = jint(std::lround(r.floor * 100));
    head[3] = r.developed ? 1 : 0, head[4] = jint(std::lround(r.greyLevel * 1000));
    if (!r.histogram.empty()) {
        out.assign(r.histogram.begin(), r.histogram.end());
        for (uint32_t c : r.clipped) out.push_back(jint(c));
    } else if (!r.waveform.empty()) {
        out.assign(r.waveform.begin(), r.waveform.end());
    } else if (!r.vector.empty()) {
        out.assign(r.vector.begin(), r.vector.end());
    }
}
}  // namespace

extern "C" {

// The latest scope, if newer than `seen`: the histogram (3 x kBins, then the clipped R, G, B), the
// waveform (kCols x kLevels: a column's levels, the bottom first; the parade, three of them) or
// the vectorscope (kVec x kVec, Cr's top row first) into `data`; info: {what, cells, the noise
// floor in hundredths of a stop under the clip (0: not known)}. Its number, or 0
JNIEXPORT jint JNICALL Java_org_mlvcam_app_Native_takeScopeData(JNIEnv* env, jclass, jint seen, jintArray data, jintArray info) {
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);
    if (!lk.owns_lock() || !gCamera) return 0;
    const jsize cap = env->GetArrayLength(data);
    jint head[kScopeHead] = {};
    static std::vector<jint> out;
    out.clear();
    const int n = gCamera->takeScopes(seen, [&](const mlvcam::scope::Result& r) { PackScopes(r, head, out); });
    if (!n) return 0;
    env->SetIntArrayRegion(info, 0, std::min<jsize>(kScopeHead, env->GetArrayLength(info)), head);
    if (!out.empty()) env->SetIntArrayRegion(data, 0, std::min(cap, jsize(out.size())), out.data());
    return n;
}

// The status as numbers (Native.kt names them). Never waits for a call in progress (opening the
// camera, a recording's last frames being written): then the last numbers again.
JNIEXPORT jdoubleArray JNICALL Java_org_mlvcam_app_Native_status(JNIEnv* env, jclass) {
    static std::vector<jdouble> last(37, 0.0);   // (as many as below: before the first, zeros)
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);
    if (lk.owns_lock()) {
        mlvcam::app::Status s;
        if (gCamera) {
            // (the rotation's and the scopes' latest: theirs don't wait for a call in progress, so
            // one made meanwhile was kept here alone)
            gCamera->setDeviceRotation(gRotation);
            gCamera->setScopes(gScopeWhat, gScopeAxis, gScopeReversed, gScopeGrey);
            s = gCamera->status();
        }
        last = {double(s.open), double(s.recording), double(s.rawWidth), double(s.rawHeight), double(s.bits),
                double(s.fps), s.measuredFps, double(s.iso), double(s.exposureNs),
                double(s.rec.captured), double(s.rec.dropped), double(s.rec.written), double(s.rec.withoutMeta),
                double(s.rec.bytes), double(s.rec.ringUsed), double(s.rec.ringSize), double(s.rec.stagingUsed),
                double(s.rec.stagingSize), s.rec.encodeMs, s.recordSeconds, double(s.stillsPending),
                double(s.sound ? s.soundChannels : 0), s.soundDb, double(s.soundOverruns),
                double(s.rec.soundSilence + s.rec.soundSkipped), double(s.rec.soundCorrections), double(s.rec.encoders),
                double(s.rec.failed), double(s.focusDiopters), double(s.afState), double(s.lensMoving), double(s.wbKelvin), s.level,
                double(s.saving), s.savingBytes, s.stillMs, double(s.aeState)};
        const std::string e = gCamera ? gCamera->takeError() : std::string();
        std::lock_guard<std::mutex> tl(gTextMutex);
        gLastStill = s.lastStill;
        if (!e.empty()) gCameraError = e;
    }
    jdoubleArray a = env->NewDoubleArray(jsize(last.size()));
    env->SetDoubleArrayRegion(a, 0, jsize(last.size()), last.data());
    return a;
}

// The last still written (as of the last status())
JNIEXPORT jstring JNICALL Java_org_mlvcam_app_Native_lastStill(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lk(gTextMutex);
    return JStr(env, gLastStill);
}

// The last error, once: of a call that returned false, else the camera's (as of the last status())
JNIEXPORT jstring JNICALL Java_org_mlvcam_app_Native_lastError(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lk(gTextMutex);
    std::string e;
    e.swap(gError.empty() ? gCameraError : gError);
    return JStr(env, e);
}

// --- playback: players by their ids (each player screen its own) ---

}  // extern "C"

namespace {
std::mutex gPlayerMutex;   // (the map's only: never held while a player opens, works or closes)
std::map<int, std::shared_ptr<mlvcam::app::Player>> gPlayers;
int gPlayerIds = 0;

std::shared_ptr<mlvcam::app::Player> PlayerOf(int id) {
    std::lock_guard<std::mutex> lk(gPlayerMutex);
    auto it = gPlayers.find(id);
    return it == gPlayers.end() ? nullptr : it->second;
}
}  // namespace

extern "C" {

// Opens a recording: its player's id (playerClose's), 0: failed (lastError())
// `opener` (org.mlvcam.app.FileOpener, a drive's: each file by name, to read) or null: by path
// (display: the screen's, play::Display's order: 0 sRGB as it is, 1 an sRGB screen, 2 P3, 3 HLG;
// greyStops: middle grey under the clip)
JNIEXPORT jint JNICALL Java_org_mlvcam_app_Native_playerOpen(JNIEnv* env, jclass, jstring path, jobject opener, jint display,
                                                            jfloat greyStops) {
    auto p = std::make_shared<mlvcam::app::Player>();
    p->setDisplay(mlvcam::play::Display(std::clamp(int(display), 0, 3)), greyStops);
    std::string err;
    std::function<int(const std::string&)> openFile;
    if (opener) {
        mlvcam::app::FileOpener o = Opener(env, opener);
        openFile = [o](const std::string& name) {
            const size_t slash = name.find_last_of('/');
            return o(slash == std::string::npos ? name : name.substr(slash + 1), nullptr);   // (by its name in the folder)
        };
    }
    if (!p->open(Str(env, path), &err, openFile)) return Fail(err);   // (the file scanned: no lock held)
    std::lock_guard<std::mutex> lk(gPlayerMutex);
    gPlayerIds = gPlayerIds % 1'000'000'000 + 1;
    gPlayers[gPlayerIds] = std::move(p);
    return gPlayerIds;
}

}  // extern "C"

namespace {
// A thumbnail: the picture made as the player's for `display` (1 sRGB, 2 Display P3, 3 HDR (HLG),
// as stillRender's), middle grey `greyStops` under the clip, down to its longer side at most
// `maxSide` (each pixel its box's mean); after `head` ints in `out`, as the bitmap's memory holds
// them (RGBA8888, or RGBA1010102 for P3 and HLG; R lowest)
void ThumbPixels(const uint16_t* raw, int width, int height, mlvcam::play::Look l, int maxSide, int display, float greyStops,
                 size_t head, std::vector<jint>& out, int* outWidth, int* outHeight) {
    const mlvcam::play::Display d = display == 3 ? mlvcam::play::Display::Hlg
                                    : display == 2 ? mlvcam::play::Display::P3 : mlvcam::play::Display::Sdr;
    mlvcam::play::setDisplay(l, d, greyStops);
    int pw = 0, ph = 0;
    mlvcam::play::pictureSize(l, width, height, &pw, &ph);
    std::vector<uint32_t> pic(size_t(pw) * ph);
    mlvcam::play::renderHalf(raw, width, height, l, pic.data(), pw);
    const int k = std::max(1, (std::max(pw, ph) + maxSide - 1) / std::max(1, maxSide));
    const int tw = std::max(1, pw / k), th = std::max(1, ph / k);
    const bool ten = mlvcam::play::tenBits(d);
    const int shift = ten ? 10 : 8;
    const uint32_t mask = ten ? 0x3FFu : 0xFFu;
    const uint32_t alpha = ten ? 3u << 30 : 0xFFu << 24;
    out.assign(head + size_t(tw) * th, 0);
    const uint32_t n = uint32_t(k * k);
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x) {
            uint32_t r = 0, g = 0, b = 0;
            for (int j = 0; j < k; ++j) {
                const uint32_t* row = pic.data() + size_t(y * k + j) * pw + size_t(x) * k;
                for (int i = 0; i < k; ++i) {
                    r += row[i] & mask;
                    g += (row[i] >> shift) & mask;
                    b += (row[i] >> 2 * shift) & mask;
                }
            }
            r = (r + n / 2) / n, g = (g + n / 2) / n, b = (b + n / 2) / n;
            out[head + size_t(y) * tw + x] = jint(alpha | r | (g << shift) | (b << 2 * shift));
        }
    *outWidth = tw;
    *outHeight = th;
}
}  // namespace

extern "C" {

// A recording's first frame, small (its longer side at most `maxSide`), made for the screen
// (`display`, middle grey `greyStops`: as ThumbPixels), and what it is, for the file browser:
// {width, height, frames, fps x 1000, sound, raw width, raw height, codec (0 uncompressed, 1
// LJ92, 2 LJ92 lossy), MLV version x 10 (MLVI's "v2.1": 21)} then width x height pixels, as the
// bitmap's memory holds them (ThumbPixels'); null: lastError(). Any thread; no player's state.
JNIEXPORT jintArray JNICALL Java_org_mlvcam_app_Native_mlvThumb(JNIEnv* env, jclass, jstring path, jobject opener, jint maxSide,
                                                                jint display, jfloat greyStops) {
    mlvcam::Reader reader;
    std::string err;
    bool ok;
    if (opener) {
        mlvcam::app::FileOpener o = Opener(env, opener);
        ok = reader.open(Str(env, path), [o](const std::string& name) {
            const size_t slash = name.find_last_of('/');
            return o(slash == std::string::npos ? name : name.substr(slash + 1), nullptr);
        }, &err, false);
    } else {
        ok = reader.open(Str(env, path), &err, false);
    }
    if (!ok) { Fail(err); return nullptr; }
    if (reader.frames().empty()) { Fail("no frames"); return nullptr; }
    const auto& rawi = reader.rawi();
    const auto& mlvi = reader.mlvi();
    const int w = rawi.xRes, h = rawi.yRes, bits = rawi.raw_info.bits_per_pixel;
    std::vector<uint16_t> raw;
    if (!reader.readFrame(0, raw, &err)) { Fail(err); return nullptr; }
    const mlvcam::play::Look l = mlvcam::play::makeLook(reader.camera(), reader.frameMeta(0), w, h, bits);
    const int head = 9;
    std::vector<jint> out;
    int tw = 0, th = 0;
    ThumbPixels(raw.data(), w, h, l, maxSide, display, greyStops, head, out, &tw, &th);
    // (MLVI's version, "vM.N": M * 10 + N; 0 unknown)
    const char* vs = reinterpret_cast<const char*>(mlvi.versionString);
    const int version = vs[0] == 'v' && vs[1] >= '0' && vs[1] <= '9' && vs[2] == '.' && vs[3] >= '0' && vs[3] <= '9'
                            ? (vs[1] - '0') * 10 + (vs[3] - '0') : 0;
    const double fps = mlvi.sourceFpsDenom ? double(mlvi.sourceFpsNom) / mlvi.sourceFpsDenom : 0;
    const int codec = (mlvi.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92) ? (reader.curve().empty() ? 1 : 2) : 0;
    const jint hv[head] = {tw, th, jint(reader.frames().size()), jint(fps * 1000 + 0.5),
                           jint(reader.hasWavi() && !reader.audio().empty()), w, h, codec, version};
    std::copy(hv, hv + head, out.begin());
    jintArray a = env->NewIntArray(jsize(out.size()));
    env->SetIntArrayRegion(a, 0, jsize(out.size()), out.data());
    return a;
}

// MLVCam's own still (a DNG it wrote), read for the player's renderer: {width, height} of its
// picture at full size, upright, and its id (null: not one of ours, or unreadable: Android's
// decoder then). Kept by its id (each player screen its own) for stillRender, or stillClose.
// `opener`: a drive's (the file by its name in the folder).
}  // extern "C"

namespace {
struct OpenStill {
    std::shared_ptr<const mlvcam::dng::RawStill> still;   // (shared: a render on while it's closed)
    mlvcam::play::Look look;
};
std::mutex gStillMutex;
std::map<int, OpenStill> gStills;
int gStillId = 0;

OpenStill FindStill(int id) {
    std::lock_guard<std::mutex> lk(gStillMutex);
    auto it = gStills.find(id);
    return it == gStills.end() ? OpenStill{} : it->second;
}

// Our DNG (by path, or a drive's by its name through `opener`) read into `s`; false: not one of
// ours, or unreadable (`err`)
bool ReadStillFile(JNIEnv* env, jstring path, jobject opener, mlvcam::dng::RawStill& s, std::string* err) {
    const std::string p = Str(env, path);
    int fd;
    if (opener) {
        const size_t slash = p.find_last_of('/');
        fd = Opener(env, opener)(slash == std::string::npos ? p : p.substr(slash + 1), err);
    } else {
        fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) *err = std::string("can't open ") + p + ": " + std::strerror(errno);
    }
    if (fd < 0) return false;
    std::vector<uint8_t> file;
    struct stat st{};
    if (::fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < (int64_t(1) << 31)) {
        file.resize(size_t(st.st_size));
        size_t done = 0;
        while (done < file.size()) {
            const ssize_t n = ::pread(fd, file.data() + done, file.size() - done, off_t(done));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            done += size_t(n);
        }
        file.resize(done);
    }
    ::close(fd);
    return mlvcam::dng::readStill(file.data(), file.size(), s, err);
}

OpenStill TakeStill(int id) {
    std::lock_guard<std::mutex> lk(gStillMutex);
    OpenStill s;
    auto it = gStills.find(id);
    if (it == gStills.end()) return s;
    s = std::move(it->second);
    gStills.erase(it);
    return s;
}
}  // namespace

extern "C" {

JNIEXPORT jintArray JNICALL Java_org_mlvcam_app_Native_stillOpen(JNIEnv* env, jclass, jstring path, jobject opener) {
    std::string err;
    auto s = std::make_unique<mlvcam::dng::RawStill>();
    if (!ReadStillFile(env, path, opener, *s, &err)) { Fail(err); return nullptr; }
    mlvcam::play::Look l = mlvcam::play::makeLook(s->camera, &s->frame, s->width, s->height, s->bits);
    l.rotation = s->rotation;
    int w = 0, h = 0;
    mlvcam::play::fullPictureSize(l, s->width, s->height, &w, &h);
    int id;
    {
        std::lock_guard<std::mutex> lk(gStillMutex);
        id = gStillId = gStillId % 1'000'000'000 + 1;
        gStills[id] = {std::move(s), std::move(l)};
    }
    const jint v[3] = {w, h, id};
    jintArray a = env->NewIntArray(3);
    env->SetIntArrayRegion(a, 0, 3, v);
    return a;
}

// Our still, small, for the file browser, as mlvThumb's (made for the screen, `display` and
// `greyStops`): {width, height, the picture's width and height at full size, upright} then width x
// height pixels; null: not one of ours (Android's decoder then), or unreadable
JNIEXPORT jintArray JNICALL Java_org_mlvcam_app_Native_stillThumb(JNIEnv* env, jclass, jstring path, jobject opener, jint maxSide,
                                                                  jint display, jfloat greyStops) {
    std::string err;
    mlvcam::dng::RawStill s;
    if (!ReadStillFile(env, path, opener, s, &err)) { Fail(err); return nullptr; }
    mlvcam::play::Look l = mlvcam::play::makeLook(s.camera, &s.frame, s.width, s.height, s.bits);
    l.rotation = s.rotation;
    int w = 0, h = 0;
    mlvcam::play::fullPictureSize(l, s.width, s.height, &w, &h);
    const int head = 4;
    std::vector<jint> out;
    int tw = 0, th = 0;
    ThumbPixels(s.raw.data(), s.width, s.height, l, maxSide, display, greyStops, head, out, &tw, &th);
    out[0] = tw, out[1] = th, out[2] = w, out[3] = h;
    jintArray a = env->NewIntArray(jsize(out.size()));
    env->SetIntArrayRegion(a, 0, jsize(out.size()), out.data());
    return a;
}

// The screen a still is made for, as playerOpen's `display`: 1 sRGB (ARGB_8888), 2 Display P3, 3
// HDR (HLG) (both RGBA_1010102)
static mlvcam::play::Display StillDisplay(int display) {
    return display == 3 ? mlvcam::play::Display::Hlg : display == 2 ? mlvcam::play::Display::P3 : mlvcam::play::Display::Sdr;
}

// A still stillOpen read, let go
JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_stillClose(JNIEnv*, jclass, jint id) { TakeStill(id); }

}  // extern "C"

namespace {

// The grade from Java's 16 floats: the wheels' lift, gamma's power, gain, offset, each R, G, B;
// then the tones: blacks, whites, shadows, highlights, -1 .. 1 (null or short: none)
mlvcam::color::Grade GradeOf(JNIEnv* env, jfloatArray a) {
    mlvcam::color::Grade g;
    if (!a || env->GetArrayLength(a) < 16) return g;
    float v[16];
    env->GetFloatArrayRegion(a, 0, 16, v);
    for (int c = 0; c < 3; ++c) {
        g.lift[c] = std::clamp(v[c], -1.0f, 1.0f);
        g.power[c] = std::clamp(v[3 + c], 0.1f, 10.0f);
        g.gain[c] = std::clamp(v[6 + c], 0.0f, 8.0f);
        g.offset[c] = std::clamp(v[9 + c], -1.0f, 1.0f);
    }
    // (a NaN to none)
    auto tone = [](float t) { return std::isfinite(t) ? std::clamp(t, -1.0f, 1.0f) : 0.0f; };
    g.blacks = tone(v[12]), g.whites = tone(v[13]), g.shadows = tone(v[14]), g.highlights = tone(v[15]);
    return g;
}

}  // namespace

extern "C" {

// The still's scopes (its raw data, as a clip's): `what` (scope's), middle grey `greyStops` under
// the clip; `look`: the picture's values with the look (as stillRender's for `display`), else the
// raw's. Into `data` and `info` as playerTakeScopes; false: no still
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_stillScopes(JNIEnv* env, jclass, jint id, jint what, jint display, jfloat greyStops, jboolean look,
                                                                  jfloat exposure, jfloat contrast, jfloat saturation, jfloat vibrance,
                                                                  jfloatArray grade, jintArray data, jintArray info) {
    OpenStill o = FindStill(id);
    if (!o.still) return JNI_FALSE;
    const mlvcam::dng::RawStill* s = o.still.get();
    mlvcam::play::Adjust a;
    a.exposure = exposure, a.contrast = contrast, a.saturation = saturation, a.vibrance = vibrance;
    a.grade = GradeOf(env, grade);
    auto r = mlvcam::app::RawScopes(s->raw.data(), s->width, s->height, o.look, &s->frame, s->rotation, what, greyStops, look ? &a : nullptr,
                                    StillDisplay(display));
    if (!r) return JNI_FALSE;
    jint head[kScopeHead] = {};
    std::vector<jint> out;
    PackScopes(*r, head, out);
    env->SetIntArrayRegion(info, 0, std::min<jsize>(kScopeHead, env->GetArrayLength(info)), head);
    if (!out.empty()) env->SetIntArrayRegion(data, 0, std::min(env->GetArrayLength(data), jsize(out.size())), out.data());
    return JNI_TRUE;
}

// The still stillOpen read (its id), made into `bitmap` (its size; ARGB_8888 for sRGB, RGBA_1010102
// for P3 and HLG), on four threads, as the player's frames for that screen (`display`): middle grey
// `greyStops` under the clip, and a look over the data (exposure in stops; contrast, saturation 1
// and vibrance 0: none). Kept for another, till stillClose.
JNIEXPORT jboolean JNICALL Java_org_mlvcam_app_Native_stillRender(JNIEnv* env, jclass, jint id, jobject bitmap, jint display, jfloat greyStops,
                                                                  jfloat exposure, jfloat contrast, jfloat saturation, jfloat vibrance,
                                                                  jfloatArray grade) {
    OpenStill o = FindStill(id);
    if (!o.still) return Fail("no still read");
    const mlvcam::dng::RawStill* s = o.still.get();
    mlvcam::play::Look look = o.look;
    mlvcam::play::Adjust a;
    a.exposure = exposure, a.contrast = contrast, a.saturation = saturation, a.vibrance = vibrance;
    a.grade = GradeOf(env, grade);
    const mlvcam::play::Display d = StillDisplay(display);
    mlvcam::play::setDisplay(look, d, greyStops, a);
    int w = 0, h = 0;
    mlvcam::play::fullPictureSize(look, s->width, s->height, &w, &h);
    AndroidBitmapInfo info{};
    const int32_t format = mlvcam::play::tenBits(d) ? ANDROID_BITMAP_FORMAT_RGBA_1010102 : ANDROID_BITMAP_FORMAT_RGBA_8888;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS || info.format != format ||
        int(info.width) != w || int(info.height) != h || info.stride % 4)
        return Fail("not a bitmap for this still");
    void* pixels = nullptr;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS || !pixels) return Fail("can't lock the bitmap");
    auto* out = static_cast<uint32_t*>(pixels);
    const int stride = int(info.stride / 4);
    constexpr int kParts = 4;
    const int rows = (s->height / kParts + 15) / 16 * 16;   // (whole bands each)
    std::vector<std::thread> parts;
    for (int k = 1; k < kParts; ++k)
        parts.emplace_back([&, k] {
            mlvcam::play::renderFull(s->raw.data(), s->width, s->height, look, out, stride, k * rows,
                                     k + 1 < kParts ? (k + 1) * rows : -1);
        });
    mlvcam::play::renderFull(s->raw.data(), s->width, s->height, look, out, stride, 0, rows);
    for (auto& t : parts) t.join();
    AndroidBitmap_unlockPixels(env, bitmap);
    return JNI_TRUE;
}

// --- a file's information, for the player's info panel: lines "#Section" and "label\tvalue" ---

}  // extern "C" (the helpers C++'s: they return strings)

namespace {

std::string Fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string Fmt(const char* f, ...) {
    char b[256];
    va_list a;
    va_start(a, f);
    std::vsnprintf(b, sizeof b, f, a);
    va_end(a);
    return b;
}

std::string Exposure(double seconds) {
    if (seconds <= 0) return "";
    if (seconds < 1) return Fmt("1/%.0f s (%.2f ms)", 1 / seconds, seconds * 1000);
    return Fmt("%.1f s", seconds);
}

std::string Focus(float diopters) { return diopters > 0 ? Fmt("%.2f m (%.2f dpt)", 1 / diopters, diopters) : "infinity"; }

// the camera's record and a frame's (MLVCam's PCAM / PFRM, or a still's tags)
void PhoneLines(std::string& o, const mlvcam::PhoneCamera& c, const mlvcam::PhoneFrame* f, bool clip) {
    auto line = [&](const std::string& k, const std::string& v) { if (!v.empty()) o += k + "\t" + v + "\n"; };
    if (clip) {
        o += "#Camera\n";
        line("Phone", (c.manufacturer + " " + c.model));
        line("Camera", c.cameraId);
        line("Facing", c.lensFacing == 0 ? "back" : c.lensFacing == 1 ? "front" : "external");   // (PCAM's: 0 back, 1 front)
        line("Lens", (c.focalLength > 0 ? Fmt("%.2f mm", c.focalLength) : "") + (c.aperture > 0 ? Fmt(" f/%.2f", c.aperture) : ""));
        if (c.sensorSize[0] > 0) line("Sensor", Fmt("%.2f × %.2f mm", c.sensorSize[0], c.sensorSize[1]));
        line("Active array", Fmt("%lld × %lld", (long long)c.activeArray[2] - c.activeArray[0],   // (a file's: past an int)
                                 (long long)c.activeArray[3] - c.activeArray[1]));
        line("Recorded area", Fmt("%d, %d to %d, %d", c.recordedArea[0], c.recordedArea[1], c.recordedArea[2], c.recordedArea[3]));
        if (c.binX > 1 || c.binY > 1) line("Binning", Fmt("%d × %d", c.binX, c.binY));
        line("Sensor turned", Fmt("%d°", c.sensorOrientation));
        line("Software", c.software);
    }
    o += "#Colour\n";
    line("Illuminants", Fmt("%d", c.illuminant1) + ((c.flags & mlvcam::PhoneCamera::kIlluminant2) ? Fmt(", %d", c.illuminant2) : ""));
    line("Matrices", std::string("colour") + ((c.flags & mlvcam::PhoneCamera::kForward) ? ", forward" : "") +
                         ((c.flags & mlvcam::PhoneCamera::kCalibration) ? ", calibration" : ""));
    if (!f) return;
    const double n[3] = {f->asShotNeutral[0].value(), f->asShotNeutral[1].value(), f->asShotNeutral[2].value()};
    line("As-shot neutral", Fmt("%.3f  %.3f  %.3f", n[0], n[1], n[2]));
    if (n[0] > 0 && n[2] > 0) line("White balance", Fmt("≈ %.0f K", mlvcam::color::kelvinOf(c, n)));
    line("Black", Fmt("%.1f  %.1f  %.1f  %.1f", f->black[0], f->black[1], f->black[2], f->black[3]));
    line("White", Fmt("%.0f", f->white));
    line("Shading map", (f->flags & mlvcam::PhoneFrame::kShading) ? Fmt("%d × %d", f->mapWidth, f->mapHeight) : "none");
    if (f->flags & mlvcam::PhoneFrame::kNoise) line("Noise profile", "yes");
    if (clip) {
        o += "#First frame\n";
        if (f->iso > 0) line("ISO", Fmt("%d", f->iso));
        line("Shutter", Exposure(f->exposureTime / 1e9));
        if (f->frameDuration > 0) line("Frame time", Fmt("%.2f ms", f->frameDuration / 1e6));
        line("Focus", Focus(f->focusDistance));
        if (f->focalLength > 0) line("Focal length", Fmt("%.2f mm", f->focalLength));
        line("Held", Fmt("%d°", f->orientation));
    }
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL Java_org_mlvcam_app_Native_fileInfo(JNIEnv* env, jclass, jstring path, jobject opener) {
    const std::string p = Str(env, path);
    std::string err, o;
    auto line = [&](const std::string& k, const std::string& v) { if (!v.empty()) o += k + "\t" + v + "\n"; };
    std::string upper = p;
    for (auto& ch : upper) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    const bool dng = upper.size() > 4 && upper.compare(upper.size() - 4, 4, ".DNG") == 0;
    if (!dng) {
        mlvcam::Reader r;
        bool ok;
        if (opener) {
            mlvcam::app::FileOpener op = Opener(env, opener);
            ok = r.open(p, [op](const std::string& name) {
                const size_t slash = name.find_last_of('/');
                return op(slash == std::string::npos ? name : name.substr(slash + 1), nullptr);
            }, &err, false);
        } else {
            ok = r.open(p, &err, false);
        }
        if (!ok) return JStr(env, "#Error\nCan't read\t" + err + "\n");
        const auto& m = r.mlvi();
        const auto& ri = r.rawi();
        const double fps = m.sourceFpsDenom ? double(m.sourceFpsNom) / m.sourceFpsDenom : 0;
        const size_t frames = r.frames().size();
        o += "#Recording\n";
        line("Format", "MLV " + std::string(reinterpret_cast<const char*>(m.versionString), strnlen(reinterpret_cast<const char*>(m.versionString), 8)));
        line("Files", Fmt("%zu", r.fileCount()) + (r.fileCount() > 1 ? Fmt(" (.MLV, .M00 to .M%02zu)", r.fileCount() - 2) : " (.MLV)"));
        line("Written by", r.vers());
        std::string flags;
        if (m.fileFlags & MLV_FILE_FLAG_DROPPED_FRAMES) flags += "frames dropped; ";
        if (m.fileFlags & MLV_FILE_FLAG_STOPPED_BY_ERROR) flags += "stopped by an error; ";
        if (m.fileFlags & MLV_FILE_FLAG_OUT_OF_ORDER) flags += "out of order; ";
        line("Flags", flags.empty() ? "none" : flags.substr(0, flags.size() - 2));
        o += "#Video\n";
        line("Size", Fmt("%d × %d", ri.xRes, ri.yRes));
        // (the values' precision: the white level's; RAWI's for LJ92 is the container's, 14 or 16)
        int valueBits = 0;
        while (valueBits < 16 && (1 << valueBits) <= ri.raw_info.white_level) ++valueBits;
        line("Bits", valueBits && valueBits != ri.raw_info.bits_per_pixel
                         ? Fmt("%d (RAWI: %d, as Magic Lantern writes LJ92)", valueBits, ri.raw_info.bits_per_pixel)
                         : Fmt("%d", ri.raw_info.bits_per_pixel));
        line("Codec", (m.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92) ? (r.curve().empty() ? "LJ92 lossless" : "LJ92 lossy (CURV)") : "uncompressed");
        line("Frames", Fmt("%zu", frames));
        line("Rate", Fmt("%.3f fps (%u/%u)", fps, m.sourceFpsNom, m.sourceFpsDenom));
        if (fps > 0) line("Length", Fmt("%.2f s", frames / fps));
        line("Black, white", Fmt("%d, %d", ri.raw_info.black_level, ri.raw_info.white_level));
        size_t without = 0;
        for (const auto& fr : r.frames()) without += r.frameMeta(fr.number) == nullptr;
        if (r.hasCamera()) line("Frames' metadata", without ? Fmt("%zu of %zu without", without, frames) : "every frame");
        if (r.hasLevel()) {
            // (pitch as above or below the horizon)
            const mlv_elvl_hdr_t& l = r.firstLevel();
            const int pitch = int(l.pitch % 36000 > 18000 ? l.pitch % 36000 - 36000 : l.pitch % 36000);
            line("Level", Fmt("roll %.2f°, pitch %.2f° (the first frame's)", l.roll % 36000 / 100.0, pitch / 100.0));
        }
        if (r.hasCamera())
            line("Metadata blocks", Fmt("%d", r.metaDebgBlocks() + r.metaNativeBlocks()) +
                                         (r.metaNativeBlocks() ? " native (PCAM, PFRM)" : " in DEBG"));
        o += "#Sound\n";
        if (r.hasWavi() && !r.audio().empty()) {
            const auto& w = r.wavi();
            line("Format", Fmt("%u Hz, %d bits, %s", w.samplingRate, w.bitsPerSample, w.channels == 1 ? "mono" : w.channels == 2 ? "stereo" : "channels"));
            uint64_t bytes = 0;
            for (const auto& a : r.audio()) bytes += a.size;
            line("Blocks", Fmt("%zu", r.audio().size()));
            if (w.bytesPerSecond) line("Length", Fmt("≈ %.2f s", double(bytes) / w.bytesPerSecond));
        } else {
            line("Sound", "none");
        }
        if (r.hasCamera()) PhoneLines(o, r.camera(), r.frameMetaNearest(r.frames().empty() ? 0 : r.frames()[0].number), true);
        o += "#Blocks\n";
        for (const auto& b : r.blockCounts()) line(b.type, Fmt("%u", b.count));
    } else {
        int fd;
        if (opener) {
            const size_t slash = p.find_last_of('/');
            fd = Opener(env, opener)(slash == std::string::npos ? p : p.substr(slash + 1), &err);
        } else {
            fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
        }
        std::vector<uint8_t> file;
        struct stat st{};
        if (fd >= 0 && ::fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < (int64_t(1) << 31)) {
            file.resize(size_t(st.st_size));
            size_t done = 0;
            while (done < file.size()) {
                const ssize_t n = ::pread(fd, file.data() + done, file.size() - done, off_t(done));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                done += size_t(n);
            }
            file.resize(done);
        }
        if (fd >= 0) ::close(fd);
        mlvcam::dng::RawStill s;
        if (!mlvcam::dng::readStill(file.data(), file.size(), s, &err, false))
            return JStr(env, "#Still\nRead by\tAndroid's decoder (" + err + ")\n");
        o += "#Still\n";
        line("Format", "DNG");
        line("Size", Fmt("%d × %d", s.fileWidth, s.fileHeight));
        line("Bits", Fmt("%d", s.bits));
        line("CFA", s.pattern + (s.pattern != "RGGB" ? Fmt(" (shown from its first red: %d × %d)", s.width, s.height) : ""));
        line("Compression", s.compression == 7 ? "lossless JPEG (LJ92)" : "none");
        line("Turned", Fmt("%d°", s.rotation));
        line("Taken", s.dateTime);
        line("Camera", s.make + " " + s.model);
        line("Software", s.software);
        o += "#Exposure\n";
        if (s.iso > 0) line("ISO", Fmt("%d", s.iso));
        line("Shutter", Exposure(s.exposureTime));
        if (s.fNumber > 0) line("Aperture", Fmt("f/%.2f", s.fNumber));
        if (s.focalLength > 0) line("Focal length", Fmt("%.2f mm", s.focalLength));
        PhoneLines(o, s.camera, &s.frame, false);
    }
    return JStr(env, o);
}

// Closes player `id` (its threads ended here, the map's lock let go)
JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerClose(JNIEnv*, jclass, jint id) {
    std::shared_ptr<mlvcam::app::Player> p;
    {
        std::lock_guard<std::mutex> lk(gPlayerMutex);
        auto it = gPlayers.find(id);
        if (it == gPlayers.end()) return;
        p = std::move(it->second);
        gPlayers.erase(it);
    }
}

// {width, height, bits, frames, pictureWidth, pictureHeight, fps, sound}; codec and camera: playerText()
JNIEXPORT jdoubleArray JNICALL Java_org_mlvcam_app_Native_playerInfo(JNIEnv* env, jclass, jint id) {
    mlvcam::app::Player::Info i;
    if (auto p = PlayerOf(id)) i = p->info();
    const jdouble v[8] = {double(i.width), double(i.height), double(i.bits), double(i.frames), double(i.pictureWidth),
                          double(i.pictureHeight), i.fps, double(i.sound)};
    jdoubleArray a = env->NewDoubleArray(8);
    env->SetDoubleArrayRegion(a, 0, 8, v);
    return a;
}

JNIEXPORT jstring JNICALL Java_org_mlvcam_app_Native_playerText(JNIEnv* env, jclass, jint id) {
    const auto p = PlayerOf(id);
    const std::string t = p ? p->info().codec + "\n" + p->info().camera + "\n" + p->info().version : "";
    return JStr(env, t);
}

JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerSurface(JNIEnv* env, jclass, jint id, jobject surface) {
    if (auto p = PlayerOf(id)) p->setWindow(surface ? ANativeWindow_fromSurface(env, surface) : nullptr);
}

JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerPlay(JNIEnv*, jclass, jint id, jboolean on) {
    if (auto p = PlayerOf(id)) p->play(on);
}

JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerSeek(JNIEnv*, jclass, jint id, jint frame) {
    if (auto p = PlayerOf(id)) p->seek(frame);
}

JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerStep(JNIEnv*, jclass, jint id, jint delta) {
    if (auto p = PlayerOf(id)) p->step(delta);
}

// {channels (0: no sound), dB left, dB right}: the sound's peaks since the last call (the meter's)
JNIEXPORT jdoubleArray JNICALL Java_org_mlvcam_app_Native_soundMeter(JNIEnv* env, jclass) {
    double db[2] = {-99, -99};
    int channels = 0;
    {
        std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);   // (never waits on the camera)
        if (lk.owns_lock() && gCamera) channels = gCamera->soundMeter(db);
    }
    if (channels == 1) db[1] = db[0];
    const jdouble v[3] = {double(channels), db[0], db[1]};
    jdoubleArray a = env->NewDoubleArray(3);
    env->SetDoubleArrayRegion(a, 0, 3, v);
    return a;
}

// {frame shown, playing, frames shown a second, ms a frame's decoding, shown at full size}
JNIEXPORT jdoubleArray JNICALL Java_org_mlvcam_app_Native_playerStatus(JNIEnv* env, jclass, jint id) {
    mlvcam::app::Player::Status s;
    if (auto p = PlayerOf(id)) s = p->status();
    const jdouble v[5] = {double(s.frame), double(s.playing), s.shownFps, s.decodeMs, double(s.full)};
    jdoubleArray a = env->NewDoubleArray(5);
    env->SetDoubleArrayRegion(a, 0, 5, v);
    return a;
}

// The scopes the player makes of its frames (scope::What, or'ed; 0: none) and middle grey
JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerScopes(JNIEnv*, jclass, jint id, jint what, jfloat grey, jboolean look) {
    if (auto p = PlayerOf(id)) p->setScopes(what, grey, look);
}

// The shown frame's scopes, as takeScopeData's; their number, or 0
JNIEXPORT jint JNICALL Java_org_mlvcam_app_Native_playerTakeScopes(JNIEnv* env, jclass, jint id, jint seen, jintArray data, jintArray info) {
    auto p = PlayerOf(id);
    if (!p) return 0;
    const jsize cap = env->GetArrayLength(data);
    jint head[kScopeHead] = {};
    std::vector<jint> out;
    const int n = p->takeScopes(seen, [&](const mlvcam::scope::Result& r) { PackScopes(r, head, out); });
    if (!n) return 0;
    env->SetIntArrayRegion(info, 0, std::min<jsize>(kScopeHead, env->GetArrayLength(info)), head);
    if (!out.empty()) env->SetIntArrayRegion(data, 0, std::min(cap, jsize(out.size())), out.data());
    return n;
}

// The sound's volume (a gain: 1 as recorded, above 1 a boost) and mute
// A look over the data: exposure (stops), contrast, saturation (1: none), vibrance (0: none); the
// wheels' grade (GradeOf's 12 floats; null: none)
JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerLook(JNIEnv* env, jclass, jint id, jfloat exposure, jfloat contrast, jfloat saturation,
                                                            jfloat vibrance, jfloatArray grade) {
    mlvcam::play::Adjust a;
    a.exposure = exposure, a.contrast = contrast, a.saturation = saturation, a.vibrance = vibrance;
    a.grade = GradeOf(env, grade);
    if (auto p = PlayerOf(id)) p->setLook(a);
}

JNIEXPORT void JNICALL Java_org_mlvcam_app_Native_playerVolume(JNIEnv*, jclass, jint id, jfloat gain, jboolean muted) {
    if (auto p = PlayerOf(id)) p->setVolume(gain, muted);
}

// The sound's peaks since the last call, after the volume: {channels (0: none), dBFS left, dBFS
// right, left clipped (1), right clipped}
JNIEXPORT jdoubleArray JNICALL Java_org_mlvcam_app_Native_playerPeaks(JNIEnv* env, jclass, jint id) {
    double db[2] = {-100, -100};
    bool clipped[2] = {false, false};
    const int channels = [&] { auto p = PlayerOf(id); return p ? p->peaks(db, clipped) : 0; }();
    const jdouble v[5] = {double(channels), db[0], db[1], clipped[0] ? 1.0 : 0.0, clipped[1] ? 1.0 : 0.0};
    jdoubleArray a = env->NewDoubleArray(5);
    env->SetDoubleArrayRegion(a, 0, 5, v);
    return a;
}

}  // extern "C"
