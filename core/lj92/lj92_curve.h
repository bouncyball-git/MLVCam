// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

//
// Lossy LJ92: the values through a curve onto fewer codes, then coded losslessly; a CURV block
// (current MLV-App and MLVRaw Lab apply it to any frame after decoding) takes the codes back. The
// curve follows the sensor's noise: a code covers a step of `step` times the noise at its values
// (photon noise grows with the signal: the steps grow with it), never under 1; black and white
// each a code of their own (black exact, clipped highlights still white); each code back to its
// values' middle. At half the noise the error is ~14% of the noise (it adds ~1% to it).
#pragma once

#include <cstdint>
#include <vector>

namespace mlvcam::lj92 {

struct Curve {
    std::vector<uint16_t> encode;   // each value (0 .. 2^valueBits - 1) to its code
    std::vector<uint16_t> decode;   // each code (0 .. 2^bits - 1) to its value: the CURV block
    int bits = 0;                   // the codes' (the LJ92 stream's precision)
    bool empty() const { return encode.empty(); }
};

// `noise`: the frame's noise profile, (S, O) for each of its 4 CFA positions, as Android's
// SENSOR_NOISE_PROFILE: the noise's variance S x + O at signal x, x from black (0) to white (1)
// (the curve takes the least noise of the four); `step` in noise (0.5: "fine", 1: "small")
Curve noiseCurve(int black, int white, int valueBits, const double* noise, double step);

}  // namespace mlvcam::lj92
