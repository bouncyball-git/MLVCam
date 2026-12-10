// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A recording's frame data written straight into its slot, as the Writer says it is stored:
// lossless JPEG (in the recording's layout, no larger than Writer::maxFrameBytes; through the
// recording's curve if it is lossy) or bit-packed.
// The image is read where it is (the camera's buffer, a crop of it: a pointer and a row stride).
//
// One per compression thread (it keeps the encoder's table and buffers).
#pragma once

#include "lj92/lj92_encoder.h"
#include "mlv/mlv_writer.h"

#include <vector>

namespace mlvcam {

class FrameEncoder {
public:
    // `reuseTable`: LJ92 in one pass, the table from this thread's previous frame
    explicit FrameEncoder(const Writer& writer, bool reuseTable = true);

    // Writes `image` (the recording's width, height and bit depth) to `out` (`capacity` bytes;
    // Writer::maxFrameBytes is enough). Returns the bytes written; 0 if it can't be stored: an
    // LJ92 frame larger than MLV-App's buffer for it (noise filling every bit), a wrong size.
    size_t encode(const lj92::Image& image, uint8_t* out, size_t capacity);

private:
    const Writer& writer_;
    lj92::Encoder lj92_;
    std::vector<uint16_t> gather_;  // (a strided image whose rows don't end on a packed word)
};

}  // namespace mlvcam
