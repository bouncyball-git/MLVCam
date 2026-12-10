// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "rec/bayer.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace mlvcam {

void copyClipped(const uint16_t* in, size_t inStride, int width, int height, uint16_t top, uint16_t* out) {
    for (int y = 0; y < height; ++y) {
        const uint16_t* src = in + size_t(y) * inStride;
        uint16_t* dst = out + size_t(y) * width;
        for (int x = 0; x < width; ++x) dst[x] = std::min(src[x], top);   // (vectorized: a copy's speed)
    }
}

void binBayer2x2(const uint16_t* in, size_t inStride, int width, int height, uint16_t top, uint16_t* out) {
    // an output row y: input rows r = 4 (y / 2) + (y & 1) and r + 2 summed (`v`), then each output
    // value x two of those sums: v[2x - (x & 1)] + v[2x - (x & 1) + 2]
    thread_local std::vector<uint32_t> v;   // (32 bits: four 16-bit values don't overflow)
    v.resize(size_t(width) * 2);
    for (int y = 0; y < height; ++y) {
        const int r = 4 * (y >> 1) + (y & 1);
        const uint16_t* a = in + size_t(r) * inStride;
        const uint16_t* b = a + 2 * inStride;
        uint32_t* s = v.data();
        for (int x = 0; x < width * 2; ++x) s[x] = uint32_t(a[x]) + b[x];
        uint16_t* dst = out + size_t(y) * width;
        for (int c = 0; c < width / 2; ++c) {
            const uint32_t* q = s + 4 * c;
            dst[2 * c] = uint16_t(std::min<uint32_t>(q[0] + q[2], top));
            dst[2 * c + 1] = uint16_t(std::min<uint32_t>(q[1] + q[3], top));
        }
    }
}

}  // namespace mlvcam
