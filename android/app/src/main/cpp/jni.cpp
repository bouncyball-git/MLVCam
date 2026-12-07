// The app's native calls (org.mlvrec.app.Native): one camera at a time.
//
// SPDX-License-Identifier: GPL-2.0-or-later
#include "camera.h"

#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <atomic>
#include <memory>
#include <vector>
#include <mutex>

using mlvrec::app::Camera;

namespace {

std::mutex gMutex;   // the camera's calls, one at a time
std::unique_ptr<Camera> gCamera;
std::mutex gTextMutex;   // the texts below
std::string gError, gCameraError, gLastStill;
std::atomic<int> gRotation{0};
mlvrec::app::Exposure gExposure;   // (under gMutex)
bool gSound = false;                // (under gMutex)

JavaVM* gVm = nullptr;

// A FileOpener calling `opener` (org.mlvrec.app.FileOpener: open(name) -> a detached descriptor or
// -1), from any thread (attached for the call, as the recorder's writer thread isn't)
mlvrec::app::FileOpener Opener(JNIEnv* env, jobject opener) {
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
        jstring n = e->NewStringUTF(name.c_str());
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

std::string Str(JNIEnv* env, jstring s) {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out(c ? c : "");
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

jboolean Fail(const std::string& e) {
    std::lock_guard<std::mutex> lk(gTextMutex);
    gError = e;
    return JNI_FALSE;
}

}  // namespace

extern "C" {

// Opens camera `id` and starts its RAW16 stream and preview (on `surface`). False: lastError().
JNIEXPORT jboolean JNICALL Java_org_mlvrec_app_Native_open(JNIEnv* env, jclass, jstring id, jstring physicalId, jstring make, jstring model, jint fps,
                                                           jint rawWidth, jint rawHeight, jobject surface) {
    std::lock_guard<std::mutex> lk(gMutex);
    gCamera.reset();
    auto cam = std::make_unique<Camera>();
    std::string err;
    if (!cam->open(Str(env, id), Str(env, physicalId), Str(env, make), Str(env, model), fps, rawWidth, rawHeight, &err)) return Fail(err);
    ANativeWindow* window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    cam->setDeviceRotation(gRotation);
    cam->setExposure(gExposure, nullptr);   // (kept: applied as the preview starts)
    if (!cam->startPreview(window, &err)) return Fail(err);
    if (gSound && !cam->setSound(true, &err)) Fail(err);   // (the camera works without)
    gCamera = std::move(cam);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_org_mlvrec_app_Native_close(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(gMutex);
    gCamera.reset();
}

// {width, height} of the RAW16 stream (zeros: none open)
JNIEXPORT jintArray JNICALL Java_org_mlvrec_app_Native_rawSize(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lk(gMutex);
    const jint v[2] = {gCamera ? gCamera->rawWidth() : 0, gCamera ? gCamera->rawHeight() : 0};
    jintArray a = env->NewIntArray(2);
    env->SetIntArrayRegion(a, 0, 2, v);
    return a;
}

JNIEXPORT jboolean JNICALL Java_org_mlvrec_app_Native_startRecording(JNIEnv* env, jclass, jstring path, jint cropWidth,
                                                                     jint cropHeight, jint bin, jint codec, jboolean nativeMeta,
                                                                     jint ringMb, jlong splitBytes, jobject opener) {
    std::lock_guard<std::mutex> lk(gMutex);
    if (!gCamera) return Fail("no camera open");
    mlvrec::app::RecordOptions o;
    o.cropWidth = cropWidth;
    o.cropHeight = cropHeight;
    o.bin = bin;
    o.codec = codec;
    o.nativeMeta = nativeMeta;
    o.ringBytes = size_t(std::max(64, int(ringMb))) << 20;
    o.splitBytes = uint64_t(std::max<jlong>(0, splitBytes));
    o.open = Opener(env, opener);
    std::string err;
    return gCamera->startRecording(Str(env, path), o, &err) ? JNI_TRUE : Fail(err);
}

// {width, height, x, y, bin} of a recording of these crop and binning (zeros: no camera open)
JNIEXPORT jintArray JNICALL Java_org_mlvrec_app_Native_recordArea(JNIEnv* env, jclass, jint cropWidth, jint cropHeight, jint bin) {
    mlvrec::app::Camera::Area a;
    a.bin = 0;
    {
        std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);
        if (lk.owns_lock() && gCamera) a = gCamera->recordArea(cropWidth, cropHeight, bin);
    }
    const jint v[5] = {a.outWidth, a.outHeight, a.x, a.y, a.bin};
    jintArray r = env->NewIntArray(5);
    env->SetIntArrayRegion(r, 0, 5, v);
    return r;
}

// Stops the recording: its last frames written, its files closed (a while), the camera free
// meanwhile (stills, the status, even another recording's start)
JNIEXPORT jboolean JNICALL Java_org_mlvrec_app_Native_stopRecording(JNIEnv*, jclass) {
    std::unique_ptr<mlvrec::Recorder> rec;
    {
        std::lock_guard<std::mutex> lk(gMutex);
        if (gCamera) rec = gCamera->detachRecorder();
    }
    if (!rec) return Fail("not recording");
    std::string err;
    const bool ok = rec->stop(&err);
    const mlvrec::RecorderStats s = rec->stats();
    __android_log_print(ANDROID_LOG_INFO, "mlvrec", "recorded %llu frames (%llu dropped), %.1f MB; sound %.3f s (%llu frames fixed, %d corrections)",
                        (unsigned long long)s.written, (unsigned long long)s.dropped, s.bytes / 1e6, s.soundFrames / 48000.0,
                        (unsigned long long)(s.soundSilence + s.soundSkipped), s.soundCorrections);
    return ok ? JNI_TRUE : Fail("recording: " + err);
}

JNIEXPORT jboolean JNICALL Java_org_mlvrec_app_Native_takeStill(JNIEnv* env, jclass, jstring path, jboolean lossless, jobject opener) {
    std::lock_guard<std::mutex> lk(gMutex);
    if (!gCamera) return Fail("no camera open");
    std::string err;
    return gCamera->takeStill(Str(env, path), lossless, Opener(env, opener), &err) ? JNI_TRUE : Fail(err);
}

// Exposure: mode 0 auto, 1 locked, 2 manual (ISO, exposure ns: 0 half the frame); on the running
// camera at once, and for its next opening (open() takes it from here)
JNIEXPORT jboolean JNICALL Java_org_mlvrec_app_Native_setExposure(JNIEnv*, jclass, jint mode, jint iso, jlong exposureNs) {
    std::lock_guard<std::mutex> lk(gMutex);
    gExposure.mode = mode;
    gExposure.iso = iso;
    gExposure.exposureNs = exposureNs;
    if (!gCamera) return JNI_TRUE;
    std::string err;
    return gCamera->setExposure(gExposure, &err) ? JNI_TRUE : Fail(err);
}

// The microphone on or off (kept for the next open). False: lastError() (no microphone, no permission)
JNIEXPORT jboolean JNICALL Java_org_mlvrec_app_Native_setSound(JNIEnv*, jclass, jboolean on) {
    std::lock_guard<std::mutex> lk(gMutex);
    gSound = on;
    if (!gCamera) return JNI_TRUE;
    std::string err;
    return gCamera->setSound(on, &err) ? JNI_TRUE : Fail(err);
}

JNIEXPORT void JNICALL Java_org_mlvrec_app_Native_setDeviceRotation(JNIEnv*, jclass, jint degrees) {
    gRotation = degrees;
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);   // (else set when the camera opens)
    if (lk.owns_lock() && gCamera) gCamera->setDeviceRotation(degrees);
}

// The status as numbers (Native.kt names them). Never waits for a call in progress (opening the
// camera, a recording's last frames being written): then the last numbers again.
JNIEXPORT jdoubleArray JNICALL Java_org_mlvrec_app_Native_status(JNIEnv* env, jclass) {
    static std::vector<jdouble> last(28, 0.0);
    std::unique_lock<std::mutex> lk(gMutex, std::try_to_lock);
    if (lk.owns_lock()) {
        mlvrec::app::Status s;
        if (gCamera) s = gCamera->status();
        last = {double(s.open), double(s.recording), double(s.rawWidth), double(s.rawHeight), double(s.bits),
                double(s.fps), s.measuredFps, double(s.iso), double(s.exposureNs),
                double(s.rec.captured), double(s.rec.dropped), double(s.rec.written), double(s.rec.withoutMeta),
                double(s.rec.bytes), double(s.rec.ringUsed), double(s.rec.ringSize), double(s.rec.stagingUsed),
                double(s.rec.stagingSize), s.rec.encodeMs, s.recordSeconds, double(s.stillsPending),
                double(s.sound ? s.soundChannels : 0), s.soundDb, double(s.soundOverruns),
                double(s.rec.soundSilence + s.rec.soundSkipped), double(s.rec.soundCorrections), double(s.rec.encoders),
                double(s.rec.failed)};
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
JNIEXPORT jstring JNICALL Java_org_mlvrec_app_Native_lastStill(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lk(gTextMutex);
    return env->NewStringUTF(gLastStill.c_str());
}

// The last error, once: of a call that returned false, else the camera's (as of the last status())
JNIEXPORT jstring JNICALL Java_org_mlvrec_app_Native_lastError(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lk(gTextMutex);
    std::string e;
    e.swap(gError.empty() ? gCameraError : gError);
    return env->NewStringUTF(e.c_str());
}

}  // extern "C"
