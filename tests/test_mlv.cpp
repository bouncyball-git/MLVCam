// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The writer's tests: bit packing, the phone records, and whole recordings (split, with sound,
// both metadata forms) read back strictly, every value compared.
#include "mlv/frame_encoder.h"
#include "mlv/mlv_file.h"
#include "mlv/mlv_reader.h"
#include "mlv/mlv_writer.h"
#include "synth.h"

#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using namespace mlvcam;

static int failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

static void TestPacking() {
    std::mt19937 rng(1);
    for (int bpp : {10, 12, 14, 16}) {
        for (size_t n : {size_t(1), size_t(7), size_t(8), size_t(33), size_t(4096)}) {
            std::vector<uint16_t> v(n), back(n);
            for (auto& x : v) x = uint16_t(rng() & ((1u << bpp) - 1));
            std::vector<uint8_t> packed(packedBytes(n, bpp));
            packBits(v.data(), n, bpp, packed.data());
            unpackBits(packed.data(), n, bpp, back.data());
            CHECK(v == back);
        }
    }
    // The same bytes as a plain bit-by-bit packer (16-bit little-endian words, filled from the top),
    // values with bits above the depth (cut off), every count around the groups (the NEON one at
    // 10 bits on arm64), nothing written past the end
    for (int bpp : {10, 12, 14}) {
        for (size_t n = 1; n <= 80; n += (n < 40 ? 1 : 7)) {
            std::vector<uint16_t> v(n);
            for (auto& x : v) x = uint16_t(rng());
            const size_t bytes = packedBytes(n, bpp);
            std::vector<uint8_t> ref(bytes, 0), got(bytes + 32, 0xA5);
            for (size_t i = 0; i < n; ++i)
                for (int b = bpp - 1; b >= 0; --b)
                    if (v[i] >> b & 1) {
                        const size_t bit = i * size_t(bpp) + size_t(bpp - 1 - b);   // from the stream's start
                        const size_t word = bit / 16, inWord = 15 - bit % 16;
                        ref[2 * word + inWord / 8] |= uint8_t(1u << (inWord % 8));
                    }
            packBits(v.data(), n, bpp, got.data());
            bool same = std::memcmp(ref.data(), got.data(), bytes) == 0, clean = true;
            for (size_t k = bytes; k < got.size(); ++k) clean &= got[k] == 0xA5;
            if (!same || !clean) std::fprintf(stderr, "packing %d bits, %zu values: %s\n", bpp, n, same ? "past the end" : "differs");
            CHECK(same && clean);
            // and back (the NEON form at every depth on arm64), from a buffer of just those bytes
            std::vector<uint8_t> exact(ref);
            std::vector<uint16_t> back(n + 16, 0xBEEF);
            unpackBits(exact.data(), n, bpp, back.data());
            bool right = true;
            for (size_t i = 0; i < n; ++i) right &= back[i] == (v[i] & ((1u << bpp) - 1));
            for (size_t i = n; i < back.size(); ++i) right &= back[i] == 0xBEEF;
            if (!right) std::fprintf(stderr, "unpacking %d bits, %zu values: wrong\n", bpp, n);
            CHECK(right);
        }
    }
    // ML's 14-bit layout (raw_pixblock_14, as MLVRaw Lab's unpacker reads it): the first word holds
    // the first value's top 14 bits, then the second value's top 2
    const uint16_t v[8] = {0x3FFF, 0x0000, 0x1234, 0x2BCD, 0x0001, 0x3000, 0x0F0F, 0x2222};
    uint8_t p[14];
    packBits(v, 8, 14, p);
    const uint32_t w0 = p[0] | p[1] << 8, w1 = p[2] | p[3] << 8, w6 = p[12] | p[13] << 8;
    CHECK(uint16_t(w0 >> 2) == v[0]);
    CHECK(uint16_t(((w0 & 0x3) << 12) | (w1 >> 4)) == v[1]);
    CHECK(uint16_t(w6 & 0x3FFF) == v[7]);
    // 10 bits: 8 values in 5 words
    CHECK(packedBytes(8, 10) == 10);
    CHECK(packedBytes(1920 * 1080, 12) == 1920 * 1080 * 12 / 8);
}

static bool SameFrame(const PhoneFrame& a, const PhoneFrame& b) {
    return a.frameNumber == b.frameNumber && a.sensorTimestamp == b.sensorTimestamp && a.exposureTime == b.exposureTime &&
           a.frameDuration == b.frameDuration && a.iso == b.iso && a.focusDistance == b.focusDistance &&
           (a.flags & PhoneFrame::kLensMoving) == (b.flags & PhoneFrame::kLensMoving) &&
           a.asShotNeutral[0] == b.asShotNeutral[0] && a.asShotNeutral[2] == b.asShotNeutral[2] &&
           std::memcmp(a.black, b.black, sizeof a.black) == 0 && a.white == b.white && a.orientation == b.orientation &&
           std::memcmp(a.noise, b.noise, sizeof a.noise) == 0 && a.mapWidth == b.mapWidth &&
           a.mapHeight == b.mapHeight && a.shading == b.shading;
}

static void TestRecords() {
    for (MetaForm form : {MetaForm::Debg, MetaForm::Native}) {
        const PhoneCamera c = synthCamera();
        std::vector<uint8_t> body, block;
        encodeBody(c, body);
        appendRecordBlock(form, "PCAM", kPcamVersion, body, 123, block);
        CHECK(block.size() % 8 == 0);
        mlv_hdr_t h;
        std::memcpy(&h, block.data(), sizeof h);
        CHECK(h.blockSize == block.size());
        CHECK(std::memcmp(h.blockType, form == MetaForm::Debg ? "DEBG" : "PCAM", 4) == 0);
        RecordView r;
        CHECK(recordInBlock(block.data(), block.size(), &r));
        CHECK(std::memcmp(r.tag, "PCAM", 4) == 0 && r.version == kPcamVersion);
        PhoneCamera d;
        CHECK(decodeBody(r.body, r.bodySize, &d));
        CHECK(d.model == c.model && d.software == c.software && d.colorMatrix2[4] == c.colorMatrix2[4] &&
              d.forward1[8] == c.forward1[8] && d.recordedArea[2] == c.recordedArea[2] && d.binY == 2 &&
              d.sensorSize[1] == c.sensorSize[1]);
        // cut short: an error, not a crash
        CHECK(!decodeBody(r.body, r.bodySize / 2, &d));

        const PhoneFrame f = synthFrameMeta(5, true);
        body.clear();
        block.clear();
        encodeBody(f, body);
        appendRecordBlock(form, "PFRM", kPfrmVersion, body, 456, block);
        CHECK(recordInBlock(block.data(), block.size(), &r));
        PhoneFrame g;
        CHECK(decodeBody(r.body, r.bodySize, &g));
        CHECK(SameFrame(f, g));
    }
    // a text DEBG block isn't a record
    std::vector<uint8_t> text(sizeof(mlv_debg_hdr_t) + 8, 0);
    mlv_debg_hdr_t h{};
    std::memcpy(h.blockType, "DEBG", 4);
    h.blockSize = uint32_t(text.size());
    h.length = 5;
    std::memcpy(text.data(), &h, sizeof h);
    RecordView r;
    CHECK(!recordInBlock(text.data(), text.size(), &r));
}

static void TestRecording(const std::string& dir, MetaForm form, uint64_t split, bool audio, int bpp,
                          int lj92 = 0 /* 1 Canon's layout, 2 MLV-App's */, double lossy = 0) {
    SynthOptions o;
    o.lj92 = lj92 != 0;
    o.lj92Camera = lj92 == 1;
    o.lj92Lossy = lossy;
    o.width = 640;
    o.height = 360;
    o.bitsPerPixel = bpp;
    o.frames = 40;
    o.metaForm = form;
    o.splitBytes = split;
    o.audio = audio;
    o.framesPerWrite = 3;
    const std::string path = dir + "/T" + std::to_string(int(form)) + "_" + std::to_string(bpp) +
                             (lj92 ? "_LJ" + std::to_string(lj92) : std::string()) + (lossy > 0 ? "_lossy" : "") + ".MLV";
    std::string error;
    if (!writeSynthetic(path, o, &error)) {
        std::fprintf(stderr, "write: %s\n", error.c_str());
        ++failures;
        return;
    }
    Reader r;
    const bool strictOk = r.open(path, &error, true);
    if (form == MetaForm::Native) {
        // MLV-App doesn't know PCAM/PFRM: the strict reader says so; the other reads it
        CHECK(!strictOk);
        CHECK(error.find("(MLV v2.1) unknown to MLV-App") != std::string::npos);
        Reader n;
        CHECK(n.open(path, &error, false));
        CHECK(n.metaNativeBlocks() == 1 + o.frames && n.metaDebgBlocks() == 0);
        CHECK(std::memcmp(n.mlvi().versionString, "v2.1", 5) == 0);   // (its own blocks: an MLV v2.1)
        return;
    }
    if (!strictOk) {
        std::fprintf(stderr, "read: %s\n", error.c_str());
        ++failures;
        return;
    }
    CHECK(std::memcmp(r.mlvi().versionString, "v2.0", 5) == 0);
    if (lj92) {
        // as mlv_lite: 14 bits in RAWI, the values' range in the levels
        CHECK(r.mlvi().videoClass == (MLV_VIDEO_CLASS_RAW | MLV_VIDEO_CLASS_FLAG_LJ92));
        CHECK(r.rawi().raw_info.bits_per_pixel == 14 && r.rawi().raw_info.white_level == (1 << bpp) - 1);
    } else {
        CHECK(r.mlvi().videoClass == MLV_VIDEO_CLASS_RAW);
        CHECK(r.rawi().raw_info.bits_per_pixel == bpp);
    }
    CHECK(r.rawi().xRes == 640 && r.rawi().yRes == 360);
    CHECK(uint32_t(r.rawi().raw_info.cfa_pattern) == MLV_CFA_RGGB);
    CHECK(r.rawi().raw_info.color_matrix1[0] == 6142 && r.rawi().raw_info.color_matrix1[1] == 10000);
    CHECK(r.idnt().cameraModel == 0);
    CHECK(r.rawi().timestamp != 0 && r.idnt().timestamp != 0);
    CHECK(r.vers() == "MLVCam synth");
    CHECK(r.frames().size() == size_t(o.frames));
    CHECK(r.metaDebgBlocks() == 1 + o.frames);
    if (split) CHECK(r.fileCount() > 1);
    else CHECK(r.fileCount() == 1);
    CHECK(r.hasCamera() && r.camera().model == "Test Phone");

    // every file a multiple of the block alignment, every frame's data aligned
    for (size_t i = 0; i < r.fileCount(); ++i) {
        struct stat st;
        CHECK(::stat(FileSink::chunkPath(path, uint16_t(i)).c_str(), &st) == 0 && st.st_size % 4096 == 0);
        if (split) CHECK(uint64_t(st.st_size) <= split);
    }
    // lossy: the CURV block, each value back as its code's
    const lj92::Curve curve = synthInfo(o).lj92Curve;
    CHECK(r.curve() == curve.decode);
    auto want = [&](uint16_t v) { return curve.empty() ? v : curve.decode[curve.encode[v]]; };
    std::vector<uint16_t> px;
    for (size_t i = 0; i < r.frames().size(); ++i) {
        const auto& d = r.frames()[i];
        CHECK(d.offset % 64 == 0);
        if (!lj92) CHECK(d.size == (packedBytes(size_t(o.width) * o.height, bpp) + 3) / 4 * 4);
        else CHECK(d.size <= size_t(o.width) * o.height * 14 / 8 + 4);
        CHECK(d.number == i);
        CHECK(d.timestamp == uint64_t(i) * 1'000'000 / 30);
        CHECK(r.readFrame(i, px, &error));
        bool same = true;
        for (int y = 0; y < o.height && same; ++y)
            for (int x = 0; x < o.width; ++x)
                if (px[size_t(y) * o.width + x] != want(synthValue(int(i), x, y, bpp))) {
                    same = false;
                    break;
                }
        CHECK(same);
        const PhoneFrame* m = r.frameMeta(uint32_t(i));
        CHECK(m != nullptr);
        CHECK(r.frameMetaNearest(uint32_t(i)) == m);   // (its own when it has one)
        if (i + 1 == r.frames().size())                // (one past the last: the last's)
            CHECK(r.frameMetaNearest(uint32_t(i) + 1) == m);
        if (m) {
            // a frame without its map has the last one's
            PhoneFrame meta = synthFrameMeta(int(i), true);
            PhoneFrame map = synthFrameMeta(int(i) / 10 * 10, true);
            meta.shading = map.shading;
            CHECK(SameFrame(*m, meta));
        }
    }
    if (audio) {
        CHECK(r.hasWavi() && r.wavi().samplingRate == 48000 && r.wavi().channels == 2);
        CHECK(r.wavi().timestamp != 0);  // mlv_dump takes a WAVI at 0 as none
        CHECK(r.audio().size() == size_t(o.frames));
        for (const auto& a : r.audio()) CHECK(a.size == 1600 * 2 * 2);  // the sound, nothing after it
        std::vector<uint8_t> a;
        CHECK(r.readData(r.audio()[1], a, &error));
        int16_t s0;
        std::memcpy(&s0, a.data(), 2);
        const double t = 1600.0 / 48000;  // frame 1's first sample
        CHECK(s0 == int16_t(std::lround(8000 * std::sin(2 * M_PI * 440 * t))));
    } else {
        CHECK(!r.hasWavi() && r.audio().empty());
    }
}

// An LJ92 frame that would pass MLV-App's buffer (14-bit noise takes more than 14 bits a pixel)
// is refused, not written
static void TestLj92Limit() {
    RecordingInfo info;
    info.width = 256;
    info.height = 128;
    info.bitsPerPixel = 14;
    info.lj92 = true;
    Writer writer(info, nullptr);
    FrameEncoder enc(writer);
    std::vector<uint16_t> v(size_t(info.width) * info.height);
    std::mt19937 rng(3);
    for (auto& x : v) x = uint16_t(rng() & 0x3FFF);
    std::vector<uint8_t> out(writer.maxFrameBytes() * 2);
    CHECK(enc.encode({v.data(), info.width, info.height, size_t(info.width), 14}, out.data(), out.size()) == 0);
    // the same frame smooth fits
    for (size_t i = 0; i < v.size(); ++i) v[i] = uint16_t(1000 + (i % info.width));
    CHECK(enc.encode({v.data(), info.width, info.height, size_t(info.width), 14}, out.data(), out.size()) > 0);
}

// WBAL's custom gains are the as-shot neutral over green (ML's "1/canon_gain"; mlv_dump writes
// them as AsShotNeutral), not dcraw's multipliers
static void TestWhiteBalance() {
    RecordingInfo info;
    info.width = 64;
    info.height = 32;
    info.asShotNeutral[0] = {500, 1000};
    info.asShotNeutral[1] = {1000, 1000};
    info.asShotNeutral[2] = {700, 1000};
    Writer w(info, nullptr);
    std::vector<uint8_t> h;
    w.fileHeaders(0, h);
    bool found = false;
    for (size_t at = 0; at + 16 <= h.size();) {
        uint32_t size;
        std::memcpy(&size, &h[at + 4], 4);
        if (size < 16) break;
        if (std::memcmp(&h[at], "WBAL", 4) == 0 && at + sizeof(mlv_wbal_hdr_t) <= h.size()) {
            mlv_wbal_hdr_t b;
            std::memcpy(&b, &h[at], sizeof b);
            CHECK(b.wb_mode == 6 && b.wbgain_r == 512 && b.wbgain_g == 1024 && b.wbgain_b == 717);
            found = true;
        }
        at += size;
    }
    CHECK(found);
}

// A part that can't be started (the drive full, gone): the parts before it still finished, their
// counts and the number of files in their headers
// A damaged uncompressed frame (its data shorter than its size needs): the file refused as it's
// opened (readFrame unpacks without looking again)
static void TestShortFrame(const std::string& dir) {
    SynthOptions o;
    o.width = 64;
    o.height = 32;
    o.bitsPerPixel = 12;
    o.frames = 3;
    const std::string path = dir + "/SHORT.MLV";
    std::string error;
    CHECK(writeSynthetic(path, o, &error));
    // the first VIDF's frameSpace made all but 4 bytes of it
    std::vector<uint8_t> file;
    {
        FILE* f = std::fopen(path.c_str(), "rb");
        CHECK(f != nullptr);
        if (!f) return;
        uint8_t b[4096];
        for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) file.insert(file.end(), b, b + n);
        std::fclose(f);
    }
    bool damaged = false;
    for (size_t at = 0; at + sizeof(mlv_hdr_t) <= file.size();) {
        mlv_hdr_t h;
        std::memcpy(&h, file.data() + at, sizeof h);
        if (h.blockSize < sizeof h) break;
        if (std::memcmp(h.blockType, "VIDF", 4) == 0) {
            mlv_vidf_hdr_t v;
            std::memcpy(&v, file.data() + at, sizeof v);
            v.frameSpace = uint32_t(v.blockSize - sizeof v - 4);
            std::memcpy(file.data() + at, &v, sizeof v);
            damaged = true;
            break;
        }
        at += h.blockSize;
    }
    CHECK(damaged);
    {
        FILE* f = std::fopen(path.c_str(), "wb");
        CHECK(f != nullptr);
        if (!f) return;
        std::fwrite(file.data(), 1, file.size(), f);
        std::fclose(f);
    }
    Reader r;
    CHECK(!r.open(path, &error, false));
    CHECK(error.find("shorter than an uncompressed frame") != std::string::npos);
    std::remove(path.c_str());
}

static void TestSplitFailure(const std::string& dir) {
    SynthOptions o;
    o.width = 64;
    o.height = 32;
    o.bitsPerPixel = 12;
    const RecordingInfo info = synthInfo(o);
    Writer writer(info, nullptr);
    FileSink sink;
    FileSink::Options opts;
    opts.splitBytes = 64 * 1024;
    opts.writeBehind = 0;
    const std::string path = dir + "/SPLITFAIL.MLV";
    for (int i = 0; i < 3; ++i) std::remove(FileSink::chunkPath(path, uint16_t(i)).c_str());
    int made = 0;
    opts.open = [&](const std::string& name, std::string* e) {
        if (made++ == 1) {   // (the first part, .M00)
            *e = "full";
            return -1;
        }
        return ::open((dir + "/" + name).c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    };
    std::string error;
    CHECK(sink.open(path, writer, opts, &error));
    const std::vector<uint8_t> block(40 * 1024, 0);   // (data only: the headers' counts are what's checked)
    CHECK(sink.write(block.data(), block.size(), 1, 0, &error));
    CHECK(!sink.write(block.data(), block.size(), 1, 0, &error));   // (past the split: .M00 refused)
    CHECK(error.find("full") != std::string::npos);
    CHECK(sink.close(0, &error));
    CHECK(!sink.close(0, &error));   // (once)
    mlv_file_hdr_t h{};
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0 && ::read(fd, &h, sizeof h) == ssize_t(sizeof h));
    if (fd >= 0) ::close(fd);
    CHECK(h.videoFrameCount == 1 && h.fileCount == 1);
    std::remove(path.c_str());
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "test-out";
    std::filesystem::create_directories(dir);
    TestPacking();
    TestRecords();
    TestWhiteBalance();
    TestRecording(dir, MetaForm::Debg, 0, true, 10);
    TestRecording(dir, MetaForm::Debg, 3 * 1024 * 1024, true, 12);  // ~9 files
    TestRecording(dir, MetaForm::Debg, 0, false, 14);
    TestRecording(dir, MetaForm::Debg, 0, false, 16);
    TestRecording(dir, MetaForm::Native, 0, true, 10);
    TestRecording(dir, MetaForm::Debg, 0, true, 10, 1);               // LJ92, Canon's layout
    TestRecording(dir, MetaForm::Debg, 3 * 1024 * 1024, true, 10, 2);  // LJ92, MLV-App's, split
    TestRecording(dir, MetaForm::Debg, 0, true, 10, 1, 0.5);           // lossy LJ92 ("fine")
    TestRecording(dir, MetaForm::Debg, 0, false, 12, 2, 1.0);          // lossy LJ92 ("small"), MLV-App's
    TestLj92Limit();
    TestSplitFailure(dir);
    TestShortFrame(dir);
    // A split recording opened through a callback (as a drive's documents are): each file asked for
    // by name, the same frames as by path
    {
        const std::string path = dir + "/T0_10_LJ2.MLV";
        Reader byPath, byName;
        std::string error;
        std::vector<std::string> asked;
        CHECK(byPath.open(path, &error));
        CHECK(byName.open(path, [&](const std::string& name) {
            asked.push_back(name);
            return ::open(name.c_str(), O_RDONLY | O_CLOEXEC);
        }, &error));
        CHECK(byName.fileCount() == byPath.fileCount() && byName.frames().size() == byPath.frames().size());
        CHECK(asked.size() == byPath.fileCount() + 1 && asked[0] == path && asked[1] == dir + "/T0_10_LJ2.M00");
        std::vector<uint16_t> a, b;
        CHECK(byPath.readFrame(7, a, &error) && byName.readFrame(7, b, &error) && a == b);
    }
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
