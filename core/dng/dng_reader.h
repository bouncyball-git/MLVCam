// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// MLVCam's own stills read back (as dng_writer writes them): the raw frame (lossless JPEG or
// uncompressed) and the phone's metadata from IFD0's tags (colour, calibration and forward
// matrices, illuminants, as-shot neutral, black and white levels, the GainMap opcodes as the lens
// shading map), for the player's renderer: a still shown in a fraction of the time Android's DNG
// decoder takes. Another DNG (big-endian, tiled, another CFA, another compression...) is refused:
// the caller falls back to a general decoder.
#pragma once

#include "mlv/mlv_phone.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mlvcam::dng {

struct RawStill {
    // (another Bayer pattern than RGGB: read from its first red, a row or column fewer each side,
    // so RGGB; fileWidth x fileHeight and pattern the file's own)
    int width = 0, height = 0, bits = 0;
    std::vector<uint16_t> raw;   // width x height, RGGB
    int fileWidth = 0, fileHeight = 0;
    std::string pattern;         // the file's CFA, "RGGB", "GBRG"...
    // as the renderer takes them: the camera's active array and recorded area the whole image
    // (the GainMaps span it corner to corner), the frame's black, white, neutral and map
    PhoneCamera camera;
    PhoneFrame frame;
    int rotation = 0;            // degrees clockwise to be upright (TIFF Orientation)
    // for the file's information
    int compression = 0;         // TIFF's: 7 lossless JPEG, 1 none
    std::string make, model, software, dateTime;
    double exposureTime = 0, fNumber = 0, focalLength = 0;   // EXIF's (s, f/, mm; 0 none)
    int iso = 0;
};

// False (and `error`) if it isn't a still read here. `pixels` false: the tags only (raw empty).
bool readStill(const uint8_t* data, size_t size, RawStill& out, std::string* error, bool pixels = true);

}  // namespace mlvcam::dng
