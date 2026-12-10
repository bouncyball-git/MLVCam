// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

//
// A faster decoder for the LJ92 streams MLVs hold: one Huffman table, predictor 1 (1 to 4
// components: camera frames are 2) or predictor 6 (1 component: MLV-App's frames). Where it
// decodes a stream, the values are liblj92's (lj92_open + lj92_decode, the image written whole),
// value for value, damaged data included: it reads the bits as liblj92 does (a marker or the end
// reads as zeros). Any other stream it leaves to liblj92 (decode() returns false).
//
// Up to three samples a table lookup: an entry, indexed by the next 12 bits, holds the
// differences of the whole samples (code and value bits) that fit in them; longer ones are read
// from the full table. The differences go straight into the image; each row's prediction then
// runs in place.
#pragma once

#include <cstddef>
#include <cstdint>

namespace mlvcam::lj92 {

struct StreamInfo {
    int width = 0, height = 0;   // the frame header's (X: per row, in samples of every component)
    int bits = 0, components = 0, predictor = 0;
};

// Reads a stream's headers: false if it isn't one decode() handles
bool streamInfo(const uint8_t* data, size_t size, StreamInfo* info);

// Decodes the stream into `out` (`count` values: width x components x height, row by row); false
// if it isn't one handled here (nothing then written) or count doesn't match
bool decode(const uint8_t* data, size_t size, uint16_t* out, size_t count);

}  // namespace mlvcam::lj92
