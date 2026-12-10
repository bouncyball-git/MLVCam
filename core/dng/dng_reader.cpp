// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "dng/dng_reader.h"

#include "lj92/lj92_decoder.h"
#include "mlv/mlv_blocks.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace mlvcam::dng {
namespace {

enum Type : uint16_t { kByte = 1, kAscii = 2, kShort = 3, kLong = 4, kRational = 5, kUndefined = 7, kSRational = 10, kDouble = 12 };

size_t TypeSize(uint16_t t) {
    switch (t) {
        case kByte: case kAscii: case kUndefined: return 1;
        case kShort: return 2;
        case kLong: return 4;
        case kRational: case kSRational: case kDouble: return 8;
        default: return 0;
    }
}

struct Entry {
    uint16_t type = 0;
    uint32_t count = 0;
    const uint8_t* data = nullptr;   // (in the file: inline or at its offset)
};

template <typename T>
T Le(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
float BeF32(const uint8_t* p) {
    const uint32_t b = Be32(p);
    float v;
    std::memcpy(&v, &b, 4);
    return v;
}

// An entry's i-th value as a number (shorts, longs, rationals)
double Value(const Entry& e, uint32_t i) {
    if (i >= e.count) return 0;
    switch (e.type) {
        case kByte: return e.data[i];
        case kShort: return Le<uint16_t>(e.data + i * 2);
        case kLong: return Le<uint32_t>(e.data + i * 4);
        case kRational: {
            const uint32_t d = Le<uint32_t>(e.data + i * 8 + 4);
            return d ? double(Le<uint32_t>(e.data + i * 8)) / d : 0;
        }
        case kSRational: {
            const int32_t d = Le<int32_t>(e.data + i * 8 + 4);
            return d ? double(Le<int32_t>(e.data + i * 8)) / d : 0;
        }
        case kDouble: return Le<double>(e.data + i * 8);
        default: return 0;
    }
}

// A rational as stored (signed or not: num and den kept as written)
Rational RationalAt(const Entry& e, uint32_t i) {
    if (i >= e.count || (e.type != kRational && e.type != kSRational)) return {0, 1};
    return {Le<int32_t>(e.data + i * 8), Le<int32_t>(e.data + i * 8 + 4)};
}

bool Matrix(const std::map<uint16_t, Entry>& tags, uint16_t tag, Rational* m) {
    auto it = tags.find(tag);
    if (it == tags.end() || it->second.count != 9) return false;
    for (uint32_t i = 0; i < 9; ++i) m[i] = RationalAt(it->second, i);
    return true;
}

// OpcodeList2's GainMaps (dng_writer's: one a CFA position, the whole image) into the frame's
// four planes (R, the red rows' green, the blue rows' green, B); `redRow`: the file's red's (0, 1)
bool GainMaps(const uint8_t* p, size_t n, uint32_t cfa, uint32_t redRow, PhoneFrame& f) {
    if (n < 4) return false;
    const uint32_t count = Be32(p);
    size_t at = 4;
    int found = 0;
    for (uint32_t k = 0; k < count; ++k) {
        if (at + 16 > n) return false;
        const uint32_t id = Be32(p + at), bytes = Be32(p + at + 12);
        at += 16;
        if (at + bytes > n) return false;
        if (id == 9 && bytes >= 76) {
            const uint8_t* q = p + at;
            const uint32_t top = Be32(q), left = Be32(q + 4);
            const uint32_t planes = Be32(q + 20), mapV = Be32(q + 32), mapH = Be32(q + 36);
            const uint32_t mapPlanes = Be32(q + 72);
            if (top > 1 || left > 1 || planes != 1 || mapPlanes != 1 || mapV < 2 || mapH < 2 || mapV > 1024 || mapH > 1024 ||
                bytes < 76 + size_t(mapV) * mapH * 4)
                return false;
            if (!found) {
                f.mapWidth = uint16_t(mapH);
                f.mapHeight = uint16_t(mapV);
                f.shading.assign(size_t(mapV) * mapH * 4, 1.0f);
            } else if (f.mapWidth != mapH || f.mapHeight != mapV) {
                return false;
            }
            const uint8_t colour = uint8_t(cfa >> (8 * (top * 2 + left)));
            const int plane = colour == 0 ? 0 : colour == 2 ? 3 : top == redRow ? 1 : 2;
            float* g = f.shading.data() + size_t(plane) * mapV * mapH;
            for (size_t i = 0; i < size_t(mapV) * mapH; ++i) g[i] = BeF32(q + 76 + i * 4);
            ++found;
        }
        at += bytes;
    }
    if (found == 4) f.flags |= PhoneFrame::kShading;
    else f.shading.clear(), f.mapWidth = f.mapHeight = 0;
    return true;
}

// A directory's entries (little-endian), by tag; false if it runs past the end
bool ReadIfd(const uint8_t* data, size_t size, uint32_t at, std::map<uint16_t, Entry>& tags) {
    if (size_t(at) + 2 > size) return false;
    const uint16_t n = Le<uint16_t>(data + at);
    if (size_t(at) + 2 + size_t(n) * 12 > size) return false;
    for (uint16_t i = 0; i < n; ++i) {
        const uint8_t* p = data + at + 2 + size_t(i) * 12;
        Entry e;
        e.type = Le<uint16_t>(p + 2);
        e.count = Le<uint32_t>(p + 4);
        const size_t bytes = TypeSize(e.type) * e.count;
        if (!TypeSize(e.type)) continue;
        if (bytes <= 4) {
            e.data = p + 8;
        } else {
            const uint32_t off = Le<uint32_t>(p + 8);
            if (off > size || bytes > size - off) return false;
            e.data = data + off;
        }
        tags[Le<uint16_t>(p)] = e;
    }
    return true;
}

// A file's number taken as a whole number in [lo, hi], else `bad` (a damaged file's: NaN, out of
// range; converted as it was, undefined)
double InRange(double v, double lo, double hi, double bad) { return v >= lo && v <= hi ? v : bad; }

std::string Text(const std::map<uint16_t, Entry>& tags, uint16_t tag) {
    auto it = tags.find(tag);
    if (it == tags.end() || it->second.type != kAscii) return {};
    return std::string(reinterpret_cast<const char*>(it->second.data), strnlen(reinterpret_cast<const char*>(it->second.data), it->second.count));
}

}  // namespace

bool readStill(const uint8_t* data, size_t size, RawStill& out, std::string* error, bool pixels) {
    auto fail = [&](const char* what) {
        if (error) *error = what;
        return false;
    };
    if (size < 8 || data[0] != 'I' || data[1] != 'I' || Le<uint16_t>(data + 2) != 42) return fail("not a little-endian TIFF");
    std::map<uint16_t, Entry> tags;
    if (!ReadIfd(data, size, Le<uint32_t>(data + 4), tags)) return fail("IFD0 cut short");
    auto num = [&](uint16_t tag, double fallback = 0) {
        auto it = tags.find(tag);
        return it == tags.end() ? fallback : Value(it->second, 0);
    };
    if (!tags.count(50706)) return fail("not a DNG");
    if (num(262) != 32803) return fail("not a CFA image in IFD0");
    const int w = int(InRange(num(256), 0, 20000, 0)), h = int(InRange(num(257), 0, 20000, 0));
    const int bits = int(InRange(num(258), 0, 16, 0)), compression = int(InRange(num(259), 0, 65535, 0));
    if (w < 2 || h < 2 || (w & 1) || (h & 1) || w > 20000 || h > 20000 || bits < 8 || bits > 16) return fail("an image not read here");
    if (!tags.count(273) || !tags.count(279) || tags.at(273).count != 1 || tags.at(279).count != 1)
        return fail("not one strip");
    // CFA: a Bayer pattern (2x2: a red, a blue across from it, two greens); read from its red, so
    // RGGB as the renderer takes it: (rx, ry) its red's place, a row or column fewer each side
    uint32_t fileCfa = 0, rx = 0, ry = 0;
    {
        auto it = tags.find(33422);
        if (it == tags.end() || it->second.count != 4) return fail("no CFA pattern");
        if (auto r = tags.find(33421); r != tags.end() && (Value(r->second, 0) != 2 || Value(r->second, 1) != 2))
            return fail("not a 2x2 CFA");
        const uint8_t* c = it->second.data;
        int red = -1;
        for (int k = 0; k < 4; ++k) {
            if (c[k] > 2) return fail("not a red, green, blue CFA");
            fileCfa |= uint32_t(c[k]) << (8 * k);
            if (c[k] == 0) red = k;
        }
        if (red < 0 || c[3 - red] != 2 || c[red ^ 1] != 1 || c[red ^ 2] != 1) return fail("not a Bayer pattern");
        rx = uint32_t(red & 1), ry = uint32_t(red >> 1);
        static const char names[] = "RGB";
        for (int k = 0; k < 4; ++k) out.pattern += names[c[k]];
    }
    const uint32_t cfa = MLV_CFA_RGGB;
    const double stripAt = num(273), stripBytes = num(279);
    if (!(stripAt >= 0 && stripBytes >= 0 && stripAt <= double(size) && stripBytes <= double(size) - stripAt))
        return fail("the image past the end");
    const size_t offset = size_t(stripAt), length = size_t(stripBytes);
    const uint8_t* image = data + offset;

    out.fileWidth = w;
    out.fileHeight = h;
    out.width = w - (rx ? 2 : 0);
    out.height = h - (ry ? 2 : 0);
    out.bits = bits;
    out.compression = compression;
    if (compression != 7 && compression != 1) return fail("a compression not read here");
    if (!pixels) {
        out.raw.clear();
    } else if (out.raw.assign(size_t(w) * h, 0); compression == 7) {
        lj92::StreamInfo si;
        if (!lj92::streamInfo(image, length, &si) || size_t(si.width) * si.components != size_t(w) || si.height != h)
            return fail("a lossless JPEG not read here");
        if (!lj92::decode(image, length, out.raw.data(), out.raw.size())) return fail("the lossless JPEG doesn't decode");
    } else if (compression == 1) {
        if (bits == 16) {
            if (length < size_t(w) * h * 2) return fail("the image cut short");
            std::memcpy(out.raw.data(), image, size_t(w) * h * 2);
        } else {
            const size_t rowBytes = (size_t(w) * bits + 7) / 8;
            if (length < rowBytes * h) return fail("the image cut short");
            for (int y = 0; y < h; ++y) {
                const uint8_t* src = image + size_t(y) * rowBytes;
                uint16_t* dst = out.raw.data() + size_t(y) * w;
                uint64_t acc = 0;
                int have = 0;
                for (int x = 0; x < w; ++x) {
                    while (have < bits) acc = acc << 8 | *src++, have += 8;
                    have -= bits;
                    dst[x] = uint16_t((acc >> have) & ((1u << bits) - 1));
                }
            }
        }
    } else {
        return fail("a compression not read here");
    }
    if (pixels && (rx || ry)) {   // (from the red on: each row moved up and left in place)
        const int ow = out.width, oh = out.height;
        for (int y = 0; y < oh; ++y)
            std::memmove(out.raw.data() + size_t(y) * ow, out.raw.data() + size_t(y + ry) * w + rx, size_t(ow) * 2);
        out.raw.resize(size_t(ow) * oh);
    }

    // the metadata (as read from the red: the black levels' places moved with it)
    PhoneCamera& c = out.camera;
    PhoneFrame& f = out.frame;
    c.sensorCfa = c.storedCfa = cfa;
    c.activeArray[0] = c.activeArray[1] = 0, c.activeArray[2] = out.width, c.activeArray[3] = out.height;
    std::memcpy(c.recordedArea, c.activeArray, sizeof c.recordedArea);
    if (!Matrix(tags, 50721, c.colorMatrix1)) return fail("no colour matrix");
    if (Matrix(tags, 50722, c.colorMatrix2) && tags.count(50779)) c.flags |= PhoneCamera::kIlluminant2;
    if (Matrix(tags, 50723, c.calibration1)) {
        c.flags |= PhoneCamera::kCalibration;
        Matrix(tags, 50724, c.calibration2);
    }
    if (Matrix(tags, 50964, c.forward1)) {
        c.flags |= PhoneCamera::kForward;
        Matrix(tags, 50965, c.forward2);
    }
    c.illuminant1 = uint16_t(InRange(num(50778, 21), 0, 65535, 21));
    c.illuminant2 = uint16_t(InRange(num(50779, 0), 0, 65535, 0));
    const double white = num(50717, (1 << bits) - 1);
    f.white = float(std::isnan(white) ? (1 << bits) - 1 : std::clamp(white, 1.0, 65535.0));
    c.whiteLevel = uint16_t(f.white);
    if (auto it = tags.find(50714); it != tags.end()) {
        // per CFA position (a 2x2 repeat), or one for all
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t at = (((i >> 1) + ry) & 1) * 2 + (((i & 1) + rx) & 1);   // (i's place in the file)
            f.black[i] = float(InRange(Value(it->second, it->second.count >= 4 ? at : 0), 0, 65535, 0));
        }
    }
    if (auto it = tags.find(50728); it != tags.end() && it->second.count == 3)
        for (uint32_t i = 0; i < 3; ++i) f.asShotNeutral[i] = RationalAt(it->second, i);
    if (auto it = tags.find(51009); it != tags.end() && it->second.type == kUndefined)
        GainMaps(it->second.data, it->second.count, fileCfa, ry, f);   // (a list not read: no shading, still shown)
    out.make = Text(tags, 271);
    out.model = Text(tags, 272);
    out.software = Text(tags, 305);
    out.dateTime = Text(tags, 306);
    if (auto it = tags.find(34665); it != tags.end()) {
        std::map<uint16_t, Entry> exif;
        const double exifAt = InRange(Value(it->second, 0), 0, double(size), double(size));   // (past the end: none)
        if (exifAt < double(size) && ReadIfd(data, size, uint32_t(exifAt), exif)) {
            auto at = [&](uint16_t tag) { auto e = exif.find(tag); return e == exif.end() ? 0.0 : Value(e->second, 0); };
            out.exposureTime = at(33434);
            out.fNumber = at(33437);
            out.iso = int(InRange(at(34855), 0, 1e9, 0));
            out.focalLength = at(37386);
        }
    }
    switch (int(InRange(num(274, 1), 0, 65535, 1))) {
        case 6: out.rotation = 90; break;
        case 3: out.rotation = 180; break;
        case 8: out.rotation = 270; break;
        default: out.rotation = 0;
    }
    return true;
}

}  // namespace mlvcam::dng
