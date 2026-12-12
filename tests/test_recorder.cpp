// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The recorder's tests: frames pushed as a camera would (some with a row stride, their capture
// results before or after them, some never), through the encoder threads, the ring and the writer;
// the recording read back strictly, every value and record compared. A slow storage shows frames
// dropped (and the dropped-frames flag), never a damaged file.
#include "mlv/mlv_reader.h"
#include "lj92/lj92_curve.h"
#include "rec/bayer.h"
#include "rec/recorder.h"
#include "synth.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <random>
#include <string>
#include <thread>

using namespace mlvcam;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

namespace {

constexpr int64_t kFrameNs = 33'333'333;

struct Case {
    const char* name;
    bool lj92 = false;
    int bits = 10;
    int frames = 60;
    int threads = 3;
    size_t stride = 0;          // > width: the camera's rows longer than the frame
    int metaLate = 0;           // capture results come this many frames after their frame
    int metaMissingEvery = 0;   // every n-th frame has none
    int writeDelayMs = 0;       // a slow storage
    int pushDelayMs = 5;        // the camera's pace (200 fps: headroom on a phone's small cores)
    size_t ringBytes = 0;       // 0: the default
    uint64_t split = 0;
    bool direct = false;
    bool opener = false;        // the files opened by a FileOpener (a USB drive's documents), not by path
    bool level = false;         // ELVL blocks (none known for every 5th frame)
};

void Run(const std::string& dir, const Case& c) {
    SynthOptions o;
    o.width = 640;
    o.height = 360;
    o.bitsPerPixel = c.bits;
    o.lj92 = c.lj92;
    o.audio = false;
    RecorderConfig cfg;
    cfg.info = synthInfo(o);
    cfg.hasCamera = true;
    cfg.camera = synthCamera();
    cfg.encoderThreads = c.threads;
    if (c.ringBytes) cfg.ringBytes = c.ringBytes;
    cfg.metaWaitNs = 2'000'000'000;  // (a missing result is known as the next one comes)
    cfg.maxWriteBytes = 1u << 20;
    cfg.file.splitBytes = c.split;
    cfg.file.direct = c.direct;
    cfg.file.writeBehind = 1u << 20;   // (exercised: the recordings are a few dozen MB)
    cfg.testWriteDelayMs = c.writeDelayMs;
    const int64_t t0 = 5'000'000'000;
    if (c.level)   // (frame i: roll -i degrees, pitch i hundredths)
        cfg.level = [t0](int64_t t, int32_t& roll, int32_t& pitch) {
            const int i = int((t - t0) / kFrameNs);
            if (i % 5 == 0) return false;
            roll = -100 * i;
            pitch = i;
            return true;
        };

    const std::string path = dir + "/R_" + c.name + ".MLV";
    std::vector<std::string> opened;
    if (c.opener)   // (the path given then only names the files: one that can't be opened)
        cfg.file.open = [&](const std::string& name, std::string* e) {
            opened.push_back(name);
            const int fd = ::open((dir + "/" + name).c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (fd < 0 && e) *e = "can't open";
            return fd;
        };
    Recorder rec;
    std::string error;
    if (!rec.start(c.opener ? "/nonexistent/R_" + std::string(c.name) + ".MLV" : path, cfg, &error)) {
        std::fprintf(stderr, "%s: start: %s\n", c.name, error.c_str());
        ++failures;
        return;
    }
    const size_t stride = c.stride ? c.stride : size_t(o.width);
    std::vector<uint16_t> buf(stride * o.height);
    std::vector<bool> taken(size_t(c.frames));
    auto meta = [&](int i) {
        PhoneFrame m = synthFrameMeta(i, true);
        m.frameNumber = 0xFFFFFFFF;  // the recorder numbers it
        m.sensorTimestamp = t0 + i * kFrameNs;
        return m;
    };
    for (int i = 0; i < c.frames + c.metaLate; ++i) {
        if (i < c.frames) {
            for (int y = 0; y < o.height; ++y)
                for (int x = 0; x < o.width; ++x) buf[size_t(y) * stride + size_t(x)] = synthValue(i, x, y, c.bits);
            const bool missing = c.metaMissingEvery && i % c.metaMissingEvery == 0;
            if (!c.metaLate && !missing && i % 2) rec.pushMetadata(meta(i));  // (some before their frame)
            taken[size_t(i)] = rec.pushFrame(buf.data(), stride, t0 + i * kFrameNs);
            std::fill(buf.begin(), buf.end(), 0xFFFF);  // the camera's buffer reused at once
            if (!c.metaLate && !missing && !(i % 2)) rec.pushMetadata(meta(i));
        }
        const int late = i - c.metaLate;
        if (c.metaLate && late >= 0 && !(c.metaMissingEvery && late % c.metaMissingEvery == 0)) rec.pushMetadata(meta(late));
        if (c.pushDelayMs) std::this_thread::sleep_for(std::chrono::milliseconds(c.pushDelayMs));
    }
    const RecorderStats before = rec.stats();
    CHECK(before.captured == uint64_t(c.frames));
    if (!rec.stop(&error)) {
        std::fprintf(stderr, "%s: stop: %s\n", c.name, error.c_str());
        ++failures;
        return;
    }
    const RecorderStats s = rec.stats();
    CHECK(!s.failed);
    CHECK(s.written + s.dropped == uint64_t(c.frames));
    // the stages' figures: copies timed, writes counted, every encoded frame on a CPU (Linux)
    CHECK(s.copyMs > 0 && s.copyMaxMs >= s.copyMs);
    CHECK(s.writes > 0 && s.writeMs > 0 && s.writeMBs > 0);
#ifdef __linux__
    uint64_t onCpus = 0;
    for (int i = 0; i < RecorderStats::kCpus; ++i) onCpus += s.encodedOn[i];
    CHECK(onCpus > 0 && onCpus <= uint64_t(c.frames));
#endif

    Reader r;
    if (!r.open(path, &error, true)) {
        std::fprintf(stderr, "%s: read: %s\n", c.name, error.c_str());
        ++failures;
        return;
    }
    CHECK(r.frames().size() == s.written);
    CHECK(bool(r.mlvi().fileFlags & MLV_FILE_FLAG_DROPPED_FRAMES) == (s.dropped > 0));
    if (c.split) CHECK(r.fileCount() > 1);
    if (c.opener) {
        CHECK(opened.size() == r.fileCount());
        for (size_t k = 0; k < opened.size(); ++k)
            CHECK(dir + "/" + opened[k] == FileSink::chunkPath(path, uint16_t(k)));
    }

    // the frames recorded: the ones taken, in order, numbered 0.., at their sensor time
    std::vector<int> recorded;
    for (int i = 0; i < c.frames; ++i)
        if (taken[size_t(i)]) recorded.push_back(i);
    CHECK(recorded.size() == r.frames().size());
    std::vector<uint16_t> px;
    uint64_t withMeta = 0;
    const int first = recorded.empty() ? 0 : recorded[0];
    for (size_t k = 0; k < r.frames().size() && k < recorded.size(); ++k) {
        const int i = recorded[k];
        const auto& d = r.frames()[k];
        CHECK(d.number == k);
        CHECK(d.timestamp == uint64_t(i - first) * uint64_t(kFrameNs) / 1000);
        CHECK(r.readFrame(k, px, &error));
        bool same = px.size() == size_t(o.width) * o.height;
        for (int y = 0; y < o.height && same; ++y)
            for (int x = 0; x < o.width; ++x)
                if (px[size_t(y) * o.width + x] != synthValue(i, x, y, c.bits)) {
                    same = false;
                    break;
                }
        CHECK(same);
        if (const PhoneFrame* m = r.frameMeta(uint32_t(k))) {
            ++withMeta;
            CHECK(m->frameNumber == k);
            CHECK(m->sensorTimestamp == t0 + i * kFrameNs);
            CHECK(m->iso == synthFrameMeta(i, true).iso);
        }
    }
    CHECK(withMeta + s.withoutMeta == s.written);
    // ELVL: one for each frame with a level, the first one's
    uint32_t levels = 0, expected = 0;
    for (const auto& b : r.blockCounts())
        if (b.type == "ELVL") levels = b.count;
    for (int i : recorded) expected += i % 5 != 0;
    CHECK(levels == (c.level ? expected : 0));
    CHECK(r.hasLevel() == (c.level && expected > 0));
    if (r.hasLevel()) {
        int i = 0;
        for (int k : recorded)
            if (k % 5) {
                i = k;
                break;
            }
        CHECK(r.firstLevel().roll == uint32_t((36000 - 100 * i % 36000) % 36000));
        CHECK(r.firstLevel().pitch == uint32_t(i));
        CHECK(r.firstLevel().blockSize == sizeof(mlv_elvl_hdr_t));
    }
    if (!c.metaMissingEvery) CHECK(s.withoutMeta == 0);
    else CHECK(s.withoutMeta == uint64_t((c.frames + c.metaMissingEvery - 1) / c.metaMissingEvery));
    if (!c.writeDelayMs) CHECK(s.dropped == 0);
    else CHECK(s.dropped > 0);
    std::printf("%-12s %3llu written, %2llu dropped, %2llu without metadata; %s\n", c.name, (unsigned long long)s.written,
                (unsigned long long)s.dropped, (unsigned long long)s.withoutMeta, stageSummary(s).c_str());
}

// Values above the bit depth (a sensor's above its white level) are clipped to it, LJ92 and packed
void OverRange(const std::string& dir, bool lj92) {
    SynthOptions o;
    o.width = 64;
    o.height = 32;
    o.bitsPerPixel = 10;
    o.lj92 = lj92;
    o.audio = false;
    RecorderConfig cfg;
    cfg.info = synthInfo(o);
    const std::string path = dir + "/R_over" + (lj92 ? "_lj" : "") + ".MLV";
    Recorder rec;
    std::string error;
    CHECK(rec.start(path, cfg, &error));
    std::vector<uint16_t> buf(size_t(o.width) * o.height);
    for (size_t i = 0; i < buf.size(); ++i) buf[i] = uint16_t(i % 3 == 0 ? 0xFFFF : i % 3 == 1 ? 1024 + i : i % 1000);
    CHECK(rec.pushFrame(buf.data(), size_t(o.width), 1000));
    CHECK(rec.stop(&error));
    Reader r;
    std::vector<uint16_t> px;
    CHECK(r.open(path, &error, true) && r.frames().size() == 1 && r.readFrame(0, px, &error));
    bool clipped = px.size() == buf.size();
    for (size_t i = 0; i < px.size() && clipped; ++i) clipped = px[i] == std::min<uint16_t>(buf[i], 1023);
    CHECK(clipped);
}

// 2x2 binning against its definition (strides, the clip at the top), and a binned recording
void Binning(const std::string& dir) {
    std::mt19937 rng(5);
    for (int bits : {10, 12, 16}) {
        const int w = 36, h = 20;  // output
        const size_t stride = size_t(2 * w + 6);
        std::vector<uint16_t> in(stride * 2 * h);
        for (auto& v : in) v = uint16_t(rng() & ((1u << bits) - 1));
        const uint16_t top = bits == 16 ? 0xFFFF : uint16_t((1u << (bits + 2)) - 1);
        std::vector<uint16_t> out(size_t(w) * h);
        binBayer2x2(in.data(), stride, w, h, top, out.data());
        bool same = true;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const int x0 = 4 * (x / 2) + (x & 1), y0 = 4 * (y / 2) + (y & 1);
                uint32_t sum = 0;
                for (int dy : {0, 2})
                    for (int dx : {0, 2}) sum += in[size_t(y0 + dy) * stride + size_t(x0 + dx)];
                same = same && out[size_t(y) * w + x] == std::min<uint32_t>(sum, top);
            }
        CHECK(same);
    }

    SynthOptions o;
    o.width = 320;
    o.height = 180;
    o.bitsPerPixel = 12;  // a 10-bit sensor binned
    o.lj92 = true;
    o.audio = false;
    RecorderConfig cfg;
    cfg.info = synthInfo(o);
    cfg.bin = 2;
    const std::string path = dir + "/R_bin.MLV";
    Recorder rec;
    std::string error;
    CHECK(rec.start(path, cfg, &error));
    const size_t stride = 2 * size_t(o.width) + 2;
    std::vector<std::vector<uint16_t>> frames;
    for (int i = 0; i < 5; ++i) {
        std::vector<uint16_t> in(stride * 2 * o.height);
        for (auto& v : in) v = uint16_t(rng() & 1023);
        CHECK(rec.pushFrame(in.data(), stride, 1000 + i * kFrameNs));
        frames.push_back(std::move(in));
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(rec.stop(&error));
    Reader r;
    std::vector<uint16_t> px, want(size_t(o.width) * o.height);
    CHECK(r.open(path, &error, true) && r.frames().size() == frames.size());
    for (size_t i = 0; i < r.frames().size(); ++i) {
        CHECK(r.readFrame(i, px, &error));
        binBayer2x2(frames[i].data(), stride, o.width, o.height, 4095, want.data());
        CHECK(px == want);
    }
}

// Sound on the video's timeline: from 150 ms before the first frame, two 10 ms chunks lost, one
// sent twice, more after the last frame; each sample the number of its own (from the sound's start)
void Sound(const std::string& dir, int bits) {
    SynthOptions o;
    o.width = 64;
    o.height = 32;
    o.audio = true;
    RecorderConfig cfg;
    cfg.info = synthInfo(o);
    cfg.encoderThreads = 1;
    cfg.metaWaitNs = 0;  // (no capture results)
    cfg.soundBlockMs = 300;  // (one second: 3 1/3 blocks, the last padded)
    cfg.info.audioBits = bits;
    const int rate = cfg.info.audioRate, ch = cfg.info.audioChannels;
    CHECK(rate == 48000 && ch == 2 && cfg.info.fpsNum == 30000 && cfg.info.fpsDen == 1000);
    const std::string path = dir + "/R_sound" + std::to_string(bits) + ".MLV";
    Recorder rec;
    std::string error;
    CHECK(rec.start(path, cfg, &error));
    const int64_t t0 = 5'000'000'000, chunkNs = 10'000'000, soundStart = t0 - 150'000'000;
    const size_t chunk = size_t(rate / 100);
    const int frames = 30;
    std::vector<uint16_t> px(size_t(o.width) * o.height, 100);
    std::vector<int32_t> pcm(chunk * size_t(ch));
    // (24-bit values, their low bits too: as 24 bits exactly, as 16 rounded)
    auto value = [](size_t idx) { return int32_t((idx % 30000) * 256 + idx % 251); };
    auto as16 = [](int32_t v) { return std::clamp((v + 128) >> 8, -32768, 32767); };
    int next = 0;  // the next chunk
    auto pushChunk = [&](int k) {
        for (size_t i = 0; i < chunk; ++i) {
            const int32_t v = value(size_t(k) * chunk + i);
            pcm[i * 2] = v;
            pcm[i * 2 + 1] = -v;
        }
        rec.pushSound(pcm.data(), chunk, soundStart + k * chunkNs);
    };
    for (int f = 0; f <= frames; ++f) {
        const int64_t t = t0 + f * kFrameNs;
        for (; soundStart + next * chunkNs < t; ++next) {
            if (next == 40 || next == 41) continue;  // lost
            pushChunk(next);
            if (next == 60) pushChunk(next);         // again
        }
        if (f < frames) CHECK(rec.pushFrame(px.data(), size_t(o.width), t));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (int k = 0; k < 15; ++k) pushChunk(next++);  // after the last frame
    if (!rec.stop(&error)) {
        std::fprintf(stderr, "sound: %s\n", error.c_str());
        ++failures;
    }
    const RecorderStats st = rec.stats();
    const size_t block = size_t(rate) * 3 / 10;
    CHECK(st.soundFrames == 4 * block);               // 30 frames at 30 fps: one second, padded to whole blocks
    CHECK(st.soundSilence == 2 * chunk && st.soundSkipped == chunk && st.soundCorrections == 2);

    Reader r;
    CHECK(r.open(path, &error, true));
    CHECK(r.hasWavi() && r.audio().size() == 4);
    CHECK(r.wavi().bitsPerSample == bits && r.wavi().blockAlign == ch * bits / 8);
    const size_t bps = size_t(bits / 8);
    std::vector<int32_t> all;
    for (const auto& a : r.audio()) {
        std::vector<uint8_t> b;
        CHECK(r.readData(a, b, &error));
        CHECK(b.size() == block * size_t(ch) * bps);   // all the same size
        for (size_t i = 0; i + bps <= b.size(); i += bps)
            all.push_back(bits == 24 ? int32_t(uint32_t(b[i]) << 8 | uint32_t(b[i + 1]) << 16 | uint32_t(b[i + 2]) << 24) >> 8
                                     : int32_t(int16_t(uint16_t(b[i] | b[i + 1] << 8))));
    }
    CHECK(all.size() == 4 * block * 2);
    bool padded = true;   // silence after the last frame's end
    for (size_t i = size_t(rate) * 2; i < all.size(); ++i) padded = padded && all[i] == 0;
    CHECK(padded);
    all.resize(size_t(rate) * 2);
    const size_t lead = size_t(rate) * 150 / 1000;     // the sound's samples before the first frame
    bool ok = true;
    for (size_t i = 0; i < all.size() / 2 && ok; ++i) {
        const size_t idx = i + lead;
        const bool lost = idx >= 40 * chunk && idx < 42 * chunk;
        const int32_t v = lost ? 0 : value(idx);
        const int32_t want = bits == 24 ? v : as16(v), wantR = bits == 24 ? -v : as16(-v);
        ok = all[i * 2] == want && all[i * 2 + 1] == wantR;
        if (!ok) std::fprintf(stderr, "sound sample %zu: %d, not %d\n", i, all[i * 2], want);
    }
    CHECK(ok);
}

// Lossy LJ92 ("small": steps of the noise), through the recorder: a smooth picture with a clipped
// patch, read back through the file's CURV block: each value as its code's, the clipped pixels at
// white exactly, the frames smaller than lossless
void LossyLj92(const std::string& dir) {
    SynthOptions o;
    o.width = 640;
    o.height = 360;
    o.audio = false;
    size_t bytes[2] = {};
    for (int lossy = 0; lossy < 2; ++lossy) {
        RecorderConfig cfg;
        cfg.info = synthInfo(o);
        cfg.info.lj92 = true;
        const int black = cfg.info.blackLevel, white = cfg.info.whiteLevel;
        const double noise[8] = {6e-4, 4e-6, 6e-4, 4e-6, 6e-4, 4e-6, 6e-4, 4e-6};
        if (lossy) cfg.info.lj92Curve = lj92::noiseCurve(black, white, cfg.info.bitsPerPixel, noise, 1.0);
        const lj92::Curve curve = cfg.info.lj92Curve;
        cfg.metaWaitNs = 0;
        const std::string path = dir + (lossy ? "/R_lossy.MLV" : "/R_lossless.MLV");
        Recorder rec;
        std::string error;
        CHECK(rec.start(path, cfg, &error));
        std::mt19937 rng(9);
        auto value = [&](int f, int x, int y) -> uint16_t {
            if (x >= 100 && x < 160 && y >= 50 && y < 90) return uint16_t(white);   // clipped
            const int v = black + (x * 2 + y * 3 + f * 5) * (white - black) / (2 * o.width + 3 * o.height + 50) + int(rng() % 9) - 4;
            return uint16_t(std::clamp(v, 0, white));
        };
        const int frames = 6;
        std::vector<std::vector<uint16_t>> sent;
        for (int f = 0; f < frames; ++f) {
            std::vector<uint16_t> px(size_t(o.width) * o.height);
            for (int y = 0; y < o.height; ++y)
                for (int x = 0; x < o.width; ++x) px[size_t(y) * o.width + x] = value(f, x, y);
            CHECK(rec.pushFrame(px.data(), size_t(o.width), 1000 + f * kFrameNs));
            sent.push_back(std::move(px));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(rec.stop(&error));
        Reader r;
        CHECK(r.open(path, &error, true));
        CHECK(r.mlvi().videoClass == (MLV_VIDEO_CLASS_RAW | MLV_VIDEO_CLASS_FLAG_LJ92));
        CHECK(r.rawi().raw_info.bits_per_pixel == 14 && r.rawi().raw_info.white_level == white && r.rawi().raw_info.black_level == black);
        CHECK(r.curve() == curve.decode);
        CHECK(r.frames().size() == size_t(frames));
        std::vector<uint16_t> px;
        int wrong = 0, clippedWrong = 0;
        for (size_t i = 0; i < r.frames().size(); ++i) {
            CHECK(r.readFrame(i, px, &error));
            bytes[lossy] += r.frames()[i].size;
            for (size_t k = 0; k < px.size(); ++k) {
                const uint16_t v = sent[i][k];
                wrong += px[k] != (curve.empty() ? v : curve.decode[curve.encode[v]]);
                if (v == white) clippedWrong += px[k] != white;
            }
        }
        CHECK(wrong == 0 && clippedWrong == 0);
    }
    std::printf("lossy LJ92    small: %zu bytes against %zu lossless (%.0f%%), each value its code's, clipped kept\n", bytes[1], bytes[0],
                100.0 * (double(bytes[1]) - double(bytes[0])) / double(bytes[0]));
    CHECK(bytes[1] < bytes[0]);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "test-out";
    std::filesystem::create_directories(dir);

    Case packed{"packed"};
    packed.level = true;
    Run(dir, packed);

    Case lj{"lj92"};
    lj.lj92 = true;
    lj.bits = 12;
    lj.stride = 700;
    Run(dir, lj);

    Case late{"meta_late"};
    late.lj92 = true;
    late.metaLate = 3;
    late.metaMissingEvery = 7;
    late.pushDelayMs = 8;  // (results 3 frames late hold 3 of the 6 staging buffers)
    late.level = true;     // (ELVL with and without a PFRM before it)
    Run(dir, late);

    Case one{"one_thread"};
    one.threads = 1;
    one.bits = 14;
    one.split = 3u << 20;
    Run(dir, one);

    // a USB drive's: each file opened by the app, split (FAT32), counts set through the kept descriptors
    Case opener{"opener"};
    opener.lj92 = true;
    opener.opener = true;
    opener.split = 2u << 20;
    opener.level = true;
    Run(dir, opener);

    Case direct{"direct"};
    direct.lj92 = true;
    direct.direct = true;
    Run(dir, direct);

    // a slow storage and a small ring: frames dropped, the file whole
    Case slow{"slow_disk"};
    slow.frames = 80;
    slow.pushDelayMs = 1;
    slow.writeDelayMs = 250;   // (~12 frames a second written: slower than any build pushes them)
    slow.ringBytes = 2u << 20;
    Run(dir, slow);

    Binning(dir);
    Sound(dir, 16);
    Sound(dir, 24);
    LossyLj92(dir);
    OverRange(dir, false);
    OverRange(dir, true);

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all recorder tests passed\n");
    return 0;
}
