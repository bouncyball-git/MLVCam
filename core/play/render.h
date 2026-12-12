// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A recorded frame as a picture to look at, quickly: each 2x2 RGGB cell one pixel (half size, no
// demosaicing), black and white levels, the lens shading map, the white balance as shot, the
// camera's forward matrix to sRGB, turned upright; then for the screen it's shown on (Display):
// as it is (sRGB's curve, the clip white: thumbnails), or all the frame holds as well as that
// screen can show it (setDisplay). The player's (and its tests').
#pragma once

#include "color/grade.h"
#include "mlv/mlv_phone.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace mlvcam::play {

// The screen a picture is made for: its colours and their encoding (the pixels as Android takes
// them: RGBA8888 or RGBA1010102, R lowest)
//   Srgb   the frame as it is: linear sRGB to its clip, sRGB's curve, 8 bits (thumbnails)
//   Sdr    an sRGB screen: middle grey placed at 18%, the highlights above rolled into its white
//          (a shoulder on the brightest channel, the hue kept), sRGB's curve, 8 bits
//   P3     a wide-colour screen: as Sdr in Display P3's colours, 10 bits
//   Hlg    an HDR screen: BT.2020's colours, HLG (grey at BT.2408's 18% of reference white: the
//          clip some 2.6 stops over that white, no shoulder: the screen's own tone mapping to its
//          headroom), 10 bits
enum class Display { Srgb, Sdr, P3, Hlg };

// A look over the data (the player's): exposure, contrast (the brightest channel's power round middle
// grey: 1 none, over 1 more), saturation (about the luminance: 1 none), vibrance (more saturation
// the less a colour has: 0 none; the strong ones kept from the gamut's edge); the wheels' grade
// (lift, gamma, gain, offset: on the encoded values, last)
struct Adjust {
    float exposure = 0;   // stops: the whole picture brighter (over 0) or darker, before the rest
    float contrast = 1, saturation = 1, vibrance = 0;
    color::Grade grade;
    // (the sliders' part: the grade apart)
    bool neutral() const { return exposure == 0 && contrast == 1 && saturation == 1 && vibrance == 0; }
    bool operator==(const Adjust& o) const {
        return exposure == o.exposure && contrast == o.contrast && saturation == o.saturation && vibrance == o.vibrance &&
               grade == o.grade;
    }
};
inline bool tenBits(Display d) { return d == Display::P3 || d == Display::Hlg; }

// How a frame is turned into a picture: from the recording's camera and the frame's metadata
struct Look {
    float black[4] = {};               // per stored CFA position (RGGB: R, G, G, B)
    float scale[4] = {1, 1, 1, 1};     // (value - black) * scale: 1 at white, white balanced (G 1)
    float matrix[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};   // white-balanced camera RGB -> linear sRGB
    // the lens shading map (gains, four planes) and where the frame's cells fall on it
    int mapWidth = 0, mapHeight = 0;
    std::vector<float> shading;
    double mapX0 = 0, mapDx = 0, mapY0 = 0, mapDy = 0;   // map coordinate of cell (x, y): x0 + (x + 0.5) dx
    int rotation = 0;                  // degrees clockwise to be upright
    // the screen's (setDisplay): the matrix then to its colours and brightness; Sdr's and P3's
    // shoulder: from `knee` to `top` (the clip) into white, its gains (f(v) / v) in steps between
    Display display = Display::Srgb;
    float knee = 1, top = 1;
    std::vector<float> shoulder;
    // an Adjust (setDisplay's): saturation and vibrance about the luminance (in the screen's
    // colours, its weights here); the contrast folded into the gains, from 0 (knee 0)
    float saturation = 1, vibrance = 0;
    float luma[3] = {0, 0, 0};
    // the wheels' grade (setDisplay's): the encoding's table for each channel, R's, G's and B's
    // back to back, graded (none: the screen's own, alike)
    std::shared_ptr<const std::vector<uint16_t>> graded;
};

// A pixel as the picture has it, in floats (the scopes' Look): white-balanced camera RGB of the
// range (1: the clip; each channel at most 1) through the look's matrix and encoding to the
// screen's encoded values, 0 .. 1, in place
class Developer {
public:
    explicit Developer(const Look& look);
    void operator()(float rgb[3]) const;

private:
    struct Made;   // (the look and its encoder, made once: a cell at a time after)
    std::shared_ptr<const Made> made_;
};

// The look for a screen: `greyStops` middle grey under the clip (the camera's exposure: Assist's
// setting, -3.5 its default); `adjust`: a look over the data (neutral: the data's own)
void setDisplay(Look& look, Display display, float greyStops, const Adjust& adjust = {});

// `width`, `height`: the frame's (stored); `bits`: its white when the metadata has none
Look makeLook(const PhoneCamera& camera, const PhoneFrame* frame, int width, int height, int bits);

// The picture's size: (width / 2) x (height / 2), turned
void pictureSize(const Look& look, int width, int height, int* outWidth, int* outHeight);

// `raw`: width x height values (RGGB); `out`: RGBA8888 (R in the lowest byte), `outStride` pixels a row
void renderHalf(const uint16_t* raw, int width, int height, const Look& look, uint32_t* out, int outStride);

// The picture at full size (a paused frame's): each pixel's other two colours from its
// neighbours (bilinear), then as renderHalf. Its size: width x height, turned. Stored rows
// rowBegin .. rowEnd (-1: the last) only: several threads, a range each.
void fullPictureSize(const Look& look, int width, int height, int* outWidth, int* outHeight);
void renderFull(const uint16_t* raw, int width, int height, const Look& look, uint32_t* out, int outStride, int rowBegin = 0,
                int rowEnd = -1);

}  // namespace mlvcam::play
