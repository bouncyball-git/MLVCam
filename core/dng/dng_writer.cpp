// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "dng/dng_writer.h"

#include "lj92/lj92_encoder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace mlvcam::dng {
namespace {

enum Type : uint16_t { kByte = 1, kAscii = 2, kShort = 3, kLong = 4, kRational = 5, kUndefined = 7, kSRational = 10, kDouble = 12 };

// A TIFF directory under construction (MLVRaw Lab's dng_core.h): entries, laid out by Write()
class Directory {
public:
    void Add(uint16_t tag, Type type, uint32_t count, const void* data, size_t bytes) {
        const auto* p = static_cast<const uint8_t*>(data);
        entries_.push_back({tag, type, count, std::vector<uint8_t>(p, p + bytes)});
    }
    void Short(uint16_t tag, uint16_t v) { Add(tag, kShort, 1, &v, 2); }
    void Shorts(uint16_t tag, std::initializer_list<uint16_t> v) { Add(tag, kShort, uint32_t(v.size()), v.begin(), v.size() * 2); }
    void Long(uint16_t tag, uint32_t v) { Add(tag, kLong, 1, &v, 4); }
    void Longs(uint16_t tag, std::initializer_list<uint32_t> v) { Add(tag, kLong, uint32_t(v.size()), v.begin(), v.size() * 4); }
    void Bytes(uint16_t tag, const uint8_t* v, size_t n) { Add(tag, kByte, uint32_t(n), v, n); }
    void Ascii(uint16_t tag, const std::string& s) { Add(tag, kAscii, uint32_t(s.size() + 1), s.c_str(), s.size() + 1); }
    void Rationals(uint16_t tag, Type type, const int32_t* pairs, size_t n) { Add(tag, type, uint32_t(n), pairs, n * 8); }
    void Matrix(uint16_t tag, const Rational* m) {
        int32_t v[18];
        for (int i = 0; i < 9; ++i) v[i * 2] = m[i].num, v[i * 2 + 1] = m[i].den ? m[i].den : 1;
        Rationals(tag, kSRational, v, 9);
    }
    void SetLong(uint16_t tag, uint32_t v) {
        for (auto& e : entries_)
            if (e.tag == tag) std::memcpy(e.data.data(), &v, 4);
    }
    size_t TableSize() const { return 2 + entries_.size() * 12 + 4; }
    size_t DataSize() const {
        size_t n = 0;
        for (const auto& e : entries_)
            if (e.data.size() > 4) n += (e.data.size() + 1) & ~size_t(1);
        return n;
    }
    void Write(std::vector<uint8_t>& out, size_t tableAt, size_t dataAt) {
        std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.tag < b.tag; });
        uint8_t* p = out.data() + tableAt;
        const uint16_t count = uint16_t(entries_.size());
        std::memcpy(p, &count, 2);
        p += 2;
        for (const auto& e : entries_) {
            std::memcpy(p, &e.tag, 2);
            std::memcpy(p + 2, &e.type, 2);
            std::memcpy(p + 4, &e.count, 4);
            std::memset(p + 8, 0, 4);
            if (e.data.size() <= 4) {
                std::memcpy(p + 8, e.data.data(), e.data.size());
            } else {
                const uint32_t offset = uint32_t(dataAt);
                std::memcpy(p + 8, &offset, 4);
                std::memcpy(out.data() + dataAt, e.data.data(), e.data.size());
                dataAt += (e.data.size() + 1) & ~size_t(1);
            }
            p += 12;
        }
        std::memset(p, 0, 4);  // no next IFD
    }

private:
    struct Entry {
        uint16_t tag;
        Type type;
        uint32_t count;
        std::vector<uint8_t> data;
    };
    std::vector<Entry> entries_;
};

bool Given(const Rational* m) {
    for (int i = 0; i < 9; ++i)
        if (m[i].num && m[i].den) return true;
    return false;
}

void RationalOf(double v, int32_t den, int32_t* out) {
    out[0] = int32_t(std::lround(v * den));
    out[1] = den;
}

// An exposure time as cameras write it: 1/n under a second, else tenths
void ExposureRational(double seconds, int32_t* out) {
    if (seconds < 1) {
        const double n = 1 / seconds;
        if (std::fabs(n - std::round(n)) < 0.01) {
            out[0] = 1, out[1] = int32_t(std::lround(n));
            return;
        }
        RationalOf(seconds, 1000000, out);
        return;
    }
    RationalOf(seconds, 10, out);
}

std::string DateTimeText(int64_t seconds) {
    if (seconds <= 0) return "0000:00:00 00:00:00";
    // days since 1970 to a civil date (H. Hinnant's algorithm)
    int64_t z = seconds / 86400 + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = unsigned(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const int d = int(doy - (153 * mp + 2) / 5 + 1), m = int(mp < 10 ? mp + 3 : mp - 9);
    const int y = int(int64_t(yoe) + era * 400 + (m <= 2));
    const int64_t s = seconds % 86400;
    char text[32];
    std::snprintf(text, sizeof text, "%04d:%02d:%02d %02d:%02d:%02d", y, m, d, int(s / 3600), int(s / 60 % 60), int(s % 60));
    return text;
}

// OpcodeList2: a GainMap (opcode 9) for each CFA position of the 2x2 cell, its channel's gains
// (Android's: R, the even rows' green, the odd rows' green, B) on Android's grid: the map's
// points from corner to corner of the image (as Android's DngCreator writes it). Big-endian.
std::vector<uint8_t> GainMaps(const PhoneFrame& f, int width, int height, uint32_t cfa) {
    std::vector<uint8_t> out;
    auto u32 = [&](uint32_t v) { for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s)); };
    auto f64 = [&](double v) {
        uint64_t b;
        std::memcpy(&b, &v, 8);
        for (int s = 56; s >= 0; s -= 8) out.push_back(uint8_t(b >> s));
    };
    auto f32 = [&](float v) {
        uint32_t b;
        std::memcpy(&b, &v, 4);
        u32(b);
    };
    const int w = f.mapWidth, h = f.mapHeight;
    u32(4);
    for (int dy = 0; dy < 2; ++dy)
        for (int dx = 0; dx < 2; ++dx) {
            const uint8_t colour = uint8_t(cfa >> (8 * (dy * 2 + dx)));  // 0 R, 1 G, 2 B
            const int plane = colour == 0 ? 0 : colour == 2 ? 3 : dy == 0 ? 1 : 2;
            u32(9);                                // GainMap
            u32(0x01030000);                       // DNG 1.3
            u32(0);                                // not optional
            u32(uint32_t(76 + w * h * 4));         // its parameters' bytes
            u32(uint32_t(dy)), u32(uint32_t(dx)), u32(uint32_t(height)), u32(uint32_t(width));  // Top, Left, Bottom, Right
            u32(0), u32(1), u32(2), u32(2);        // Plane, Planes, RowPitch, ColPitch
            u32(uint32_t(h)), u32(uint32_t(w));    // MapPointsV, MapPointsH
            f64(1.0 / (h - 1)), f64(1.0 / (w - 1));  // MapSpacingV, MapSpacingH
            f64(0), f64(0);                        // MapOriginV, MapOriginH
            u32(1);                                // MapPlanes
            const float* g = f.shading.data() + size_t(plane) * size_t(w) * size_t(h);
            for (int i = 0; i < w * h; ++i) f32(g[i]);
        }
    return out;
}

// DNG's samples for uncompressed data: big-endian bit stream, each row starting on a byte; 16 bits
// in the file's (little-endian) order
void PackRows(const Still& s, std::vector<uint8_t>& out) {
    const size_t start = out.size();
    if (s.bits == 16) {
        out.resize(start + size_t(s.width) * s.height * 2);
        uint8_t* d = out.data() + start;
        for (int y = 0; y < s.height; ++y) {
            std::memcpy(d, s.data + size_t(y) * s.stride, size_t(s.width) * 2);
            d += size_t(s.width) * 2;
        }
        return;
    }
    const size_t rowBytes = (size_t(s.width) * s.bits + 7) / 8;
    out.resize(start + rowBytes * s.height);
    const uint32_t mask = (1u << s.bits) - 1;
    for (int y = 0; y < s.height; ++y) {
        const uint16_t* src = s.data + size_t(y) * s.stride;
        uint8_t* dst = out.data() + start + size_t(y) * rowBytes;
        uint64_t acc = 0;
        int have = 0;
        for (int x = 0; x < s.width; ++x) {
            acc = (acc << s.bits) | (src[x] & mask);
            have += s.bits;
            while (have >= 8) {
                have -= 8;
                *dst++ = uint8_t(acc >> have);
            }
        }
        if (have > 0) *dst++ = uint8_t(acc << (8 - have));
    }
}

}  // namespace

int tiffOrientation(int degrees) {
    switch (((degrees % 360) + 360) % 360) {
        case 90: return 6;
        case 180: return 3;
        case 270: return 8;
        default: return 1;
    }
}

bool encodeStill(const Still& s, std::vector<uint8_t>& out, std::string* error) {
    if (!s.data || s.width < 2 || s.height < 2 || (s.width & 1) || (s.height & 1) || s.stride < size_t(s.width) ||
        s.bits < 8 || s.bits > 16 || !s.camera || !s.frame) {
        if (error) *error = "no still to write";
        return false;
    }
    const PhoneCamera& c = *s.camera;
    const PhoneFrame& f = *s.frame;

    // --- the image, after room for the header (its size known once the directories are built) ---
    std::vector<uint8_t> image;
    bool compressed = false;
    if (s.lossless) {
        image.resize(lj92::Encoder::worstCase(size_t(s.width) * s.height));
        lj92::Encoder enc({lj92::Layout::Camera, false});
        const size_t n = enc.encode({s.data, s.width, s.height, s.stride, s.bits}, image.data(), image.size());
        if (n) {
            image.resize(n);
            compressed = true;
        }
    }
    if (!compressed) {
        image.clear();
        PackRows(s, image);
    }

    // --- IFD0 ---
    Directory ifd0, exif;
    const std::string make = c.manufacturer.empty() ? "Android" : c.manufacturer;
    const std::string model = c.model.empty() ? "Phone" : c.model;
    const uint8_t cfa[4] = {uint8_t(s.cfa), uint8_t(s.cfa >> 8), uint8_t(s.cfa >> 16), uint8_t(s.cfa >> 24)};
    const uint8_t version[4] = {1, 4, 0, 0}, backward[4] = {1, 3, 0, 0};
    const std::string when = DateTimeText(s.unixSeconds);
    const int white = f.white > 0 ? int(std::lround(f.white)) : c.whiteLevel ? c.whiteLevel : (1 << s.bits) - 1;

    ifd0.Long(254, 0);                                    // NewSubFileType: the main image
    ifd0.Long(256, uint32_t(s.width));
    ifd0.Long(257, uint32_t(s.height));
    ifd0.Short(258, uint16_t(s.bits));                    // BitsPerSample
    ifd0.Short(259, compressed ? 7 : 1);                  // Compression
    ifd0.Short(262, 32803);                               // PhotometricInterpretation: CFA
    ifd0.Ascii(271, make);
    ifd0.Ascii(272, model);
    ifd0.Long(273, 0);                                    // StripOffsets (below)
    ifd0.Short(274, uint16_t(tiffOrientation(s.orientation)));
    ifd0.Short(277, 1);                                   // SamplesPerPixel
    ifd0.Long(278, uint32_t(s.height));                   // RowsPerStrip
    ifd0.Long(279, uint32_t(image.size()));               // StripByteCounts
    ifd0.Short(284, 1);                                   // PlanarConfiguration
    ifd0.Ascii(305, c.software.empty() ? "MLVCam" : c.software);
    ifd0.Ascii(306, when);
    ifd0.Shorts(33421, {2, 2});                           // CFARepeatPatternDim
    ifd0.Bytes(33422, cfa, 4);                            // CFAPattern
    ifd0.Long(34665, 0);                                  // ExifIFD (below)
    ifd0.Bytes(50706, version, 4);                        // DNGVersion 1.4
    ifd0.Bytes(50707, backward, 4);                       // DNGBackwardVersion 1.3 (GainMap)
    ifd0.Ascii(50708, make + " " + model);                // UniqueCameraModel
    ifd0.Shorts(50713, {2, 2});                           // BlackLevelRepeatDim
    {
        int32_t black[8];
        for (int i = 0; i < 4; ++i) RationalOf(f.black[i], 100, black + i * 2);
        ifd0.Rationals(50714, kRational, black, 4);       // BlackLevel, per CFA position
    }
    ifd0.Long(50717, uint32_t(white));                    // WhiteLevel
    ifd0.Shorts(50719, {0, 0});                           // DefaultCropOrigin
    ifd0.Longs(50720, {uint32_t(s.width), uint32_t(s.height)});   // DefaultCropSize
    const bool two = (c.flags & PhoneCamera::kIlluminant2) && Given(c.colorMatrix2);
    ifd0.Matrix(50721, c.colorMatrix1);                   // ColorMatrix1
    if (two) ifd0.Matrix(50722, c.colorMatrix2);
    if (c.flags & PhoneCamera::kCalibration) {
        ifd0.Matrix(50723, c.calibration1);               // CameraCalibration1
        if (two) ifd0.Matrix(50724, c.calibration2);
    }
    {
        int32_t neutral[6];
        for (int i = 0; i < 3; ++i) neutral[i * 2] = f.asShotNeutral[i].num, neutral[i * 2 + 1] = f.asShotNeutral[i].den ? f.asShotNeutral[i].den : 1;
        ifd0.Rationals(50728, kRational, neutral, 3);     // AsShotNeutral
    }
    {
        const int32_t zero[2] = {0, 1};
        ifd0.Rationals(50730, kSRational, zero, 1);       // BaselineExposure
    }
    ifd0.Short(50778, c.illuminant1);                     // CalibrationIlluminant1
    if (two) ifd0.Short(50779, c.illuminant2);
    ifd0.Longs(50829, {0, 0, uint32_t(s.height), uint32_t(s.width)});   // ActiveArea
    if ((c.flags & PhoneCamera::kForward) && Given(c.forward1)) {
        ifd0.Matrix(50964, c.forward1);                   // ForwardMatrix1
        if (two && Given(c.forward2)) ifd0.Matrix(50965, c.forward2);
    }
    if ((f.flags & PhoneFrame::kShading) && f.mapWidth >= 2 && f.mapHeight >= 2 &&
        f.shading.size() == size_t(f.mapWidth) * f.mapHeight * 4) {
        const std::vector<uint8_t> list = GainMaps(f, s.width, s.height, s.cfa);
        ifd0.Add(51009, kUndefined, uint32_t(list.size()), list.data(), list.size());   // OpcodeList2
    }
    if (f.flags & PhoneFrame::kNoise) {
        // NoiseProfile per colour plane (R, G, B), as DngCreator: a green's the first green's
        double np[6] = {};
        bool have[3] = {};
        for (int i = 0; i < 4; ++i) {
            const int colour = cfa[i] > 2 ? 1 : cfa[i];
            if (have[colour]) continue;
            have[colour] = true;
            np[colour * 2] = f.noise[i * 2];
            np[colour * 2 + 1] = f.noise[i * 2 + 1];
        }
        ifd0.Add(51041, kDouble, 6, np, sizeof np);
    }

    // --- EXIF ---
    int32_t r[2];
    if (f.exposureTime > 0) {
        ExposureRational(f.exposureTime / 1e9, r);
        exif.Rationals(33434, kRational, r, 1);           // ExposureTime
    }
    const float aperture = f.aperture > 0 ? f.aperture : c.aperture;
    if (aperture > 0) {
        RationalOf(aperture, 100, r);
        exif.Rationals(33437, kRational, r, 1);           // FNumber
    }
    if (f.iso > 0) {
        exif.Short(34855, uint16_t(std::min(f.iso, 65535)));   // ISOSpeedRatings
        exif.Short(34864, 3);                             // SensitivityType: ISO speed
    }
    const uint8_t exifVersion[4] = {'0', '2', '3', '0'};
    exif.Add(36864, kUndefined, 4, exifVersion, 4);
    exif.Ascii(36867, when);                              // DateTimeOriginal
    const float focal = f.focalLength > 0 ? f.focalLength : c.focalLength;
    if (focal > 0) {
        RationalOf(focal, 100, r);
        exif.Rationals(37386, kRational, r, 1);           // FocalLength
    }
    if (c.sensorSize[0] > 0 && c.sensorSize[1] > 0 && c.activeArray[2] > c.activeArray[0]) {
        // FocalPlane resolutions: pixels per cm of the active array
        RationalOf((c.activeArray[2] - c.activeArray[0]) / (c.sensorSize[0] / 10.0), 1000, r);
        exif.Rationals(41486, kRational, r, 1);
        RationalOf((c.activeArray[3] - c.activeArray[1]) / (c.sensorSize[1] / 10.0), 1000, r);
        exif.Rationals(41487, kRational, r, 1);
        exif.Short(41488, 3);                             // FocalPlaneResolutionUnit: cm
    }

    // --- the layout: header, IFD0, EXIF IFD, their values, the image ---
    const size_t ifd0At = 8, exifAt = ifd0At + ifd0.TableSize(), dataAt = exifAt + exif.TableSize();
    const size_t exifDataAt = dataAt + ifd0.DataSize();
    const size_t end = (exifDataAt + exif.DataSize() + 15) & ~size_t(15);
    if (end + image.size() > 0xFFFFFFFFull) {
        if (error) *error = "the still is too large for a TIFF";
        return false;
    }
    ifd0.SetLong(34665, uint32_t(exifAt));
    ifd0.SetLong(273, uint32_t(end));
    out.assign(end, 0);
    const uint8_t tiff[8] = {'I', 'I', 42, 0, 8, 0, 0, 0};
    std::memcpy(out.data(), tiff, 8);
    ifd0.Write(out, ifd0At, dataAt);
    exif.Write(out, exifAt, exifDataAt);
    out.insert(out.end(), image.begin(), image.end());
    return true;
}

bool writeStill(const std::string& path, const Still& still, std::string* error, uint64_t* bytes) {
    std::vector<uint8_t> file;
    if (!encodeStill(still, file, error)) return false;
    const std::string temp = path + ".tmp";
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        if (error) *error = "can't create " + temp + ": " + std::strerror(errno);
        return false;
    }
    size_t done = 0;
    while (done < file.size()) {
        const ssize_t n = ::write(fd, file.data() + done, file.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += size_t(n);
    }
    const bool ok = done == file.size() && ::fsync(fd) == 0;
    const int err = errno;
    ::close(fd);
    if (!ok || ::rename(temp.c_str(), path.c_str()) != 0) {
        if (error) *error = "can't write " + path + ": " + std::strerror(ok ? errno : err);
        ::unlink(temp.c_str());
        return false;
    }
    if (bytes) *bytes = file.size();
    return true;
}

}  // namespace mlvcam::dng
