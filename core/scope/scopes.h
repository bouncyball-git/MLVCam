// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The exposure aids and scopes, from the raw frame itself (what is recorded, not the camera's
// processed preview): one pass over its 2x2 Bayer cells, one cell every `step` pixels, gives
// - the overlay: a picture of the cells (the raw frame's way, its first row first), RGBA: R the
//   white-balanced luminance in stops below the clip (0 = kStops under or less, 255 = the clip or
//   over), G the brightest raw channel of the cell, linear, of the range (255 = the white level):
//   zebras and false colour drawn from it over the preview by its shader;
// - the histogram: each raw channel's values (R, both greens, B; not balanced: each clips at the
//   same white) in kBins of stops below the clip, the clipped counted apart (cells, a green clipped
//   either one): counted by raw value, each value's count then spread over the stops it spans (the
//   shadows' few values a smooth curve, not a comb of empty bins), 16 to a value;
// - the waveform: per column of the picture as it's held (kCols, along the frame's x or y, either
//   way), the cells' luminance in kLevels of stops; or the parade: each raw channel's, as the
//   histogram's;
// - the vectorscope: the cells white-balanced, to linear sRGB by the camera's matrix, brought up
//   so middle grey is 18%, Rec.709's curve, as Cb (across) and Cr (up) in a kVec x kVec grid (the
//   darkest left out: noise; over the white, clipped as a picture would be).
// The black level is taken off each CFA position's own; the lens's shading (the camera's map, when
// given) undone for all but the clipping (a value clipped is clipped whatever its gain): the
// stops as a developed picture has them, not the corners' fall-off.
#pragma once

#include "color/grade.h"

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
    // the lens's shading map: mapW x mapH gains a plane, four planes (R, G of R's row, G of B's
    // row, B), over the whole frame (its corners on the frame's); null: none
    const float* shading = nullptr;
    int mapW = 0, mapH = 0;
    float noise = 0;                    // the read noise (the noise at black), of the range; 0: not known
};

// The picture's own values (the scopes' Look): white-balanced camera RGB of the range (1: the clip;
// each channel at most 1) to the picture's encoded values, 0 .. 1, in place
struct Develop {
    virtual ~Develop() = default;
    virtual void operator()(float rgb[3]) const = 0;
};

struct Settings {
    int what = 0;           // (What, or'ed)
    int step = 4;           // (a cell every `step` pixels: even)
    int threads = 1;        // (the rows in this many bands, a thread each; 1 .. 8)
    int axis = 0;           // the waveform's across: 0 the frame's x, 1 its y
    bool reversed = false;  // (right to left, bottom to top)
    float grey = -3.5f;     // middle grey, stops under the clip: the vectorscope's picture
                            // developed with it at 18% (its colours as bright as a picture's)
    // the vectorscope's picture with a look (the player's, as its picture has it): saturation and
    // vibrance about the luminance, then contrast round grey (a power of the brightest channel's
    // ratio to it); 1, 0, 1: none
    float saturation = 1, vibrance = 0, contrast = 1;
    float exposure = 0;     // (its stops: brighter or darker first)
    color::Grade grade;     // (the wheels': on its encoded values, last)
    // the histogram, waveform and parade of the picture as it's shown (its encoded values: kBins
    // and kLevels evenly over 0 .. 1; the clipped: at the raw's clip or the picture's top), not
    // the raw's stops; null: the raw's
    const Develop* develop = nullptr;
};

struct Result {
    int what = 0;
    int width = 0, height = 0;           // (the overlay's)
    std::vector<uint8_t> overlay;        // width x height RGBA
    std::vector<uint32_t> histogram;     // 3 x kBins (R, G, B; the bottom stop first)
    uint32_t clipped[3] = {};            // (R, G, B: at the clip)
    uint32_t cells = 0;
    float floor = 0;                     // the noise floor: stops under the clip (where the signal is
                                         // as large as the read noise); 0: not known
    bool developed = false;              // (Settings' develop: the picture's values, 0 .. 1)
    float greyLevel = 0;                 // (developed: middle grey's, its luma)
    std::vector<uint16_t> waveform;      // 1 (luminance) or 3 (the parade) x kCols x kLevels (the clip's level last)
    std::vector<uint16_t> vector;        // kVec x kVec (Cr's top row first)
    // (Sample's own: its tables by a raw value, for the range they were made for)
    int cacheRange = -1;
    std::vector<uint8_t> linearCache;
    std::vector<uint32_t> rawCounts;     // (the histogram's: 3 x the range + 1)
    std::vector<float> spanLo, spanHi;   // (a raw value's stops, as bins: from, to)
};

// One frame's: `out` as `s.what` asks (the rest left empty)
void Sample(const Frame& f, const Settings& s, Result& out);

// Stops below the clip as the overlay's R says them (0..255), and back
inline float StopsOf(int code) { return float(code) / 255.0f * kStops - kStops; }

}  // namespace mlvcam::scope
