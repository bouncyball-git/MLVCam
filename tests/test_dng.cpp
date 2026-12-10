// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The DNG still writer's tests: stills written (lossless and uncompressed, 10 to 16 bits, from a
// buffer with a row stride, every CFA) and read back by a small TIFF reader here: the tags'
// values, the strip decoded (liblj92's decoders, or unpacked) to exactly the frame's values, the
// GainMap opcodes' maps. With an output directory, the files are left there (tools/dngcheck.sh
// reads them with LibRaw).
#include "color/white_balance.h"
#include "dng/dng_reader.h"
#include "dng/dng_writer.h"
#include "lj92.h"
#include "mlv/mlv_blocks.h"
#include "synth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <random>
#include <string>
#include <vector>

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

struct Tag {
    uint16_t type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> data;
    uint32_t U(size_t i = 0) const {
        if (type == 3) {
            uint16_t v;
            std::memcpy(&v, data.data() + i * 2, 2);
            return v;
        }
        uint32_t v;
        std::memcpy(&v, data.data() + i * 4, 4);
        return v;
    }
    int32_t S(size_t i) const { return int32_t(U(i)); }
};
using Ifd = std::map<uint16_t, Tag>;

bool ReadIfd(const std::vector<uint8_t>& f, uint32_t at, Ifd& out) {
    static const int sizes[13] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
    if (at + 2 > f.size()) return false;
    uint16_t n;
    std::memcpy(&n, f.data() + at, 2);
    for (int i = 0; i < n; ++i) {
        const uint8_t* e = f.data() + at + 2 + i * 12;
        uint16_t tag;
        Tag t;
        std::memcpy(&tag, e, 2);
        std::memcpy(&t.type, e + 2, 2);
        std::memcpy(&t.count, e + 4, 4);
        if (t.type == 0 || t.type > 12) return false;
        const size_t bytes = size_t(sizes[t.type]) * t.count;
        uint32_t off = at + 2 + i * 12 + 8;
        if (bytes > 4) std::memcpy(&off, e + 8, 4);
        if (off + bytes > f.size()) return false;
        t.data.assign(f.data() + off, f.data() + off + bytes);
        out[tag] = std::move(t);
    }
    return true;
}

uint32_t BE32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

// IFD0's entry for `tag` made a double (type 12) of value `v`, stored past the end; false if none
bool AsDouble(std::vector<uint8_t>& f, uint16_t tag, double v) {
    uint32_t at;
    std::memcpy(&at, f.data() + 4, 4);
    uint16_t n;
    std::memcpy(&n, f.data() + at, 2);
    for (int i = 0; i < n; ++i) {
        uint8_t* e = f.data() + at + 2 + i * 12;
        uint16_t t;
        std::memcpy(&t, e, 2);
        if (t != tag) continue;
        const uint16_t type = 12;
        const uint32_t count = 1, off = uint32_t(f.size());
        std::memcpy(e + 2, &type, 2);
        std::memcpy(e + 4, &count, 4);
        std::memcpy(e + 8, &off, 4);
        uint8_t b[8];
        std::memcpy(b, &v, 8);
        f.insert(f.end(), b, b + 8);
        return true;
    }
    return false;
}

// A damaged file's numbers out of any integer's range (a double too large, NaN, below 0):
// refused or clamped, never converted out of range (undefined: UBSan's float-cast-overflow)
void Damaged(const std::vector<uint8_t>& file) {
    std::string error;
    dng::RawStill r;
    for (double v : {1e30, -1.0, std::nan("")}) {
        for (uint16_t tag : {256, 258, 273, 279}) {   // (width, bits, the strip's place and length)
            std::vector<uint8_t> f = file;
            CHECK(AsDouble(f, tag, v));
            CHECK(!dng::readStill(f.data(), f.size(), r, &error));
        }
        for (uint16_t tag : {50717, 50778, 274}) {   // (white level, illuminant, orientation: read anyway)
            std::vector<uint8_t> f = file;
            CHECK(AsDouble(f, tag, v));
            CHECK(dng::readStill(f.data(), f.size(), r, &error));
            CHECK(r.frame.white >= 1 && r.frame.white <= 65535);
        }
    }
}

void Check(const std::string& dir, int bits, uint32_t cfa, bool lossless, size_t padding, int orientation) {
    const int w = 320, h = 240;
    const size_t stride = w + padding;
    std::mt19937 rng(uint32_t(bits * 7 + padding));
    std::vector<uint16_t> buf(stride * h, 0xFFFF);
    const int black = 64;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            // smooth with noise, every value in range, some clipped
            int v = black + (x * 3 + y * 2) % ((1 << bits) - black) + int(rng() % 9) - 4;
            if ((x / 40 + y / 30) % 5 == 0) v = (1 << bits) - 1;
            buf[size_t(y) * stride + x] = uint16_t(std::clamp(v, 0, (1 << bits) - 1));
        }
    PhoneCamera cam = synthCamera();
    cam.software = "MLVCam test";
    PhoneFrame fr = synthFrameMeta(3, true);
    fr.white = float((1 << bits) - 1);
    dng::Still s;
    s.data = buf.data();
    s.width = w;
    s.height = h;
    s.stride = stride;
    s.bits = bits;
    s.cfa = cfa;
    s.camera = &cam;
    s.frame = &fr;
    s.orientation = orientation;
    s.unixSeconds = 1796000000;  // 2026-11-30 00:53:20
    s.lossless = lossless;
    const std::string path = dir + "/still_" + std::to_string(bits) + (lossless ? "_lj" : "_raw") + "_" +
                             std::to_string(cfa & 0xFF) + std::to_string((cfa >> 8) & 0xFF) + ".dng";
    std::string error;
    uint64_t bytes = 0;
    if (!dng::writeStill(path, s, &error, &bytes)) {
        std::fprintf(stderr, "write %s: %s\n", path.c_str(), error.c_str());
        ++failures;
        return;
    }
    std::vector<uint8_t> f(bytes);
    FILE* fp = std::fopen(path.c_str(), "rb");
    CHECK(fp && std::fread(f.data(), 1, f.size(), fp) == f.size());
    if (fp) std::fclose(fp);
    CHECK(!std::filesystem::exists(path + ".tmp"));
    CHECK(f[0] == 'I' && f[1] == 'I' && f[2] == 42);
    uint32_t at;
    std::memcpy(&at, f.data() + 4, 4);
    Ifd ifd, exif;
    CHECK(ReadIfd(f, at, ifd));
    CHECK(ifd[256].U() == uint32_t(w) && ifd[257].U() == uint32_t(h) && ifd[258].U() == uint32_t(bits));
    CHECK(ifd[259].U() == (lossless ? 7u : 1u));
    CHECK(ifd[262].U() == 32803);
    CHECK(ifd[274].U() == uint32_t(dng::tiffOrientation(orientation)));
    CHECK(ifd[33422].count == 4 && std::memcmp(ifd[33422].data.data(), &cfa, 4) == 0);
    CHECK(ifd[50714].count == 4 && ifd[50714].S(2) == 6425 && ifd[50714].S(3) == 100);   // 64.25
    CHECK(ifd[50717].U() == uint32_t((1 << bits) - 1));
    CHECK(ifd[50721].S(0) == 7231 && ifd[50722].S(0) == 6142 && ifd[50964].S(0) == 6461);
    CHECK(ifd[50778].U() == 17 && ifd[50779].U() == 21);
    CHECK(ifd[50728].S(0) == 503 && ifd[50728].S(1) == 1000);
    CHECK(ifd.count(51041) && ifd[51041].count == 6);
    // the GainMaps: four, each a whole map; position (0,1)'s plane per the CFA
    {
        const Tag& op = ifd[51009];
        CHECK(op.data.size() > 4 && BE32(op.data.data()) == 4);
        size_t p = 4;
        for (int k = 0; k < 4 && p + 16 <= op.data.size(); ++k) {
            CHECK(BE32(&op.data[p]) == 9);
            const uint32_t len = BE32(&op.data[p + 12]);
            const uint8_t* q = &op.data[p + 16];
            CHECK(BE32(q) == uint32_t(k / 2) && BE32(q + 4) == uint32_t(k % 2));
            CHECK(BE32(q + 32) == fr.mapHeight && BE32(q + 36) == fr.mapWidth);
            const uint8_t colour = uint8_t(cfa >> (8 * k));
            const int plane = colour == 0 ? 0 : colour == 2 ? 3 : k < 2 ? 1 : 2;
            uint32_t g0b = BE32(q + 76);
            float g0;
            std::memcpy(&g0, &g0b, 4);
            CHECK(g0 == fr.shading[size_t(plane) * fr.mapWidth * fr.mapHeight]);
            p += 16 + len;
        }
        CHECK(p == op.data.size());
    }
    CHECK(ReadIfd(f, ifd[34665].U(), exif));
    CHECK(exif[33434].U(0) == 1 && exif[33434].U(1) == 100);   // 1/100 s
    CHECK(exif[34855].U() == 103);
    CHECK(std::string(reinterpret_cast<const char*>(exif[36867].data.data())) == "2026:11:30 00:53:20");

    // the strip: exactly the frame's values
    const uint32_t offset = ifd[273].U(), size = ifd[279].U();
    CHECK(offset + size == f.size());
    std::vector<uint16_t> got(size_t(w) * h);
    if (lossless) {
        std::vector<uint8_t> copy(f.begin() + offset, f.end());
        ::lj92 dec = nullptr;
        int jw = 0, jh = 0, jb = 0, comps = 0;
        CHECK(lj92_open(&dec, copy.data(), int(copy.size()), &jw, &jh, &jb, &comps) == LJ92_ERROR_NONE);
        CHECK(comps == 2 && jw * comps == w && jh == h && jb == bits);   // Adobe's layout
        if (dec) {
            CHECK(lj92_decode(dec, got.data(), w * h, 0, nullptr, 0) == LJ92_ERROR_NONE);
            lj92_close(dec);
        }
    } else {
        const size_t rowBytes = (size_t(w) * bits + 7) / 8;
        CHECK(size == rowBytes * h);
        for (int y = 0; y < h; ++y) {
            const uint8_t* row = f.data() + offset + y * rowBytes;
            if (bits == 16) {
                std::memcpy(&got[size_t(y) * w], row, size_t(w) * 2);
                continue;
            }
            uint64_t acc = 0;
            int have = 0;
            size_t b = 0;
            for (int x = 0; x < w; ++x) {
                while (have < bits) acc = acc << 8 | row[b++], have += 8;
                have -= bits;
                got[size_t(y) * w + x] = uint16_t((acc >> have) & ((1u << bits) - 1));
            }
        }
    }
    bool same = true;
    for (int y = 0; y < h && same; ++y) same = std::memcmp(&got[size_t(y) * w], &buf[size_t(y) * stride], size_t(w) * 2) == 0;
    CHECK(same);

    // read back by dng_reader (the player's): any Bayer pattern read from its red (RGGB, a row or
    // column fewer each side); the values, the metadata (black levels' places, maps' greens moved)
    dng::RawStill r;
    const bool read = dng::readStill(f.data(), f.size(), r, &error);
    CHECK(read);
    if (!read) return;
    int red = 0;
    while (uint8_t(cfa >> (8 * red)) != 0) ++red;
    const int rx = red & 1, ry = red >> 1, rw = w - 2 * rx, rh = h - 2 * ry;
    static const char* const names[] = {"RGGB", "GRBG", "GBRG", "BGGR"};
    CHECK(r.pattern == names[red] && r.fileWidth == w && r.fileHeight == h);
    CHECK(r.width == rw && r.height == rh && r.bits == bits && r.rotation == orientation);
    CHECK(r.camera.activeArray[2] == rw && r.camera.activeArray[3] == rh && r.camera.storedCfa == MLV_CFA_RGGB);
    same = r.raw.size() == size_t(rw) * rh;
    for (int y = 0; y < rh && same; ++y)
        same = std::memcmp(&r.raw[size_t(y) * rw], &buf[size_t(y + ry) * stride + rx], size_t(rw) * 2) == 0;
    CHECK(same);
    for (int i = 0; i < 4; ++i) CHECK(std::fabs(r.frame.black[i] - fr.black[(((i >> 1) + ry) & 1) * 2 + (((i & 1) + rx) & 1)]) < 0.01f);
    CHECK(r.frame.white == fr.white);
    for (int i = 0; i < 3; ++i) CHECK(r.frame.asShotNeutral[i] == fr.asShotNeutral[i]);
    for (int i = 0; i < 9; ++i) CHECK(r.camera.colorMatrix1[i] == cam.colorMatrix1[i] && r.camera.forward1[i] == cam.forward1[i]);
    CHECK(r.camera.flags == cam.flags && r.camera.illuminant1 == cam.illuminant1 && r.camera.illuminant2 == cam.illuminant2);
    CHECK((r.frame.flags & PhoneFrame::kShading) == (fr.flags & PhoneFrame::kShading));
    std::vector<float> maps = fr.shading;   // (the greens' planes: the red rows' first)
    if (ry && !maps.empty()) {
        const size_t plane = size_t(fr.mapWidth) * fr.mapHeight;
        std::swap_ranges(maps.begin() + plane, maps.begin() + 2 * plane, maps.begin() + 2 * plane);
    }
    CHECK(r.frame.mapWidth == fr.mapWidth && r.frame.mapHeight == fr.mapHeight && r.frame.shading == maps);
    // the file's information: names, compression, EXIF's exposure
    CHECK(r.compression == (lossless ? 7 : 1));
    CHECK(r.make == (cam.manufacturer.empty() ? "Android" : cam.manufacturer) && r.software == cam.software);
    CHECK(r.dateTime.size() == 19);
    CHECK(fr.iso <= 0 || r.iso == fr.iso);
    CHECK(fr.exposureTime <= 0 || std::fabs(r.exposureTime - fr.exposureTime / 1e9) < fr.exposureTime / 1e9 * 0.02);
    // the tags only: the same, no pixels
    dng::RawStill t;
    CHECK(dng::readStill(f.data(), f.size(), t, &error, false));
    CHECK(t.raw.empty() && t.width == rw && t.fileWidth == w && t.iso == r.iso && t.frame.white == r.frame.white);
    if (bits == 12 && !lossless) Damaged(f);
}

}  // namespace

// White balance by temperature: the locus against known points, a camera's neutral back to its
// temperature, warm light redder than cool (a two-illuminant camera: standard A and D65)
void WhiteBalance() {
    auto near = [](double a, double b, double tol) { return std::fabs(a - b) <= tol; };
    const auto a = color::planckXy(2856), d = color::planckXy(6504);
    CHECK(near(a[0], 0.4476, 0.001) && near(a[1], 0.4074, 0.001));
    CHECK(near(d[0], 0.3135, 0.001) && near(d[1], 0.3236, 0.001));
    PhoneCamera c;
    const int m1[9] = {7234, -1413, -600, -3631, 11150, 2850, -382, 1335, 6437};   // (standard A)
    const int m2[9] = {6722, -635, -963, -4287, 12460, 2028, -908, 2162, 5668};    // (D65)
    for (int i = 0; i < 9; ++i) {
        c.colorMatrix1[i] = {m1[i], 10000};
        c.colorMatrix2[i] = {m2[i], 10000};
    }
    c.illuminant1 = 17;
    c.illuminant2 = 21;
    c.flags = PhoneCamera::kIlluminant2;
    bool ok = true;
    for (double t : {2000.0, 2500.0, 3200.0, 4300.0, 5600.0, 6500.0, 8000.0, 10000.0, 14000.0}) {
        const auto n = color::neutralAt(c, t);
        const double back = color::kelvinOf(c, n.data());
        if (!near(back, t, t * 0.002)) {
            std::fprintf(stderr, "white balance: %.0f K came back %.1f K\n", t, back);
            ok = false;
        }
    }
    CHECK(ok);
    // (off the locus: temperature and tint back; magenta: less green in the neutral's ratios)
    for (double t : {2800.0, 5000.0, 9000.0})
        for (double tint : {-40.0, -8.0, 12.0, 45.0}) {
            const auto n = color::neutralAt(c, t, tint);
            const auto back = color::temperatureOf(c, n.data());
            if (!near(back.kelvin, t, t * 0.003) || !near(back.tint, tint, 0.3)) {
                std::fprintf(stderr, "white balance: %.0f K tint %+.0f came back %.1f K tint %+.2f\n", t, tint, back.kelvin, back.tint);
                ok = false;
            }
        }
    CHECK(ok);
    // (a calibration whose neutrals go negative along the search: a temperature, or none, never NaN)
    {
        PhoneCamera odd;
        const int m[9] = {-10000, 0, 0, 0, 10000, 0, 0, 0, 10000};   // (red's negative: its log NaN)
        for (int i = 0; i < 9; ++i) odd.colorMatrix1[i] = {m[i], 10000};
        odd.illuminant1 = 21;
        const double n[3] = {0.5, 1, 0.7};
        const auto t = color::temperatureOf(odd, n);
        CHECK(std::isfinite(t.kelvin) && std::isfinite(t.tint));
        CHECK(std::isfinite(color::kelvinOf(odd, n)));
    }
    const auto magenta = color::neutralAt(c, 5000, 30), green = color::neutralAt(c, 5000, -30);
    CHECK(magenta[0] > green[0] && magenta[2] > green[2]);   // (magenta light: R and B up against G)
    const auto warm = color::neutralAt(c, 3000), cool = color::neutralAt(c, 7500);
    CHECK(warm[1] == 1 && warm[0] / warm[2] > cool[0] / cool[2]);
    const double none[3] = {0, 1, 1};
    CHECK(color::kelvinOf(c, none) == 0);
    // (forward matrices: sRGB's D65 primaries through them; none: refused)
    double m[9];
    CHECK(!color::cameraToSrgb(c, 5000, m));
    const int fm[9] = {7976, 1351, 316, 2880, 7118, 2, 0, 0, 8251};   // (D50 XYZ of sRGB-like primaries)
    for (int i = 0; i < 9; ++i) c.forward1[i] = c.forward2[i] = {fm[i], 10000};
    c.flags |= PhoneCamera::kForward;
    CHECK(color::cameraToSrgb(c, 5000, m));
    // (a white-balanced white, (1, 1, 1), stays about white)
    const double w0 = m[0] + m[1] + m[2], w1 = m[3] + m[4] + m[5], w2 = m[6] + m[7] + m[8];
    CHECK(near(w0, 1, 0.03) && near(w1, 1, 0.03) && near(w2, 1, 0.03));
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "test-out";
    std::filesystem::create_directories(dir);
    for (int bits : {10, 12, 14, 16})
        for (bool lossless : {true, false}) Check(dir, bits, MLV_CFA_RGGB, lossless, bits == 12 ? 37 : 0, 90);
    for (uint32_t cfa : {MLV_CFA_GRBG, MLV_CFA_GBRG, MLV_CFA_BGGR}) Check(dir, 10, cfa, true, 8, 0);
    CHECK(dng::tiffOrientation(0) == 1 && dng::tiffOrientation(90) == 6 && dng::tiffOrientation(180) == 3 &&
          dng::tiffOrientation(270) == 8 && dng::tiffOrientation(-90) == 8);
    WhiteBalance();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all DNG tests passed\n");
    return 0;
}
