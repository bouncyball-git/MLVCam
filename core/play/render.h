// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A recorded frame as a picture to look at, quickly: each 2x2 RGGB cell one pixel (half size, no
// demosaicing), black and white levels, the lens shading map, the white balance as shot, the
// camera's forward matrix to sRGB, turned upright; then for the screen it's shown on (Display):
// as it is (sRGB's curve, the clip white: thumbnails), or all the frame holds as well as that
// screen can show it (setDisplay). The player's (and its tests').
#pragma once

#include "mlv/mlv_phone.h"

#include <cstdint>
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

// The finished look's: contrast (the brightest channel's power round grey), saturation
constexpr float kLookContrast = 1.25f, kLookSaturation = 1.2f;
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
    // a finished look (setDisplay's `finished`): the colours more saturated (about their luminance
    // in the screen's colours, its weights here), and the brightest channel's contrast (round
    // grey: a power of its ratio to grey) folded into the gains, from 0 (knee 0)
    float saturation = 1;
    float luma[3] = {0, 0, 0};
};

// The look for a screen: `greyStops` middle grey under the clip (the camera's exposure: Assist's
// setting, -3.5 its default); `finished`: contrast and saturation added (a look: the data's own
// without)
void setDisplay(Look& look, Display display, float greyStops, bool finished = false);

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
