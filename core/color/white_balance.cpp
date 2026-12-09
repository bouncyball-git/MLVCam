// SPDX-License-Identifier: GPL-2.0-or-later
#include "color/white_balance.h"

#include <algorithm>
#include <cmath>

namespace mlvcam::color {

double illuminantKelvin(int s) {
    switch (s) {
        case 1: case 4: case 9: return 5500;   // daylight, flash, fine weather
        case 2: case 14: return 4150;          // fluorescent, cool white fluorescent
        case 3: case 17: return 2856;          // tungsten, standard A
        case 10: return 6500;                  // cloudy
        case 11: return 7500;                  // shade
        case 12: return 6430;                  // daylight fluorescent
        case 13: return 5000;                  // day white fluorescent
        case 15: return 3450;                  // white fluorescent
        case 18: return 4874;                  // standard B
        case 19: return 6774;                  // standard C
        case 20: return 5503;                  // D55
        case 21: return 6504;                  // D65
        case 22: return 7504;                  // D75
        case 23: return 5003;                  // D50
        case 24: return 3200;                  // ISO studio tungsten
        default: return 0;
    }
}

std::array<double, 2> planckXy(double t) {
    t = std::clamp(t, 1667.0, 25000.0);
    const double i = 1e3 / t, i2 = i * i, i3 = i2 * i;
    const double x = t <= 4000 ? -0.2661239 * i3 - 0.2343589 * i2 + 0.8776956 * i + 0.179910
                               : -3.0258469 * i3 + 2.1070379 * i2 + 0.2226347 * i + 0.240390;
    const double x2 = x * x, x3 = x2 * x;
    const double y = t <= 2222 ? -1.1063814 * x3 - 1.34811020 * x2 + 2.18555832 * x - 0.20219683
                   : t <= 4000 ? -0.9549476 * x3 - 1.37418593 * x2 + 2.09137015 * x - 0.16748867
                               : 3.0817580 * x3 - 5.87338670 * x2 + 3.75112997 * x - 0.37001483;
    return {x, y};
}

namespace {

using M3 = std::array<double, 9>;

M3 Of(const Rational* r) {
    M3 m{};
    for (int i = 0; i < 9; ++i) m[size_t(i)] = r[i].value();
    return m;
}

M3 Mul(const M3& a, const M3& b) {
    M3 m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            for (int k = 0; k < 3; ++k) m[size_t(r * 3 + c)] += a[size_t(r * 3 + k)] * b[size_t(k * 3 + c)];
    return m;
}

bool Any(const M3& m) {
    return std::any_of(m.begin(), m.end(), [](double v) { return v != 0; });
}

// Two illuminants' matrices weighted by 1/CCT at `kelvin` (one alone: it)
M3 Weighted(const PhoneCamera& c, M3 m1, M3 m2, double kelvin) {
    double t1 = illuminantKelvin(c.illuminant1), t2 = illuminantKelvin(c.illuminant2);
    if (!(c.flags & PhoneCamera::kIlluminant2) || !Any(m2) || t1 <= 0 || t2 <= 0 || t1 == t2) return m1;
    if (t1 > t2) {
        std::swap(t1, t2);
        std::swap(m1, m2);
    }
    const double g = std::clamp((1 / kelvin - 1 / t2) / (1 / t1 - 1 / t2), 0.0, 1.0);   // (1: the lower's)
    M3 m{};
    for (size_t i = 0; i < 9; ++i) m[i] = g * m1[i] + (1 - g) * m2[i];
    return m;
}

// XYZ -> camera at `kelvin`: the calibration's matrices (with CameraCalibration) weighted
M3 XyzToCamera(const PhoneCamera& c, double kelvin) {
    M3 m1 = Of(c.colorMatrix1), m2 = Of(c.colorMatrix2);
    if (c.flags & PhoneCamera::kCalibration) {
        m1 = Mul(Of(c.calibration1), m1);
        m2 = Mul(Of(c.calibration2), m2);
    }
    return Weighted(c, m1, m2, kelvin);
}

}  // namespace

std::array<double, 3> neutralAt(const PhoneCamera& camera, double kelvin) {
    const auto [x, y] = planckXy(kelvin);
    const double xyz[3] = {x / y, 1, (1 - x - y) / y};
    const M3 m = XyzToCamera(camera, kelvin);
    std::array<double, 3> n{};
    for (int r = 0; r < 3; ++r)
        for (int k = 0; k < 3; ++k) n[size_t(r)] += m[size_t(r * 3 + k)] * xyz[k];
    if (n[1] <= 0) return {1, 1, 1};
    return {n[0] / n[1], 1, n[2] / n[1]};
}

bool cameraToSrgb(const PhoneCamera& camera, double kelvin, double out[9]) {
    if (!(camera.flags & PhoneCamera::kForward) || !Any(Of(camera.forward1))) return false;
    const M3 fm = Weighted(camera, Of(camera.forward1), Of(camera.forward2), kelvin);
    const M3 srgb = {3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415, 0.0334540, 0.0719453, -0.2289914, 1.4052427};
    const M3 m = Mul(srgb, fm);
    std::copy(m.begin(), m.end(), out);
    return true;
}

double kelvinOf(const PhoneCamera& camera, const double neutral[3]) {
    if (!(neutral[0] > 0 && neutral[1] > 0 && neutral[2] > 0) || !Any(Of(camera.colorMatrix1))) return 0;
    const double r = std::log(neutral[0] / neutral[1]), b = std::log(neutral[2] / neutral[1]);
    // (the mireds from 1800 K to 15000 K, a step each, then halved about the nearest)
    double best = 0, bestErr = 1e300;
    auto at = [&](double mired) {
        const auto n = neutralAt(camera, 1e6 / mired);
        const double dr = std::log(n[0]) - r, db = std::log(n[2]) - b;
        const double err = dr * dr + db * db;
        if (err < bestErr) bestErr = err, best = mired;
    };
    for (double m = 1e6 / 15000; m <= 1e6 / 1800; m += 1) at(m);
    for (double step = 0.5; step > 0.01; step /= 2) {
        const double c = best;
        at(c - step);
        at(c + step);
    }
    return 1e6 / best;
}

}  // namespace mlvcam::color
