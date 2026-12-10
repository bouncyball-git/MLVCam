// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// Lossless JPEG (ITU T.81 process 14, "LJ92") encoder for raw Bayer frames, writing into the
// caller's memory (an MLV frame slot). Its streams decode with liblj92 as MLV-App, MLVRaw Lab and
// Magic Lantern's mlv_dump use it, in one of the two layouts their files are known to have:
//
//  - MlvApp: one component, predictor 6 (Rb + (Ra - Rc) / 2), the frame as an image of 2w x h/2
//    (two Bayer rows a row): above is the same colour two rows up. MLV-App's own LJ92 export.
//  - Camera: two interleaved components, predictor 1 (Ra), an image of w/2 x h: left is the same
//    colour two pixels away. Canon's cameras (Magic Lantern's LJ92 MLVs).
//
// The design of the bit writer and the one-lookup-a-sample table is MLVRaw Lab's fast encoder
// (third_party/liblj92, MIT, Andrew Baldwin and MLVRaw Lab); the Huffman table is JPEG's optimal
// one (Annex K.2, K.3, as libjpeg's jpeg_gen_optimal_table).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mlvcam::lj92 {

enum class Layout { MlvApp, Camera };

struct Image {
    const uint16_t* data = nullptr;  // top-left value
    int width = 0, height = 0;       // even
    size_t stride = 0;               // values from a row to the next (>= width)
    int bits = 10;                   // precision: every value below 1 << bits (2 .. 16)
    // Lossy (lj92_curve.h): each value through `curve` (1 << bits entries) to a code below
    // 1 << curveBits, the stream's precision then curveBits; none: lossless
    const uint16_t* curve = nullptr;
    int curveBits = 0;
};

class Encoder {
public:
    struct Options {
        Layout layout = Layout::MlvApp;
        // One pass: the Huffman table from the previous frame's statistics (every size category
        // kept), instead of a first pass over this frame. The first frame is two-pass.
        bool reuseTable = false;
        // The entropy coder: Auto, the chunked one in NEON on arm64, else the scalar one; or one of
        // them: Chunked (NEON where built), ChunkedPlain (its plain C++ form, for tests). All write
        // the same streams.
        enum class Coder { Auto, Scalar, Chunked, ChunkedPlain };
        Coder coder = Coder::Auto;
    };
    // Auto's coder here: NEON (arm64) or not
    static bool neon();

    Encoder() : Encoder(Options{}) {}
    explicit Encoder(const Options& options);

    // Encodes `image` into `out`. Returns the stream's bytes, or 0 if it doesn't fit in `capacity`
    // or the image is invalid (odd size, too large for JPEG or too narrow: Camera's 4 wide at
    // least, precision out of range).
    size_t encode(const Image& image, uint8_t* out, size_t capacity);

    // The stream's bytes at most for a frame of `pixels` (every sample 32 bits, all stuffed)
    static size_t worstCase(size_t pixels) { return pixels * 4 * 2 + 1024; }

    // The last frame's statistics: how many samples had each size category (one pass: in every
    // 4th row)
    const uint32_t* histogram() const { return hist_; }

private:
    struct Table {
        uint8_t bits[17] = {};     // codes of each length 1..16
        uint8_t values[17] = {};   // the categories, by code length
        int count = 0;
        uint32_t code[17] = {};    // each category's code
        uint8_t length[17] = {};   // and its length (0: none)
    };
    static void BuildTable(const uint64_t* freq, Table* t);
    void Diffs(const Image& im, int jpegRow, int16_t* d) const;
    const uint16_t* Row(const Image& im, int y) const;   // a frame row (through the curve, if any)
    size_t Header(const Image& im, uint8_t* out) const;

    Options options_;
    std::vector<int16_t> diffs_;
    mutable std::vector<uint16_t> mapped_;   // the last 4 rows through the curve
    mutable int mappedRow_[4] = {-1, -1, -1, -1};
    std::vector<uint64_t> chunkBits_;   // the chunked coder's: four samples' bits merged
    std::vector<uint32_t> chunkLens_;   // and their length (over 64: not merged)
    std::vector<uint8_t> rowBytes_;     // a row's bytes before stuffing
    std::vector<uint64_t> lookup_;  // per difference: (code, value bits) << 16 | category << 8 | count
    uint32_t hist_[17] = {};
    bool haveHist_ = false;
    Table table_;
};

}  // namespace mlvcam::lj92
