// White balance by colour temperature, from a camera's own calibration (DNG's rules): the white of a
// temperature (on the Planckian locus) in the camera's RGB, i.e. the as-shot neutral a raw frame
// lit by it would have; and the other way, the temperature of a neutral (its R/B balance).
//
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>

#include "mlv/mlv_phone.h"

namespace mlvcam::color {

// The correlated colour temperature (K) of an EXIF LightSource code (0: unknown)
double illuminantKelvin(int lightSource);

// The CIE 1931 xy of the Planckian locus at `kelvin` (1667 to 25000 K: Kim et al.'s cubics)
std::array<double, 2> planckXy(double kelvin);

// The camera's neutral (camera RGB of a white at `kelvin`, green 1): its XYZ -> camera matrices
// (with CameraCalibration where given) weighted by 1 / CCT between their illuminants
std::array<double, 3> neutralAt(const PhoneCamera& camera, double kelvin);

// White-balanced camera RGB -> linear sRGB at `kelvin`: the forward matrices (to XYZ D50) weighted
// as above, then D50 XYZ -> sRGB (Bradford). False (`out` untouched): the camera has none
bool cameraToSrgb(const PhoneCamera& camera, double kelvin, double out[9]);

// The temperature (K, 1800 to 15000) whose neutral is nearest `neutral` in R/G and B/G (on a log
// scale); 0 if the neutral or the camera's matrices are none
double kelvinOf(const PhoneCamera& camera, const double neutral[3]);

}  // namespace mlvcam::color
