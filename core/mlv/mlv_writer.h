// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// Builds an MLV recording's blocks in the caller's memory, as Magic Lantern's raw_vidx/mlv_3.c
// does (it writes no files: core/mlv/mlv_file.h does), with mlv_lite's file headers (all of them in
// the first file, MLVI alone in the others, padded by a NULL block) and its frame slots (the VIDF
// header before the frame data; a NULL block after it up to the block alignment).
//
// A video frame's slot, in the recorder's memory and so in the file:
//
//   [ PFRM, ELVL blocks (optional) ][ VIDF header | frameSpace ][ frame data ......... ][ NULL block ]
//   ^ slot start              ^ vidfOffset                ^ payloadOffset (aligned)               ^ multiple of blockAlign
//
// layoutVideo() says where things go before the frame data is written (packed or compressed
// straight into the slot), finishVideo() writes the headers once its size is known.
//
// A Writer is not changed after it is made: one may be used from several threads.
#pragma once

#include "mlv/mlv_blocks.h"
#include "lj92/lj92_curve.h"
#include "mlv/mlv_phone.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mlvcam {

struct RecordingInfo {
    // The frames as stored
    uint16_t width = 0, height = 0;
    int bitsPerPixel = 10;  // the values' (uncompressed: the packing; LJ92: the stream's precision)
    int blackLevel = 0, whiteLevel = 0;
    uint32_t cfa = MLV_CFA_RGGB;
    bool lj92 = false;  // frames are lossless JPEG (MLV_VIDEO_CLASS_FLAG_LJ92), else bit-packed
    bool lj92Camera = true;  // LJ92 in Canon's layout (lj92::Layout::Camera), else MLV-App's
    // Lossy LJ92 (lj92/lj92_curve.h): the values through this curve, a CURV block taking the codes
    // back (empty: lossless)
    lj92::Curve lj92Curve;
    uint32_t fpsNum = 30000, fpsDen = 1000;

    // Where they come from on the sensor (RAWC; VIDF's crop and pan positions)
    uint16_t sensorWidth = 0, sensorHeight = 0;
    int16_t offsetX = 0, offsetY = 0;
    uint8_t binX = 1, binY = 1;
    float cropFactor = 1;

    // For readers without PCAM: one XYZ -> camera matrix and its illuminant (RAWI)
    Rational colorMatrix[9];
    int calibrationIlluminant = 21;
    int dynamicRangeEv100 = 0;

    // Identity (IDNT, LENS)
    std::string cameraName, cameraSerial, lensName;
    float focalLength = 0, aperture = 0;  // mm, f-number

    // At the start (EXPO, WBAL)
    uint32_t iso = 0;
    uint64_t shutterUs = 0;
    Rational asShotNeutral[3] = {{1, 1}, {1, 1}, {1, 1}};
    uint32_t kelvin = 0;   // a colour temperature set (WBAL's, told: the gains are the neutral's)

    // Sound (WAVI; none if channels is 0)
    int audioChannels = 0, audioRate = 48000, audioBits = 16;

    // The wall clock when the recording started (RTCI)
    int64_t startUnixSeconds = 0;

    std::string software = "MLVCam";  // VERS
    // the phone's records: Debg, in DEBG blocks (an MLV v2.0, every reader's); Native, PCAM and
    // PFRM blocks of their own (an MLV v2.1)
    MetaForm metaForm = MetaForm::Debg;
    uint32_t blockAlign = 4096;  // headers and slots are multiples of this (512 or more, a power of two)
    uint32_t payloadAlign = 64;  // where frame data starts in a slot (a power of two)
};

class Writer {
public:
    // `camera`: the PCAM record (none if null).
    Writer(const RecordingInfo& info, const PhoneCamera* camera);

    const RecordingInfo& info() const { return info_; }
    uint16_t videoClass() const;
    // An uncompressed frame's bytes
    size_t packedFrameBytes() const;
    // RAWI's bits_per_pixel: the values' for uncompressed frames; for LJ92 14 (16 past
    // 14 bits), as Magic Lantern's mlv_lite writes it, the levels telling readers the values' range
    int rawiBits() const;
    // The most a frame's data may take: uncompressed its packed size; compressed MLV-App's buffer
    // for it (width x height x rawiBits / 8: it reads the frame into that much)
    size_t maxFrameBytes() const;

    // File `fileNum`'s headers (0 the .MLV, 1 the .M00, ...), a multiple of blockAlign.
    void fileHeaders(uint16_t fileNum, std::vector<uint8_t>& out) const;
    // Sets the counts in a file's MLVI (at its start) when the file is done.
    static void finishFileHeader(uint8_t* mlvi, uint16_t fileCount, uint32_t videoFrames, uint32_t audioFrames,
                                 uint32_t fileFlags);

    struct Slot {
        size_t metaBytes = 0;      // the PFRM and ELVL blocks at the slot's start
        size_t vidfOffset = 0;     // the VIDF (or AUDF) header
        size_t payloadOffset = 0;  // the frame data
    };
    // The bytes a slot needs at most, for frame data of at most `maxPayload` bytes
    size_t slotCapacity(const Slot& slot, size_t maxPayload) const;

    // A frame's PFRM block (its timestamp `timestampUs`), to go at its slot's start.
    void frameMeta(const PhoneFrame& frame, uint64_t timestampUs, std::vector<uint8_t>& out) const;

    // An ELVL block (the camera's tilt: `roll`, `pitch` in hundredths of a degree, any value: taken
    // to 0..35999) appended to `out`: a frame's, after its PFRM
    static void level(int32_t roll, int32_t pitch, uint64_t timestampUs, std::vector<uint8_t>& out);

    Slot layoutVideo(size_t metaBytes) const;
    // Writes the PFRM and ELVL blocks (`meta`, `slot.metaBytes` of them; may be null if none), the VIDF
    // header and the padding around the frame data (`payloadBytes`, already in place). Returns the
    // slot's bytes (to write to the file).
    size_t finishVideo(uint8_t* slotStart, const Slot& slot, const uint8_t* meta, uint32_t frameNumber,
                       uint64_t timestampUs, size_t payloadBytes) const;

    Slot layoutAudio() const;
    size_t finishAudio(uint8_t* slotStart, const Slot& slot, uint32_t frameNumber, uint64_t timestampUs,
                       size_t payloadBytes) const;

    // A NULL block of `bytes` (16 or more) at `at`
    static void nullBlock(uint8_t* at, size_t bytes);

private:
    size_t AlignBlock(size_t n) const { return (n + info_.blockAlign - 1) & ~size_t(info_.blockAlign - 1); }
    size_t Finish(uint8_t* slotStart, const Slot& slot, size_t headerBytes, size_t blockEnd) const;

    RecordingInfo info_;
    bool hasCamera_ = false;
    PhoneCamera camera_;
    uint64_t guid_ = 0;
};

// Uncompressed MLV frame data: `count` values of `bpp` bits (10, 12, 14 or 16) as a big-endian bit
// stream in little-endian 16-bit words. `out` holds packedBytes(count, bpp).
size_t packedBytes(size_t count, int bpp);
void packBits(const uint16_t* values, size_t count, int bpp, uint8_t* out);
void unpackBits(const uint8_t* packed, size_t count, int bpp, uint16_t* out);

}  // namespace mlvcam
