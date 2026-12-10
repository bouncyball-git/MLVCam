// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "synth.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sys/uio.h>
#include <vector>

namespace mlvcam {
namespace {

constexpr int kMapW = 17, kMapH = 13;
constexpr int kFps = 30;
constexpr int kAudioRate = 48000, kAudioChannels = 2;

int BlackOf(int bpp) { return 64 << (bpp - 10); }

struct FreeDeleter {
    void operator()(void* p) const { std::free(p); }
};

}  // namespace

uint16_t synthValue(int frame, int x, int y, int bpp) {
    const int black = BlackOf(bpp), white = (1 << bpp) - 1;
    const uint32_t v = uint32_t(x * 7 + y * 13 + frame * 31) ^ uint32_t((x >> 3) * (y >> 2));
    return uint16_t(black + v % uint32_t(white - black + 1));
}

PhoneFrame synthFrameMeta(int frame, bool withMap) {
    PhoneFrame f;
    f.frameNumber = uint32_t(frame);
    f.flags = PhoneFrame::kNoise | (withMap ? PhoneFrame::kShading : PhoneFrame::kShadingSameAsPrevious) |
              (frame % 3 == 1 ? uint32_t(PhoneFrame::kLensMoving) : 0u);
    f.sensorTimestamp = 1'000'000'000'000ll + int64_t(frame) * 1'000'000'000ll / kFps;
    f.exposureTime = 10'000'000;
    f.frameDuration = 1'000'000'000ll / kFps;
    f.iso = 100 + frame;
    f.focusDistance = 0.5f;
    f.focalLength = 6.9f;
    f.aperture = 1.68f;
    f.asShotNeutral[0] = {500 + frame, 1000};
    f.asShotNeutral[1] = {1000, 1000};
    f.asShotNeutral[2] = {700, 1000};
    for (int i = 0; i < 4; ++i) f.black[i] = 64.0f + i * 0.25f;
    f.white = 1023;
    f.orientation = 90;
    for (int i = 0; i < 8; ++i) f.noise[i] = (i & 1) ? 1e-6 * (i + 1) : 2e-5 * (i + 1);
    if (withMap) {
        f.mapWidth = kMapW;
        f.mapHeight = kMapH;
        f.shading.resize(kMapW * kMapH * 4);
        for (size_t i = 0; i < f.shading.size(); ++i) f.shading[i] = 1.0f + float(i % 97) / 64.0f + float(frame) / 1000;
    }
    return f;
}

PhoneCamera synthCamera() {
    PhoneCamera c;
    c.flags = PhoneCamera::kIlluminant2 | PhoneCamera::kForward | PhoneCamera::kCalibration;
    c.illuminant1 = 17;
    c.illuminant2 = 21;
    const int m1[9] = {7231, -2042, -653, -4313, 12115, 2311, -731, 1679, 5732};
    const int m2[9] = {6142, -1569, -542, -4523, 12517, 2203, -973, 2116, 5487};
    const int f1[9] = {6461, 2468, 714, 2347, 8812, -1159, 152, -1867, 8967};
    for (int i = 0; i < 9; ++i) {
        c.colorMatrix1[i] = {m1[i], 10000};
        c.colorMatrix2[i] = {m2[i], 10000};
        c.forward1[i] = c.forward2[i] = {f1[i], 10000};
        c.calibration1[i] = c.calibration2[i] = {i % 4 == 0 ? 1024 : 0, 1024};
    }
    c.sensorCfa = MLV_CFA_GRBG;
    c.storedCfa = MLV_CFA_RGGB;
    c.activeArray[2] = 4080;
    c.activeArray[3] = 3072;
    c.recordedArea[0] = 1;
    c.recordedArea[2] = 4080 - 1;
    c.recordedArea[3] = 3072;
    c.binX = c.binY = 2;
    c.sensorOrientation = 90;
    c.whiteLevel = 1023;
    c.focalLength = 6.9f;
    c.aperture = 1.68f;
    c.sensorSize[0] = 9.8f;
    c.sensorSize[1] = 7.4f;
    c.manufacturer = "Synthetic";
    c.model = "Test Phone";
    c.cameraId = "0";
    c.software = "MLVCam synth";
    return c;
}

RecordingInfo synthInfo(const SynthOptions& o) {
    RecordingInfo r;
    r.width = uint16_t(o.width);
    r.height = uint16_t(o.height);
    r.bitsPerPixel = o.bitsPerPixel;
    r.blackLevel = BlackOf(o.bitsPerPixel);
    r.whiteLevel = (1 << o.bitsPerPixel) - 1;
    r.fpsNum = kFps * 1000;
    r.fpsDen = 1000;
    r.sensorWidth = 4080;
    r.sensorHeight = 3072;
    r.binX = r.binY = 2;
    r.offsetX = 1;
    const PhoneCamera c = synthCamera();
    for (int i = 0; i < 9; ++i) r.colorMatrix[i] = c.colorMatrix2[i];
    r.cameraName = "Synthetic Test Phone";
    r.lensName = "main 6.9mm";
    r.focalLength = 6.9f;
    r.aperture = 1.68f;
    r.iso = 100;
    r.shutterUs = 10000;
    r.audioChannels = o.audio ? kAudioChannels : 0;
    r.audioRate = kAudioRate;
    r.software = "MLVCam synth";
    r.metaForm = o.metaForm;
    r.lj92 = o.lj92;
    r.lj92Camera = o.lj92Camera;
    if (o.lj92 && o.lj92Lossy > 0) {   // (a phone's noise at a middling ISO)
        const double noise[8] = {6e-4, 4e-6, 6e-4, 4e-6, 6e-4, 4e-6, 6e-4, 4e-6};
        r.lj92Curve = lj92::noiseCurve(r.blackLevel, r.whiteLevel, r.bitsPerPixel, noise, o.lj92Lossy);
    }
    return r;
}

bool writeSynthetic(const std::string& path, const SynthOptions& o, std::string* error, double* seconds) {
    const RecordingInfo info = synthInfo(o);
    const PhoneCamera camera = synthCamera();
    Writer writer(info, &camera);
    FileSink sink;
    FileSink::Options so;
    so.splitBytes = o.splitBytes;
    so.direct = o.direct;
    if (!sink.open(path, writer, so, error)) return false;

    const size_t pixels = size_t(o.width) * o.height;
    const size_t payload = writer.maxFrameBytes();
    FrameEncoder encoder(writer);
    // Slots as the recorder will have them: aligned memory, one per frame in a write
    const size_t metaMax = 64 * 1024;
    const size_t slotBytes = writer.slotCapacity(writer.layoutVideo(metaMax), payload);
    const int group = o.framesPerWrite > 0 ? o.framesPerWrite : 1;
    const int samples = kAudioRate / kFps;
    const size_t pcmBytes = size_t(samples) * kAudioChannels * 2;
    const size_t audioSlotBytes = writer.slotCapacity(writer.layoutAudio(), pcmBytes);
    const size_t align = info.blockAlign;
    void* mem = nullptr;
    if (posix_memalign(&mem, align, (slotBytes + audioSlotBytes) * group) != 0) {
        if (error) *error = "out of memory";
        return false;
    }
    std::unique_ptr<void, FreeDeleter> hold(mem);
    uint8_t* slots = static_cast<uint8_t*>(mem);

    std::vector<uint16_t> values(pixels);
    std::vector<uint8_t> meta;
    std::vector<iovec> parts;
    const auto t0 = std::chrono::steady_clock::now();
    uint32_t audioFrame = 0;
    for (int f0 = 0; f0 < o.frames; f0 += group) {
        parts.clear();
        uint32_t video = 0, audio = 0;
        for (int k = 0; k < group && f0 + k < o.frames; ++k) {
            const int f = f0 + k;
            uint8_t* slot = slots + size_t(k) * (slotBytes + audioSlotBytes);
            const uint64_t ts = uint64_t(f) * 1'000'000 / kFps;
            if (o.audio) {
                // this frame's sound, before it
                uint8_t* a = slot + slotBytes;
                const Writer::Slot as = writer.layoutAudio();
                int16_t* pcm = reinterpret_cast<int16_t*>(a + as.payloadOffset);
                for (int s = 0; s < samples; ++s) {
                    const double tt = double(f * samples + s) / kAudioRate;
                    pcm[2 * s] = int16_t(std::lround(8000 * std::sin(2 * M_PI * 440 * tt)));
                    pcm[2 * s + 1] = int16_t(std::lround(8000 * std::sin(2 * M_PI * 660 * tt)));
                }
                const size_t n = writer.finishAudio(a, as, audioFrame++, ts, pcmBytes);
                parts.push_back({a, n});
                ++audio;
            }
            writer.frameMeta(synthFrameMeta(f, f % 10 == 0), ts, meta);
            if (meta.size() > metaMax) {
                if (error) *error = "PFRM larger than its room";
                return false;
            }
            const Writer::Slot vs = writer.layoutVideo(meta.size());
            for (int y = 0; y < o.height; ++y)
                for (int x = 0; x < o.width; ++x) values[size_t(y) * o.width + x] = synthValue(f, x, y, o.bitsPerPixel);
            const size_t bytes = encoder.encode({values.data(), o.width, o.height, size_t(o.width), o.bitsPerPixel},
                                                slot + vs.payloadOffset, payload);
            if (!bytes) {
                if (error) *error = "frame " + std::to_string(f) + " can't be stored (LJ92 past MLV-App's buffer?)";
                return false;
            }
            const size_t n = writer.finishVideo(slot, vs, meta.data(), uint32_t(f), ts, bytes);
            parts.push_back({slot, n});
            ++video;
        }
        if (!sink.write(parts.data(), int(parts.size()), video, audio, error)) return false;
    }
    if (!sink.close(0, error)) return false;
    if (seconds) *seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return true;
}

}  // namespace mlvcam
