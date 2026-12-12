// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "mlv/mlv_writer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <ctime>
#include <random>

namespace mlvcam {
namespace {

template <typename T>
T Block(const char type[4]) {
    T b;
    std::memset(&b, 0, sizeof b);
    std::memcpy(&b, type, 4);
    reinterpret_cast<mlv_hdr_t*>(&b)->blockSize = sizeof(T);
    return b;
}

template <typename T>
void Append(std::vector<uint8_t>& out, const T& block) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&block);
    out.insert(out.end(), p, p + sizeof(T));
}

template <size_t N>
void CopyText(uint8_t (&dst)[N], const std::string& s) {
    std::memset(dst, 0, N);
    std::memcpy(dst, s.data(), std::min(s.size(), N - 1));
}

uint64_t NewGuid() {
    std::random_device rd;
    uint64_t g = (uint64_t(rd()) << 32) ^ rd();
    g ^= uint64_t(std::time(nullptr)) * 0x9E3779B97F4A7C15ull;
    return g ? g : 1;
}

size_t Align(size_t n, size_t a) { return (n + a - 1) & ~(a - 1); }

}  // namespace

Writer::Writer(const RecordingInfo& info, const PhoneCamera* camera) : info_(info), guid_(NewGuid()) {
    if (info_.blockAlign < 512 || (info_.blockAlign & (info_.blockAlign - 1))) info_.blockAlign = 4096;
    if (info_.payloadAlign < 8 || (info_.payloadAlign & (info_.payloadAlign - 1))) info_.payloadAlign = 64;
    if (camera) {
        hasCamera_ = true;
        camera_ = *camera;
    }
}

uint16_t Writer::videoClass() const {
    return uint16_t(MLV_VIDEO_CLASS_RAW | (info_.lj92 ? MLV_VIDEO_CLASS_FLAG_LJ92 : 0));
}

size_t Writer::packedFrameBytes() const {
    return packedBytes(size_t(info_.width) * info_.height, info_.bitsPerPixel);
}

int Writer::rawiBits() const {
    if (!info_.lj92) return info_.bitsPerPixel;
    return info_.bitsPerPixel <= 14 ? 14 : 16;
}

size_t Writer::maxFrameBytes() const {
    if (!info_.lj92) return packedFrameBytes();
    return size_t(info_.width) * info_.height * size_t(rawiBits()) / 8;
}

void Writer::fileHeaders(uint16_t fileNum, std::vector<uint8_t>& out) const {
    out.clear();
    const RecordingInfo& r = info_;

    auto mlvi = Block<mlv_file_hdr_t>("MLVI");
    // (v2.1 only with the records native: a file without them, or with them in DEBG, is v2.0)
    if (r.metaForm == MetaForm::Native && hasCamera_)
        std::memcpy(mlvi.versionString, MLV_VERSION_STRING_PHONE, sizeof MLV_VERSION_STRING_PHONE);
    else
        std::memcpy(mlvi.versionString, MLV_VERSION_STRING, sizeof MLV_VERSION_STRING);
    mlvi.fileGuid = guid_;
    mlvi.fileNum = fileNum;
    mlvi.videoClass = videoClass();
    mlvi.audioClass = r.audioChannels ? MLV_AUDIO_CLASS_WAV : 0;
    mlvi.sourceFpsNom = r.fpsNum;
    mlvi.sourceFpsDenom = r.fpsDen;
    Append(out, mlvi);

    if (fileNum == 0) {
        auto rawi = Block<mlv_rawi_hdr_t>("RAWI");
        rawi.xRes = r.width;
        rawi.yRes = r.height;
        mlv_raw_info_t& ri = rawi.raw_info;
        ri.api_version = 1;
        ri.width = r.width;
        ri.height = r.height;
        ri.pitch = int32_t(size_t(r.width) * rawiBits() / 8);
        ri.frame_size = int32_t(r.lj92 ? maxFrameBytes() : packedFrameBytes());
        ri.bits_per_pixel = rawiBits();
        ri.black_level = r.blackLevel;
        ri.white_level = r.whiteLevel;
        ri.jpeg.width = r.width;
        ri.jpeg.height = r.height;
        ri.active_area.y2 = r.height;
        ri.active_area.x2 = r.width;
        ri.cfa_pattern = int32_t(r.cfa);
        ri.calibration_illuminant1 = r.calibrationIlluminant;
        for (int i = 0; i < 9; ++i) {
            ri.color_matrix1[2 * i] = r.colorMatrix[i].num;
            ri.color_matrix1[2 * i + 1] = r.colorMatrix[i].den ? r.colorMatrix[i].den : 1;
        }
        ri.dynamic_range = r.dynamicRangeEv100;
        Append(out, rawi);

        auto rawc = Block<mlv_rawc_hdr_t>("RAWC");
        rawc.sensor_res_x = r.sensorWidth ? r.sensorWidth : r.width;
        rawc.sensor_res_y = r.sensorHeight ? r.sensorHeight : r.height;
        rawc.sensor_crop = uint16_t(std::lround(r.cropFactor * 100));
        rawc.binning_x = r.binX;
        rawc.binning_y = r.binY;
        rawc.offset_x = r.offsetX;
        rawc.offset_y = r.offsetY;
        Append(out, rawc);

        auto idnt = Block<mlv_idnt_hdr_t>("IDNT");
        CopyText(idnt.cameraName, r.cameraName);
        CopyText(idnt.cameraSerial, r.cameraSerial);
        Append(out, idnt);

        auto expo = Block<mlv_expo_hdr_t>("EXPO");
        expo.isoValue = r.iso;
        expo.isoAnalog = r.iso;
        expo.shutterValue = r.shutterUs;
        Append(out, expo);

        auto lens = Block<mlv_lens_hdr_t>("LENS");
        lens.focalLength = uint16_t(std::lround(r.focalLength));
        lens.focalDist = 65535;
        lens.aperture = uint16_t(std::lround(r.aperture * 100));
        CopyText(lens.lensName, r.lensName);
        Append(out, lens);

        auto rtci = Block<mlv_rtci_hdr_t>("RTCI");
        const time_t t = time_t(r.startUnixSeconds ? r.startUnixSeconds : std::time(nullptr));
        std::tm tm{};
        localtime_r(&t, &tm);
        rtci.tm_sec = uint16_t(tm.tm_sec);
        rtci.tm_min = uint16_t(tm.tm_min);
        rtci.tm_hour = uint16_t(tm.tm_hour);
        rtci.tm_mday = uint16_t(tm.tm_mday);
        rtci.tm_mon = uint16_t(tm.tm_mon);
        rtci.tm_year = uint16_t(tm.tm_year);
        rtci.tm_wday = uint16_t(tm.tm_wday);
        rtci.tm_yday = uint16_t(tm.tm_yday);
        rtci.tm_isdst = uint16_t(tm.tm_isdst);
        Append(out, rtci);

        auto wbal = Block<mlv_wbal_hdr_t>("WBAL");
        // custom: the as-shot neutral relative to green, 1024 = 1 (ML's "1/canon_gain": the inverse of
        // dcraw's multipliers; mlv_dump writes them as AsShotNeutral, MLV-App and MLVRaw Lab read them so)
        wbal.wb_mode = 6;
        const double g = r.asShotNeutral[1].value();
        auto gain = [g](const Rational& n) {
            const double v = n.value();
            return uint32_t(v > 0 && g > 0 ? std::lround(1024.0 * v / g) : 1024);
        };
        wbal.wbgain_r = gain(r.asShotNeutral[0]);
        wbal.wbgain_g = 1024;
        wbal.wbgain_b = gain(r.asShotNeutral[2]);
        wbal.kelvin = r.kelvin;
        Append(out, wbal);

        if (r.audioChannels) {
            auto wavi = Block<mlv_wavi_hdr_t>("WAVI");
            wavi.format = 1;
            wavi.channels = uint16_t(r.audioChannels);
            wavi.samplingRate = uint32_t(r.audioRate);
            wavi.blockAlign = uint16_t(r.audioChannels * r.audioBits / 8);
            wavi.bytesPerSecond = uint32_t(r.audioRate) * wavi.blockAlign;
            wavi.bitsPerSample = uint16_t(r.audioBits);
            Append(out, wavi);
        }

        // CURV (MLV-App's; it applies it to any frame): lossy LJ92's codes' values
        if (r.lj92 && !r.lj92Curve.empty()) {
            const size_t n = r.lj92Curve.decode.size();
            mlv_hdr_t curv{};
            std::memcpy(curv.blockType, "CURV", 4);
            curv.blockSize = uint32_t(sizeof curv + n * 2);
            const size_t at = out.size();
            out.resize(at + curv.blockSize);
            std::memcpy(out.data() + at, &curv, sizeof curv);
            std::memcpy(out.data() + at + sizeof curv, r.lj92Curve.decode.data(), n * 2);
        }

        // VERS: "<module> <version>", padded to 4 bytes (as ML's mlv_build_vers)
        {
            const std::string& s = r.software;
            const size_t size = Align(sizeof(mlv_vers_hdr_t) + s.size() + 1, 4);
            auto vers = Block<mlv_vers_hdr_t>("VERS");
            vers.blockSize = uint32_t(size);
            vers.length = uint32_t(s.size());
            const size_t at = out.size();
            out.resize(at + size, 0);
            std::memcpy(out.data() + at, &vers, sizeof vers);
            std::memcpy(out.data() + at + sizeof vers, s.data(), s.size());
        }

        if (hasCamera_) {
            std::vector<uint8_t> body;
            encodeBody(camera_, body);
            appendRecordBlock(r.metaForm, "PCAM", kPcamVersion, body, 1, out);
        }
    }

    // The headers' timestamps (after MLVI's, which has none): 1 us, as a camera's are a moment after
    // the recording's start; never 0, which mlv_dump takes as "no WAVI" (and then corrupts the sound)
    for (size_t at = sizeof(mlv_file_hdr_t); at + sizeof(mlv_hdr_t) <= out.size();) {
        mlv_hdr_t h;
        std::memcpy(&h, out.data() + at, sizeof h);
        h.timestamp = 1;
        std::memcpy(out.data() + at, &h, sizeof h);
        at += h.blockSize;
    }

    // A NULL block up to the alignment (at least its 16-byte header)
    const size_t at = out.size();
    const size_t padded = AlignBlock(at + sizeof(mlv_hdr_t));
    out.resize(padded, 0);
    nullBlock(out.data() + at, padded - at);
}

void Writer::finishFileHeader(uint8_t* p, uint16_t fileCount, uint32_t videoFrames, uint32_t audioFrames,
                              uint32_t fileFlags) {
    mlv_file_hdr_t h;
    std::memcpy(&h, p, sizeof h);
    h.fileCount = fileCount;
    h.videoFrameCount = videoFrames;
    h.audioFrameCount = audioFrames;
    h.fileFlags = fileFlags;
    std::memcpy(p, &h, sizeof h);
}

void Writer::nullBlock(uint8_t* at, size_t bytes) {
    mlv_hdr_t h{};
    std::memcpy(h.blockType, "NULL", 4);
    h.blockSize = uint32_t(bytes);
    std::memcpy(at, &h, sizeof h);
    std::memset(at + sizeof h, 0, bytes - sizeof h);
}

void Writer::frameMeta(const PhoneFrame& frame, uint64_t timestampUs, std::vector<uint8_t>& out) const {
    out.clear();
    std::vector<uint8_t> body;
    encodeBody(frame, body);
    appendRecordBlock(info_.metaForm, "PFRM", kPfrmVersion, body, timestampUs, out);
}

void Writer::level(int32_t roll, int32_t pitch, uint64_t timestampUs, std::vector<uint8_t>& out) {
    auto b = Block<mlv_elvl_hdr_t>("ELVL");
    b.timestamp = timestampUs;
    b.roll = uint32_t((roll % 36000 + 36000) % 36000);
    b.pitch = uint32_t((pitch % 36000 + 36000) % 36000);
    Append(out, b);
}

Writer::Slot Writer::layoutVideo(size_t metaBytes) const {
    Slot s;
    s.metaBytes = metaBytes;
    s.vidfOffset = metaBytes;
    s.payloadOffset = Align(metaBytes + sizeof(mlv_vidf_hdr_t), info_.payloadAlign);
    return s;
}

Writer::Slot Writer::layoutAudio() const {
    Slot s;
    s.payloadOffset = Align(sizeof(mlv_audf_hdr_t), info_.payloadAlign);
    return s;
}

size_t Writer::slotCapacity(const Slot& slot, size_t maxPayload) const {
    // the block (VIDF rounded to 4 bytes), and room for a NULL block after it
    return AlignBlock(slot.payloadOffset + Align(maxPayload, 4) + sizeof(mlv_hdr_t));
}

size_t Writer::Finish(uint8_t* slotStart, const Slot& slot, size_t headerBytes, size_t blockEnd) const {
    // zeros between the header and the data; then a NULL block from the block's end to the
    // alignment (the frame data's block ends with its data: a reader takes the block's bytes after
    // frameSpace as the frame or the sound)
    std::memset(slotStart + slot.vidfOffset + headerBytes, 0, slot.payloadOffset - slot.vidfOffset - headerBytes);
    size_t total = AlignBlock(blockEnd);
    if (total != blockEnd && total - blockEnd < sizeof(mlv_hdr_t)) total += info_.blockAlign;
    if (total != blockEnd) nullBlock(slotStart + blockEnd, total - blockEnd);
    return total;
}

size_t Writer::finishVideo(uint8_t* slotStart, const Slot& slot, const uint8_t* meta, uint32_t frameNumber,
                           uint64_t timestampUs, size_t payloadBytes) const {
    if (slot.metaBytes && meta) std::memcpy(slotStart, meta, slot.metaBytes);
    // the VIDF ends at the frame data rounded up to 4 bytes (as ML pads it)
    const size_t end = slot.payloadOffset + payloadBytes, blockEnd = Align(end, 4);
    std::memset(slotStart + end, 0, blockEnd - end);
    const size_t total = Finish(slotStart, slot, sizeof(mlv_vidf_hdr_t), blockEnd);
    auto vidf = Block<mlv_vidf_hdr_t>("VIDF");
    vidf.blockSize = uint32_t(blockEnd - slot.vidfOffset);
    vidf.timestamp = timestampUs;
    vidf.frameNumber = frameNumber;
    // crop position in 8x2 blocks, pan in pixels (as ML)
    vidf.cropPosX = uint16_t((info_.offsetX > 0 ? info_.offsetX : 0) & ~7);
    vidf.cropPosY = uint16_t((info_.offsetY > 0 ? info_.offsetY : 0) & ~1);
    vidf.panPosX = uint16_t(info_.offsetX > 0 ? info_.offsetX : 0);
    vidf.panPosY = uint16_t(info_.offsetY > 0 ? info_.offsetY : 0);
    vidf.frameSpace = uint32_t(slot.payloadOffset - slot.vidfOffset - sizeof(mlv_vidf_hdr_t));
    std::memcpy(slotStart + slot.vidfOffset, &vidf, sizeof vidf);
    return total;
}

size_t Writer::finishAudio(uint8_t* slotStart, const Slot& slot, uint32_t frameNumber, uint64_t timestampUs,
                           size_t payloadBytes) const {
    // the AUDF ends exactly at the sound: any byte after it would be heard
    const size_t blockEnd = slot.payloadOffset + payloadBytes;
    const size_t total = Finish(slotStart, slot, sizeof(mlv_audf_hdr_t), blockEnd);
    auto audf = Block<mlv_audf_hdr_t>("AUDF");
    audf.blockSize = uint32_t(blockEnd - slot.vidfOffset);
    audf.timestamp = timestampUs;
    audf.frameNumber = frameNumber;
    audf.frameSpace = uint32_t(slot.payloadOffset - slot.vidfOffset - sizeof(mlv_audf_hdr_t));
    std::memcpy(slotStart + slot.vidfOffset, &audf, sizeof audf);
    return total;
}

size_t packedBytes(size_t count, int bpp) { return (count * size_t(bpp) + 15) / 16 * 2; }

namespace {

inline void Put16(uint8_t* o, uint32_t w) {
    o[0] = uint8_t(w);
    o[1] = uint8_t(w >> 8);
}

// Whole groups of values that fill whole 16-bit words: 8 x 10 bits in 5 words, 4 x 12 in 3,
// 8 x 14 in 7 (Magic Lantern's raw_pixblock layouts). Returns the values done.
size_t PackGroups(const uint16_t* v, size_t count, int bpp, uint8_t* o) {
    size_t i = 0;
    if (bpp == 10) {
#if defined(__aarch64__)
        // NEON, two groups at a time, a group a register: pairs (a << 10 | b) in 32-bit lanes,
        // fours in 64-bit ones (40 bits: whole bytes), the 20 bytes put in the words' order by
        // table lookups (16, then 4)
        static const uint8_t order[32] = {3, 4, 1, 2, 12, 0, 10, 11, 8, 9, 19, 20, 17, 18, 28, 16,
                                          26, 27, 24, 25, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255};
        const uint8x16_t first = vld1q_u8(order);
        const uint8x8_t last = vld1_u8(order + 16);
        const uint16x8_t mask = vdupq_n_u16(0x3FF);
        auto group = [&](const uint16_t* g) {
            const uint32x4_t x = vreinterpretq_u32_u16(vandq_u16(vld1q_u16(g), mask));
            const uint64x2_t y = vreinterpretq_u64_u32(vsraq_n_u32(vshrq_n_u32(vshlq_n_u32(x, 16), 6), x, 16));
            return vreinterpretq_u8_u64(vsraq_n_u64(vshrq_n_u64(vshlq_n_u64(y, 32), 12), y, 32));
        };
        for (; i + 16 <= count; i += 16, o += 20) {
            const uint8x16x2_t two = {{group(v + i), group(v + i + 8)}};
            vst1q_u8(o, vqtbl2q_u8(two, first));
            vst1_lane_u32(reinterpret_cast<uint32_t*>(o + 16), vreinterpret_u32_u8(vqtbl2_u8(two, last)), 0);
        }
#endif
        for (; i + 8 <= count; i += 8, o += 10) {
            const uint32_t a = v[i] & 0x3FF, b = v[i + 1] & 0x3FF, c = v[i + 2] & 0x3FF, d = v[i + 3] & 0x3FF;
            const uint32_t e = v[i + 4] & 0x3FF, f = v[i + 5] & 0x3FF, g = v[i + 6] & 0x3FF, h = v[i + 7] & 0x3FF;
            Put16(o, a << 6 | b >> 4);
            Put16(o + 2, (b & 0xF) << 12 | c << 2 | d >> 8);
            Put16(o + 4, (d & 0xFF) << 8 | e >> 2);
            Put16(o + 6, (e & 0x3) << 14 | f << 4 | g >> 6);
            Put16(o + 8, (g & 0x3F) << 10 | h);
        }
    } else if (bpp == 12) {
        for (; i + 4 <= count; i += 4, o += 6) {
            const uint32_t a = v[i] & 0xFFF, b = v[i + 1] & 0xFFF, c = v[i + 2] & 0xFFF, d = v[i + 3] & 0xFFF;
            Put16(o, a << 4 | b >> 8);
            Put16(o + 2, (b & 0xFF) << 8 | c >> 4);
            Put16(o + 4, (c & 0xF) << 12 | d);
        }
    } else if (bpp == 14) {
        for (; i + 8 <= count; i += 8, o += 14) {
            uint32_t x[8];
            for (int k = 0; k < 8; ++k) x[k] = v[i + k] & 0x3FFF;
            Put16(o, x[0] << 2 | x[1] >> 12);
            Put16(o + 2, (x[1] & 0xFFF) << 4 | x[2] >> 10);
            Put16(o + 4, (x[2] & 0x3FF) << 6 | x[3] >> 8);
            Put16(o + 6, (x[3] & 0xFF) << 8 | x[4] >> 6);
            Put16(o + 8, (x[4] & 0x3F) << 10 | x[5] >> 4);
            Put16(o + 10, (x[5] & 0xF) << 12 | x[6] >> 2);
            Put16(o + 12, (x[6] & 0x3) << 14 | x[7]);
        }
    }
    return i;
}

}  // namespace

void packBits(const uint16_t* values, size_t count, int bpp, uint8_t* out) {
    if (bpp == 16) {
        std::memcpy(out, values, count * 2);
        return;
    }
    // the groups (each ends on a word), then the rest bit by bit
    const size_t done = PackGroups(values, count, bpp, out);
    values += done;
    count -= done;
    out += done * size_t(bpp) / 8;
    const uint32_t mask = (1u << bpp) - 1;
    uint64_t acc = 0;  // bits not yet written, at the bottom
    int bits = 0;
    uint8_t* o = out;
    for (size_t i = 0; i < count; ++i) {
        acc = (acc << bpp) | (values[i] & mask);
        bits += bpp;
        while (bits >= 16) {
            bits -= 16;
            const uint16_t w = uint16_t(acc >> bits);
            *o++ = uint8_t(w);
            *o++ = uint8_t(w >> 8);
        }
    }
    if (bits) {
        const uint16_t w = uint16_t(acc << (16 - bits));
        *o++ = uint8_t(w);
        *o++ = uint8_t(w >> 8);
    }
}

namespace {

inline uint32_t Get16(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }

// The groups back (PackGroups' layouts), while another group follows (NEON reads 16 bytes from
// a group's start); returns the values done
size_t UnpackGroups(const uint8_t* p, size_t count, int bpp, uint16_t* o) {
    size_t i = 0;
#if defined(__aarch64__)
    // NEON: each value's bytes (two, or three for 14 bits) gathered into its lane by a table
    // lookup (the stream's byte j is the packed byte j ^ 1: little-endian words), then shifted
    // down and masked
    if (bpp == 10) {
        static const uint8_t order[16] = {0, 1, 3, 0, 2, 3, 5, 2, 7, 4, 6, 7, 9, 6, 8, 9};
        static const int16_t shift[8] = {-6, -4, -2, 0, -6, -4, -2, 0};
        const uint8x16_t idx = vld1q_u8(order);
        const int16x8_t sh = vld1q_s16(shift);
        const uint16x8_t mask = vdupq_n_u16(0x3FF);
        for (; i + 16 <= count; i += 8, p += 10, o += 8)
            vst1q_u16(o, vandq_u16(vshlq_u16(vreinterpretq_u16_u8(vqtbl1q_u8(vld1q_u8(p), idx)), sh), mask));
    } else if (bpp == 12) {
        static const uint8_t order[16] = {0, 1, 3, 0, 5, 2, 4, 5, 6, 7, 9, 6, 11, 8, 10, 11};
        static const int16_t shift[8] = {-4, 0, -4, 0, -4, 0, -4, 0};
        const uint8x16_t idx = vld1q_u8(order);
        const int16x8_t sh = vld1q_s16(shift);
        const uint16x8_t mask = vdupq_n_u16(0xFFF);
        for (; i + 16 <= count; i += 8, p += 12, o += 8)
            vst1q_u16(o, vandq_u16(vshlq_u16(vreinterpretq_u16_u8(vqtbl1q_u8(vld1q_u8(p), idx)), sh), mask));
    } else if (bpp == 14) {
        // 32-bit lanes: the three bytes a value spans (the stream's k, k + 1, k + 2), top byte 0
        static const uint8_t order[32] = {3, 0, 1, 255, 2, 3, 0, 255, 4, 5, 2, 255, 6, 7, 4, 255,
                                          8, 9, 6, 255, 11, 8, 9, 255, 13, 10, 11, 255, 255, 12, 13, 255};
        static const int32_t shift[8] = {-10, -4, -6, -8, -10, -4, -6, -8};
        const uint8x16_t lo = vld1q_u8(order), hi = vld1q_u8(order + 16);
        const int32x4_t sh0 = vld1q_s32(shift), sh1 = vld1q_s32(shift + 4);
        const uint32x4_t mask = vdupq_n_u32(0x3FFF);
        for (; i + 16 <= count; i += 8, p += 14, o += 8) {
            const uint8x16_t b = vld1q_u8(p);
            const uint32x4_t a = vandq_u32(vshlq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(b, lo)), sh0), mask);
            const uint32x4_t c = vandq_u32(vshlq_u32(vreinterpretq_u32_u8(vqtbl1q_u8(b, hi)), sh1), mask);
            vst1q_u16(o, vcombine_u16(vmovn_u32(a), vmovn_u32(c)));
        }
    }
#endif
    // the rest of the groups, word by word
    if (bpp == 10) {
        for (; i + 8 <= count; i += 8, p += 10, o += 8) {
            const uint32_t w0 = Get16(p), w1 = Get16(p + 2), w2 = Get16(p + 4), w3 = Get16(p + 6), w4 = Get16(p + 8);
            o[0] = uint16_t(w0 >> 6);
            o[1] = uint16_t((w0 & 0x3F) << 4 | w1 >> 12);
            o[2] = uint16_t((w1 >> 2) & 0x3FF);
            o[3] = uint16_t((w1 & 0x3) << 8 | w2 >> 8);
            o[4] = uint16_t((w2 & 0xFF) << 2 | w3 >> 14);
            o[5] = uint16_t((w3 >> 4) & 0x3FF);
            o[6] = uint16_t((w3 & 0xF) << 6 | w4 >> 10);
            o[7] = uint16_t(w4 & 0x3FF);
        }
    } else if (bpp == 12) {
        for (; i + 4 <= count; i += 4, p += 6, o += 4) {
            const uint32_t w0 = Get16(p), w1 = Get16(p + 2), w2 = Get16(p + 4);
            o[0] = uint16_t(w0 >> 4);
            o[1] = uint16_t((w0 & 0xF) << 8 | w1 >> 8);
            o[2] = uint16_t((w1 & 0xFF) << 4 | w2 >> 12);
            o[3] = uint16_t(w2 & 0xFFF);
        }
    } else if (bpp == 14) {
        for (; i + 8 <= count; i += 8, p += 14, o += 8) {
            uint32_t w[7];
            for (int k = 0; k < 7; ++k) w[k] = Get16(p + 2 * k);
            o[0] = uint16_t(w[0] >> 2);
            o[1] = uint16_t((w[0] & 0x3) << 12 | w[1] >> 4);
            o[2] = uint16_t((w[1] & 0xF) << 10 | w[2] >> 6);
            o[3] = uint16_t((w[2] & 0x3F) << 8 | w[3] >> 8);
            o[4] = uint16_t((w[3] & 0xFF) << 6 | w[4] >> 10);
            o[5] = uint16_t((w[4] & 0x3FF) << 4 | w[5] >> 12);
            o[6] = uint16_t((w[5] & 0xFFF) << 2 | w[6] >> 14);
            o[7] = uint16_t(w[6] & 0x3FFF);
        }
    }
    return i;
}

}  // namespace

void unpackBits(const uint8_t* packed, size_t count, int bpp, uint16_t* out) {
    if (bpp == 16) {
        std::memcpy(out, packed, count * 2);
        return;
    }
    // the groups (each ends on a word), then the rest bit by bit
    const size_t done = UnpackGroups(packed, count, bpp, out);
    packed += done * size_t(bpp) / 8;
    out += done;
    count -= done;
    const uint32_t mask = (1u << bpp) - 1;
    uint64_t acc = 0;
    int bits = 0;
    const uint8_t* p = packed;
    for (size_t i = 0; i < count; ++i) {
        while (bits < bpp) {
            acc = (acc << 16) | (uint32_t(p[0]) | uint32_t(p[1]) << 8);
            p += 2;
            bits += 16;
        }
        bits -= bpp;
        out[i] = uint16_t((acc >> bits) & mask);
    }
}

}  // namespace mlvcam
