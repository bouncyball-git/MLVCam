// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A photo-like raw Bayer frame for timing and sizing the encoder when no real one is at hand: a
// scene (smooth light, a few hard edges, fine texture, colour per channel) under a phone sensor's
// noise (sqrt(S x + O), x the signal 0..1, as Android's SENSOR_NOISE_PROFILE gives it), at a
// black and white level. Not a real camera's: a real frame decides layouts and ratios.
#pragma once

#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace mlvcam {

struct BayerSynth {
    int width = 4000, height = 3000;
    int bits = 10, black = 64;
    double noiseS = 3e-4, noiseO = 2e-6;  // ~ ISO 100 to 200 on a phone
    double exposure = 0.45;               // the scene's middle, 0..1
    uint32_t seed = 1;
};

// RGGB, values within the bit depth, row by row (stride = width)
inline std::vector<uint16_t> makeBayer(const BayerSynth& p, int frame = 0) {
    std::vector<uint16_t> v(size_t(p.width) * p.height);
    std::mt19937 rng(p.seed + uint32_t(frame) * 7919u);
    std::normal_distribution<float> gauss(0.f, 1.f);
    const int white = (1 << p.bits) - 1;
    const double range = white - p.black;
    const double gain[4] = {0.55, 1.0, 1.0, 0.7};  // R, G, G, B under daylight
    const double shift = frame * 3.0;              // the scene moves a little between frames
    for (int y = 0; y < p.height; ++y) {
        for (int x = 0; x < p.width; ++x) {
            const double fx = (x + shift) / p.width, fy = double(y) / p.height;
            double s = 0.25 + 0.6 * fx * (1 - 0.5 * fy);                                   // light
            s *= 1 + 0.15 * std::sin(fx * 31) * std::cos(fy * 23);                        // shading
            if ((x / 400 + y / 300) % 3 == 0) s *= 0.35;                                  // edges
            s *= 1 + 0.08 * std::sin((x + shift) * 0.21) * std::sin(y * 0.17);            // texture
            if (fx > 0.7 && fy < 0.25) s = 1.4;                                           // a clipped sky
            const int c = (y & 1) * 2 + (x & 1);
            double sig = std::fmin(1.0, s * p.exposure * 2 * gain[c]);
            sig += gauss(rng) * std::sqrt(p.noiseS * sig + p.noiseO);
            const double val = p.black + sig * range;
            v[size_t(y) * p.width + x] = uint16_t(val < 0 ? 0 : val > white ? white : std::lround(val));
        }
    }
    return v;
}

}  // namespace mlvcam
