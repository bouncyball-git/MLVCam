// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A recorded frame as a picture to look at, quickly: each 2x2 RGGB cell one pixel (half size, no
// demosaicing), black and white levels, the lens shading map, the white balance as shot, the
// camera's forward matrix to sRGB, sRGB's curve, turned upright. The player's (and its tests').
#pragma once

#include "mlv/mlv_phone.h"

#include <cstdint>
#include <vector>

namespace mlvcam::play {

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
};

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
