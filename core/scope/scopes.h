// The exposure aids and scopes, from the raw frame itself (what is recorded, not the camera's
// processed preview): one pass over its 2x2 Bayer cells, one cell every `step` pixels, gives
// - the overlay: a picture of the cells (the raw frame's way, its first row first), RGBA: R the
//   white-balanced luminance in stops below the clip (0 = kStops under or less, 255 = the clip or
//   over), G the brightest raw channel of the cell, linear, of the range (255 = the white level):
//   zebras and false colour drawn from it over the preview by its shader;
// - the histogram: each raw channel's cells (R, the two greens' mean, B; not balanced: each clips at
//   the same white) in kBins of stops below the clip, the clipped counted apart;
// - the waveform: per column of the picture as it's held (kCols, along the frame's x or y, either
//   way), the cells' luminance in kLevels of stops; or the parade: each raw channel's, as the
//   histogram's;
// - the vectorscope: the cells white-balanced, to linear sRGB by the camera's matrix, Rec.709's
//   curve, as Cb (across) and Cr (up) in a kVec x kVec grid (the darkest left out: noise).
// The black level is taken off each CFA position's own; the lens's shading isn't undone (the
// corners as dark as the file has them).
//
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mlvcam::scope {

constexpr int kStops = 12;     // (the stops shown below the clip)
constexpr int kBins = 120;     // (the histogram's: a tenth of a stop each)
constexpr int kCols = 256;     // (the waveform's columns)
constexpr int kLevels = 120;   // (its rows: a tenth of a stop each, the clip on top)
constexpr int kVec = 128;      // (the vectorscope's side)

enum What : int {
    kOverlay = 1,
    kHistogram = 2,
    kWaveform = 4,
    kParade = 8,
    kVector = 16,
};

struct Frame {
    const uint16_t* pixels = nullptr;   // the first red at (0, 0): R G / G B
    size_t stride = 0;                  // (in pixels)
    int width = 0, height = 0;
    float black[4] = {};                // R, G (R's row), G (B's row), B
    float white = 0;
    float gain[3] = {1, 1, 1};          // the white balance (R, G, B; G 1)
    float toSrgb[9] = {};               // white-balanced camera RGB -> linear sRGB (the vectorscope's)
};

struct Settings {
    int what = 0;           // (What, or'ed)
    int step = 4;           // (a cell every `step` pixels: even)
    int axis = 0;           // the waveform's across: 0 the frame's x, 1 its y
    bool reversed = false;  // (right to left, bottom to top)
};

struct Result {
    int what = 0;
    int width = 0, height = 0;           // (the overlay's)
    std::vector<uint8_t> overlay;        // width x height RGBA
    std::vector<uint32_t> histogram;     // 3 x kBins (R, G, B; the bottom stop first)
    uint32_t clipped[3] = {};            // (R, G, B: at the clip)
    uint32_t cells = 0;
    std::vector<uint16_t> waveform;      // 1 (luminance) or 3 (the parade) x kCols x kLevels (the clip's level last)
    std::vector<uint16_t> vector;        // kVec x kVec (Cr's top row first)
    // (Sample's own: its tables by a raw value, for the range they were made for)
    int cacheRange = -1;
    std::vector<uint16_t> indexCache;
    std::vector<uint8_t> linearCache;
};

// One frame's: `out` as `s.what` asks (the rest left empty)
void Sample(const Frame& f, const Settings& s, Result& out);

// Stops below the clip as the overlay's R says them (0..255), and back
inline float StopsOf(int code) { return float(code) / 255.0f * kStops - kStops; }

}  // namespace mlvcam::scope
