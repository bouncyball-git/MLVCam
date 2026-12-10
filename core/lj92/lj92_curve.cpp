// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "lj92/lj92_curve.h"

#include <algorithm>
#include <cmath>

namespace mlvcam::lj92 {

Curve noiseCurve(int black, int white, int valueBits, const double* noise, double step) {
    Curve c;
    if (valueBits < 2 || valueBits > 16 || !noise || step <= 0) return c;
    const int top = (1 << valueBits) - 1;
    black = std::clamp(black, 0, top);
    white = std::clamp(white, black + 1, top + 1);   // (top + 1: nothing clipped in range)
    const double range = std::max(1, white - black);
    // the noise (in values) `d` over black: the least of the four positions'
    auto sigma = [&](double d) {
        double v = 1e300;
        for (int p = 0; p < 4; ++p) v = std::min(v, noise[2 * p] * std::max(0.0, d) / range + noise[2 * p + 1]);
        return range * std::sqrt(std::max(0.0, v));
    };
    auto width = [&](double d) { return std::max(1, int(std::lround(step * sigma(d)))); };

    // the codes' first values: under black down from it in steps of the noise at black; black alone;
    // over it each step the noise's at its start; white on alone
    std::vector<int> starts;
    const int w0 = width(0);
    for (int x = black - w0; x > 0; x -= w0) starts.push_back(x);
    starts.push_back(0);
    std::reverse(starts.begin(), starts.end());
    if (black > 0 && starts.back() != black) starts.push_back(black);
    if (black == 0) starts = {0};
    for (int x = black + 1; x < white && x <= top; x += width(x - black)) starts.push_back(x);
    if (white <= top) starts.push_back(white);
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());

    const int codes = int(starts.size());
    c.bits = 2;
    while ((1 << c.bits) < codes) ++c.bits;
    c.encode.resize(size_t(top) + 1);
    c.decode.assign(size_t(1) << c.bits, 0);
    for (int k = 0; k < codes; ++k) {
        const int a = starts[size_t(k)], b = k + 1 < codes ? starts[size_t(k) + 1] - 1 : top;
        for (int x = a; x <= b; ++x) c.encode[size_t(x)] = uint16_t(k);
        // back to the middle (halves to even: no bias one way); white on: white
        c.decode[size_t(k)] = uint16_t(a == white ? white : std::nearbyint((a + b) / 2.0));
    }
    for (size_t k = size_t(codes); k < c.decode.size(); ++k) c.decode[k] = c.decode[size_t(codes) - 1];
    return c;
}

}  // namespace mlvcam::lj92
