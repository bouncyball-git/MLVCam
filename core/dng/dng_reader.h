// MLVCam's own stills read back (as dng_writer writes them): the raw frame (lossless JPEG or
// uncompressed) and the phone's metadata from IFD0's tags (colour, calibration and forward
// matrices, illuminants, as-shot neutral, black and white levels, the GainMap opcodes as the lens
// shading map), for the player's renderer: a still shown in a fraction of the time Android's DNG
// decoder takes. Another DNG (big-endian, tiled, another CFA, another compression...) is refused:
// the caller falls back to a general decoder.
//
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "mlv/mlv_phone.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mlvcam::dng {

struct RawStill {
    int width = 0, height = 0, bits = 0;
    std::vector<uint16_t> raw;   // width x height, RGGB
    // as the renderer takes them: the camera's active array and recorded area the whole image
    // (the GainMaps span it corner to corner), the frame's black, white, neutral and map
    PhoneCamera camera;
    PhoneFrame frame;
    int rotation = 0;            // degrees clockwise to be upright (TIFF Orientation)
};

// False (and `error`) if it isn't a still read here
bool readStill(const uint8_t* data, size_t size, RawStill& out, std::string* error);

}  // namespace mlvcam::dng
