// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A still as a DNG: a raw frame (the camera's buffer, read in place) with the phone's metadata
// (PCAM and PFRM: both colour matrices, calibration and forward matrices, the as-shot neutral, the
// black and white levels per CFA position, the noise profile, the lens shading map as a GainMap
// opcode), lossless JPEG (Adobe's layout: two components, predictor 1, as DNG Converter writes
// it; rawspeed takes no other predictor) or uncompressed. The directory code is MLVRaw Lab's
// (shared/src/dng/dng_core.h).
#pragma once

#include "mlv/mlv_phone.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mlvcam::dng {

struct Still {
    const uint16_t* data = nullptr;   // top-left value
    int width = 0, height = 0;        // even
    size_t stride = 0;                // values a row (>= width)
    int bits = 10;                    // the values' precision (every value below 1 << bits)
    uint32_t cfa = 0;                 // MLV_CFA_* (DNG CFAPattern bytes) of the frame's top-left 2x2
    const PhoneCamera* camera = nullptr;
    const PhoneFrame* frame = nullptr;   // (its black[], noise[] per CFA position of this frame)
    int orientation = 0;              // degrees clockwise the picture is to be turned to be upright
    int64_t unixSeconds = 0;          // when it was taken (local time; 0: unknown)
    bool lossless = true;
};

// The whole file in `out`. False (and `error`) if the still can't be written.
bool encodeStill(const Still& still, std::vector<uint8_t>& out, std::string* error);
// Written to `path` (whole or not at all: a .tmp beside it, renamed).
bool writeStill(const std::string& path, const Still& still, std::string* error, uint64_t* bytes = nullptr);

// EXIF / TIFF Orientation for a picture to be turned clockwise by `degrees` (0, 90, 180, 270)
int tiffOrientation(int degrees);

}  // namespace mlvcam::dng
