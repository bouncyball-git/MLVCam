// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// MLVCam's phone metadata records, PCAM (the camera) and PFRM (a frame): doc/MLV-PHONE.md.
// Encoded as DEBG blocks (every MLV reader skips them) or as blocks of their own.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mlvcam {

constexpr uint32_t kDebgTypePhone = 0x4E4F4850u;  // "PHON" read as a little-endian u32
constexpr uint16_t kPcamVersion = 1;
constexpr uint16_t kPfrmVersion = 1;

enum class MetaForm { Debg, Native };

struct Rational {
    int32_t num = 0, den = 1;
    double value() const { return den ? double(num) / den : 0.0; }
    bool operator==(const Rational& o) const { return num == o.num && den == o.den; }
};

struct PhoneCamera {
    enum Flags : uint32_t { kIlluminant2 = 1, kForward = 2, kCalibration = 4 };
    uint32_t flags = 0;
    uint16_t illuminant1 = 21, illuminant2 = 0;  // EXIF LightSource
    Rational colorMatrix1[9], colorMatrix2[9];
    Rational calibration1[9], calibration2[9];
    Rational forward1[9], forward2[9];
    uint32_t sensorCfa = 0, storedCfa = 0;   // MLV_CFA_*
    int32_t activeArray[4] = {};             // left, top, right, bottom
    int32_t recordedArea[4] = {};
    uint8_t binX = 1, binY = 1;
    uint16_t sensorOrientation = 0;
    uint8_t lensFacing = 0;
    uint16_t whiteLevel = 0;
    float focalLength = 0, aperture = 0;
    float sensorSize[2] = {};
    std::string manufacturer, model, cameraId, software;

    PhoneCamera();  // calibration matrices the identity
};

struct PhoneFrame {
    enum Flags : uint32_t { kNoise = 1, kShading = 2, kShadingSameAsPrevious = 4, kLensMoving = 8 };
    uint32_t frameNumber = 0;
    uint32_t flags = 0;
    int64_t sensorTimestamp = 0, exposureTime = 0, frameDuration = 0;  // ns
    int32_t iso = 0;
    float focusDistance = 0, focalLength = 0, aperture = 0;
    Rational asShotNeutral[3] = {{1, 1}, {1, 1}, {1, 1}};
    float black[4] = {}, white = 0;
    uint16_t orientation = 0;
    double noise[8] = {};
    uint16_t mapWidth = 0, mapHeight = 0;
    std::vector<float> shading;  // mapWidth x mapHeight x 4 (four planes), with kShading
};

// The record's body alone (no header, tag or version)
void encodeBody(const PhoneCamera& camera, std::vector<uint8_t>& out);
void encodeBody(const PhoneFrame& frame, std::vector<uint8_t>& out);

// A whole block holding a record, in the given form, appended to `out`; its size a multiple of 8.
// `tag` "PCAM" or "PFRM", `body` from encodeBody.
void appendRecordBlock(MetaForm form, const char tag[4], uint16_t version, const std::vector<uint8_t>& body,
                       uint64_t timestampUs, std::vector<uint8_t>& out);

// Where a record's body starts in its block (its first field, PFRM's frame number, is there)
constexpr size_t recordBodyOffset(MetaForm form) { return form == MetaForm::Debg ? 24 + 8 : 16 + 4; }

// Reading. A block (header included) that holds a record: its tag, version and body (pointing into
// `block`). False: not a record (any other block), or a damaged one.
struct RecordView {
    char tag[4];
    uint16_t version;
    const uint8_t* body;
    size_t bodySize;
};
bool recordInBlock(const uint8_t* block, size_t blockSize, RecordView* out);

// Bodies of version 1 (a newer version's: its first fields, which version 1 has too). False:
// shorter than its fields.
bool decodeBody(const uint8_t* body, size_t size, PhoneCamera* out);
bool decodeBody(const uint8_t* body, size_t size, PhoneFrame* out);

}  // namespace mlvcam
