// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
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

std::array<double, 2> whiteXy(double kelvin, double tint) {
    const auto xy = planckXy(kelvin);
    if (tint == 0) return xy;
    auto uv = [](std::array<double, 2> p) {
        const double d = -2 * p[0] + 12 * p[1] + 3;
        return std::array<double, 2>{4 * p[0] / d, 6 * p[1] / d};
    };
    // the locus's normal at the temperature (toward green: v up), Duv = -tint / 3000 along it
    const double t = std::clamp(kelvin, 1700.0, 24000.0);
    const auto a = uv(planckXy(t * 0.99)), b = uv(planckXy(t * 1.01)), p = uv(xy);
    double nu = -(b[1] - a[1]), nv = b[0] - a[0];
    if (nv < 0) nu = -nu, nv = -nv;
    const double len = std::hypot(nu, nv);
    const double duv = -tint / 3000;
    const double u = p[0] + duv * nu / len, v = p[1] + duv * nv / len;
    const double d = 2 * u - 8 * v + 4;
    return {3 * u / d, 2 * v / d};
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

std::array<double, 3> neutralAt(const PhoneCamera& camera, double kelvin, double tint) {
    const auto [x, y] = whiteXy(kelvin, tint);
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

Temperature temperatureOf(const PhoneCamera& camera, const double neutral[3]) {
    if (!(neutral[0] > 0 && neutral[1] > 0 && neutral[2] > 0) || !Any(Of(camera.colorMatrix1))) return {};
    const double r = std::log(neutral[0] / neutral[1]), b = std::log(neutral[2] / neutral[1]);
    auto residual = [&](double mired, double tint, double out[2]) {
        const auto n = neutralAt(camera, 1e6 / mired, tint);
        out[0] = std::log(n[0]) - r;
        out[1] = std::log(n[2]) - b;
    };
    // a start on the locus (the mireds from 1800 K to 15000 K, 5 apart: the nearest in R/G, B/G),
    // then Newton's steps in mireds and tint together
    const double lo = 1e6 / 15000, hi = 1e6 / 1800;
    double m = lo, t = 0, best = 1e300, f[2];
    for (double k = lo; k <= hi; k += 5) {
        residual(k, 0, f);
        const double e = f[0] * f[0] + f[1] * f[1];
        if (e < best) best = e, m = k;
    }
    // (a calibration whose neutrals go negative there, their logs NaN: none on the locus, none at
    // all; a step that isn't finite, the search ends where it was)
    if (best == 1e300) return {};
    for (int i = 0; i < 20; ++i) {
        double f0[2], fm[2], ft[2];
        residual(m, t, f0);
        if (f0[0] * f0[0] + f0[1] * f0[1] < 1e-14) break;
        residual(m + 0.5, t, fm);
        residual(m, t + 0.5, ft);
        const double a = (fm[0] - f0[0]) / 0.5, c = (ft[0] - f0[0]) / 0.5;
        const double bb = (fm[1] - f0[1]) / 0.5, d = (ft[1] - f0[1]) / 0.5;
        const double det = a * d - c * bb;
        if (std::fabs(det) < 1e-18) break;
        const double nm = m - (d * f0[0] - c * f0[1]) / det, nt = t - (a * f0[1] - bb * f0[0]) / det;
        if (!std::isfinite(nm) || !std::isfinite(nt)) break;
        m = std::clamp(nm, lo, hi);
        t = std::clamp(nt, -150.0, 150.0);
    }
    if (!std::isfinite(m) || !std::isfinite(t)) return {};
    return {1e6 / m, t};
}

}  // namespace mlvcam::color
