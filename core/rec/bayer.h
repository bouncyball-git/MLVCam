// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// Bayer frame operations of the recorder's staging copy: a copy clipped to a bit depth, and 2x2
// binning (each output value the sum of the four input values of its colour in a 4x4 block: a
// Bayer frame of half the size, two bits more, nothing lost to rounding).
#pragma once

#include <cstddef>
#include <cstdint>

namespace mlvcam {

// `width` x `height` values from `in` (`inStride` values a row) to `out` (`width` a row), each
// at most `top`.
void copyClipped(const uint16_t* in, size_t inStride, int width, int height, uint16_t top, uint16_t* out);

// A Bayer frame of (2 width) x (2 height) values at `in` (any CFA; its 2x2 cell at the top left)
// binned to width x height at `out` (`width` a row; the same CFA): out(x, y) = the sum of the
// input's four values of its colour in the 4x4 block at (4 (x / 2), 4 (y / 2)), each at most
// `top`. `width` and `height` even.
void binBayer2x2(const uint16_t* in, size_t inStride, int width, int height, uint16_t top, uint16_t* out);

}  // namespace mlvcam
