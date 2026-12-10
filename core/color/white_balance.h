// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// White balance by colour temperature and tint, from a camera's own calibration (DNG's rules): the
// white of a temperature (on the Planckian locus, or off it by a tint) in the camera's RGB, i.e. the
// as-shot neutral a raw frame lit by it would have; and the other way, a neutral's temperature and
// tint. Tint as Adobe's: across the locus in CIE 1960 uv, 1 = 1/3000 of it, + magenta, - green.
#pragma once

#include <array>

#include "mlv/mlv_phone.h"

namespace mlvcam::color {

// The correlated colour temperature (K) of an EXIF LightSource code (0: unknown)
double illuminantKelvin(int lightSource);

// The CIE 1931 xy of the Planckian locus at `kelvin` (1667 to 25000 K: Kim et al.'s cubics)
std::array<double, 2> planckXy(double kelvin);

// The xy of a temperature off the locus by `tint`
std::array<double, 2> whiteXy(double kelvin, double tint);

// The camera's neutral (camera RGB of a white at `kelvin` and `tint`, green 1): its XYZ -> camera
// matrices (with CameraCalibration where given) weighted by 1 / CCT between their illuminants
std::array<double, 3> neutralAt(const PhoneCamera& camera, double kelvin, double tint = 0);

// White-balanced camera RGB -> linear sRGB at `kelvin`: the forward matrices (to XYZ D50) weighted
// as above, then D50 XYZ -> sRGB (Bradford). False (`out` untouched): the camera has none
bool cameraToSrgb(const PhoneCamera& camera, double kelvin, double out[9]);

// The temperature (K, 1800 to 15000) and tint (-150 to 150) whose neutral is `neutral` (R/G and B/G,
// as near as they go); {0, 0} if the neutral or the camera's matrices are none
struct Temperature {
    double kelvin = 0, tint = 0;
};
Temperature temperatureOf(const PhoneCamera& camera, const double neutral[3]);
inline double kelvinOf(const PhoneCamera& camera, const double neutral[3]) { return temperatureOf(camera, neutral).kelvin; }

}  // namespace mlvcam::color
