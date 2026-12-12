// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The exposure aids and scopes from the raw frame: a grey's stops below the clip in the overlay,
// the histogram and the waveform; the clipped counted apart and marked; the waveform's columns along
// the axis asked, either way; the white balance and the black taken off; a grey at the
// vectorscope's centre, a red toward its red.
#include "scope/scopes.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace mlvcam;

static int failures = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

namespace {

constexpr int W = 64, H = 32;
constexpr float kBlack = 64, kWhite = 1023;

// A frame of RGGB cells, each cell's camera RGB (of the range, black off) by its place
template <typename F>
std::vector<uint16_t> Frame(F rgbAt) {
    std::vector<uint16_t> px(size_t(W) * H);
    for (int y = 0; y < H; y += 2)
        for (int x = 0; x < W; x += 2) {
            float r, g, b;
            rgbAt(x, y, r, g, b);
            auto v = [](float f) { return uint16_t(std::lround(kBlack + std::min(f, 1.0f) * (kWhite - kBlack))); };
            px[size_t(y) * W + x] = v(r);
            px[size_t(y) * W + x + 1] = v(g);
            px[size_t(y + 1) * W + x] = v(g);
            px[size_t(y + 1) * W + x + 1] = v(b);
        }
    return px;
}

scope::Frame Of(const std::vector<uint16_t>& px) {
    scope::Frame f;
    f.pixels = px.data();
    f.stride = W;
    f.width = W, f.height = H;
    for (float& b : f.black) b = kBlack;
    f.white = kWhite;
    const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::copy(id, id + 9, f.toSrgb);
    return f;
}

float Peak(const std::vector<uint32_t>& h, int c) {
    int best = 0;
    for (int i = 0; i < scope::kBins; ++i)
        if (h[size_t(c) * scope::kBins + i] > h[size_t(c) * scope::kBins + best]) best = i;
    return (best + 0.5f) / 10.0f - scope::kStops;   // (the bin's middle, in stops)
}

}  // namespace

int main() {
    // a grey three stops under the clip, the left half; the right half clipped
    {
        const float g = 1.0f / 8;
        auto px = Frame([&](int x, int, float& r, float& gg, float& b) {
            const float v = x < W / 2 ? g : 1.0f;
            r = gg = b = v;
        });
        scope::Settings s;
        s.what = scope::kOverlay | scope::kHistogram | scope::kWaveform;
        s.step = 4;
        scope::Result out;
        scope::Sample(Of(px), s, out);
        CHECK(out.width == W / 4 && out.height == H / 4);
        CHECK(out.cells == uint32_t(out.width * out.height));
        const uint8_t* left = &out.overlay[0];
        const uint8_t* right = &out.overlay[size_t(out.width - 1) * 4];
        CHECK(std::fabs(scope::StopsOf(left[0]) + 3) < 0.1f);
        CHECK(std::fabs(left[1] - 255.0f / 8) < 2);
        CHECK(right[0] == 255 && right[1] == 255);
        // the histogram: the grey at -3 in each channel, the rest clipped
        for (int c = 0; c < 3; ++c) {
            CHECK(std::fabs(Peak(out.histogram, c) + 3) < 0.15f);
            CHECK(out.clipped[c] == out.cells / 2);
        }
        // the waveform along x: the left columns at -3 stops, the right ones at the top
        const int lv = int((-3.0f + scope::kStops) * 10);
        CHECK(out.waveform.size() == size_t(scope::kCols) * scope::kLevels);
        CHECK(out.waveform[size_t(0) * scope::kLevels + lv] + out.waveform[size_t(0) * scope::kLevels + lv - 1] > 0);
        // (a cell's column: its place across of kCols; this frame's few cells leave columns between)
        const int last = (out.width - 1) * scope::kCols / out.width;
        CHECK(out.waveform[size_t(last) * scope::kLevels + scope::kLevels - 1] > 0);
        // reversed: the other way round
        s.reversed = true;
        scope::Sample(Of(px), s, out);
        CHECK(out.waveform[size_t(scope::kCols - 1) * scope::kLevels + lv] + out.waveform[size_t(scope::kCols - 1) * scope::kLevels + lv - 1] > 0);
        CHECK(out.waveform[size_t(scope::kCols - 1 - last) * scope::kLevels + scope::kLevels - 1] > 0);
        // along y: every column has both (the halves are left and right)
        s.reversed = false;
        s.axis = 1;
        scope::Sample(Of(px), s, out);
        const int lastRow = (H / 4 - 1) * scope::kCols / (H / 4);
        CHECK(out.waveform[size_t(0) * scope::kLevels + scope::kLevels - 1] > 0);
        CHECK(out.waveform[size_t(lastRow) * scope::kLevels + scope::kLevels - 1] > 0);
        CHECK(out.waveform[size_t(lastRow) * scope::kLevels + lv] + out.waveform[size_t(lastRow) * scope::kLevels + lv - 1] > 0);
    }
    // the white balance: a grey under a light twice as red, balanced, is a grey (one luminance;
    // the vectorscope's centre); unbalanced, the parade shows red a stop over green
    {
        auto px = Frame([](int, int, float& r, float& g, float& b) { r = 0.1f, g = 0.2f, b = 0.2f; });
        scope::Frame f = Of(px);
        f.gain[0] = 2;
        scope::Settings s;
        s.what = scope::kOverlay | scope::kParade | scope::kVector | scope::kHistogram;
        scope::Result out;
        scope::Sample(f, s, out);
        CHECK(std::fabs(scope::StopsOf(out.overlay[0]) - std::log2(0.2f)) < 0.1f);
        CHECK(std::fabs(Peak(out.histogram, 0) - std::log2(0.1f)) < 0.15f);
        CHECK(std::fabs(Peak(out.histogram, 1) - std::log2(0.2f)) < 0.15f);
        CHECK(out.waveform.size() == size_t(3) * scope::kCols * scope::kLevels);
        uint32_t centre = 0, all = 0;
        for (int y = 0; y < scope::kVec; ++y)
            for (int x = 0; x < scope::kVec; ++x) {
                const uint32_t n = out.vector[size_t(y) * scope::kVec + x];
                all += n;
                if (std::abs(x - scope::kVec / 2) <= 1 && std::abs(y - scope::kVec / 2) <= 1) centre += n;
            }
        CHECK(all > 0 && centre == all);
    }
    // a red: left of the centre (Cb under 0) and up (Cr over 0), as the scope's red target
    {
        auto px = Frame([](int, int, float& r, float& g, float& b) { r = 0.5f, g = 0.05f, b = 0.05f; });
        scope::Settings s;
        s.what = scope::kVector;
        scope::Result out;
        scope::Sample(Of(px), s, out);
        long sx = 0, sy = 0, n = 0;
        for (int y = 0; y < scope::kVec; ++y)
            for (int x = 0; x < scope::kVec; ++x) {
                const uint32_t c = out.vector[size_t(y) * scope::kVec + x];
                sx += long(x) * c, sy += long(y) * c, n += c;
            }
        CHECK(n > 0);
        if (n) {
            CHECK(sx / n < scope::kVec / 2 - 4);
            CHECK(sy / n < scope::kVec / 2 - 20);
        }
    }
    // the histogram smooth in the shadows: a ramp over the darkest raw values (each a few tenths of
    // a stop wide down there) leaves no empty bin between its ends
    {
        auto px = Frame([](int x, int y, float& r, float& g, float& b) {
            const float v = float((y / 2 * (W / 2) + x / 2) % 24 + 1) / (kWhite - kBlack);
            r = g = b = v;
        });
        scope::Settings s;
        s.what = scope::kHistogram;
        s.step = 2;
        scope::Result out;
        scope::Sample(Of(px), s, out);
        int first = -1, last = -1, empty = 0;
        for (int b = 0; b < scope::kBins; ++b)
            if (out.histogram[b]) { if (first < 0) first = b; last = b; }
        for (int b = first; b <= last; ++b) empty += out.histogram[b] == 0;
        CHECK(first >= 0 && last - first > 30);
        CHECK(empty == 0);
    }
    // the vectorscope at a picture's exposure: a saturated red by middle grey 3.5 stops under the
    // clip is brought up (grey to 18%) and reaches further out than as the raw has it (grey where
    // it is: 18% already, -2.47 stops)
    {
        auto px = Frame([](int, int, float& r, float& g, float& b) { r = 0.06f, g = 0.004f, b = 0.004f; });
        auto reach = [&](float grey) {
            scope::Settings s;
            s.what = scope::kVector;
            s.grey = grey;
            scope::Result out;
            scope::Sample(Of(px), s, out);
            double far = 0;
            for (int y = 0; y < scope::kVec; ++y)
                for (int x = 0; x < scope::kVec; ++x)
                    if (out.vector[size_t(y) * scope::kVec + x])
                        far = std::max(far, std::hypot(x - scope::kVec / 2.0, y - scope::kVec / 2.0));
            return far;
        };
        const double lifted = reach(-3.5f), raw = reach(std::log2(0.18f));
        CHECK(lifted > raw * 1.3);
        CHECK(lifted > scope::kVec * 0.12);
    }
    // the waveform smooth in the shadows: a ramp over the darkest raw values leaves no empty row
    // between its ends (a table by the range's steps had rows a stop apart down there)
    {
        constexpr int WW = 1000, HH = 64;   // (16000 cells: the darkest values' many rows filled)
        std::vector<uint16_t> px(size_t(WW) * HH);
        for (int y = 0; y < HH; ++y)
            for (int x = 0; x < WW; ++x) px[size_t(y) * WW + x] = uint16_t(kBlack + 1 + (y / 2 * (WW / 2) + x / 2) % 24);
        scope::Frame f;
        f.pixels = px.data();
        f.stride = WW;
        f.width = WW, f.height = HH;
        for (float& b : f.black) b = kBlack;
        f.white = kWhite;
        const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        std::copy(id, id + 9, f.toSrgb);
        scope::Settings s;
        s.what = scope::kWaveform;
        s.step = 2;
        scope::Result out;
        scope::Sample(f, s, out);
        std::vector<uint32_t> rows(scope::kLevels);
        for (int c = 0; c < scope::kCols; ++c)
            for (int l = 0; l < scope::kLevels; ++l) rows[size_t(l)] += out.waveform[size_t(c) * scope::kLevels + l];
        int first = -1, last = -1, empty = 0;
        for (int l = 0; l < scope::kLevels; ++l)
            if (rows[size_t(l)]) { if (first < 0) first = l; last = l; }
        for (int l = first; l <= last; ++l) empty += rows[size_t(l)] == 0;
        CHECK(first >= 0 && last - first > 30);
        CHECK(empty == 0);
    }
    // the waveform's columns even: 500 cells across 256 columns (1 or 2 each) read alike
    {
        constexpr int WW = 1000, HH = 8;
        std::vector<uint16_t> px(size_t(WW) * HH, uint16_t(kBlack + 0.1f * (kWhite - kBlack)));
        scope::Frame f;
        f.pixels = px.data();
        f.stride = WW;
        f.width = WW, f.height = HH;
        for (float& b : f.black) b = kBlack;
        f.white = kWhite;
        const float id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        std::copy(id, id + 9, f.toSrgb);
        scope::Settings s;
        s.what = scope::kWaveform;
        s.step = 2;
        scope::Result out;
        scope::Sample(f, s, out);
        uint32_t lo = ~0u, hi = 0;
        for (int c = 0; c < scope::kCols; ++c) {
            uint32_t n = 0;
            for (int l = 0; l < scope::kLevels; ++l) n += out.waveform[size_t(c) * scope::kLevels + l];
            lo = std::min(lo, n), hi = std::max(hi, n);
        }
        CHECK(lo > 0 && hi == lo);
    }
    // a face on the skin line: a skin tone (sRGB 0.8, 0.6, 0.5) with each pixel's noise of ±40%
    // lands by 123° (the cells averaged, not each its own noise), dim as a raw has it or past
    // white once brought up (its hue kept, not each channel clipped toward yellow)
    for (float exposure : {0.49f, 1.4f}) {
        uint32_t seed = 12345;
        auto noise = [&seed]() { seed = seed * 1664525u + 1013904223u; return 1.0f + 0.8f * (float(seed >> 8) / 16777216.0f - 0.5f); };
        std::vector<uint16_t> px(size_t(W) * H);
        auto v = [](float f) { return uint16_t(std::lround(kBlack + std::clamp(f, 0.0f, 0.97f) * (kWhite - kBlack))); };
        const float lin[3] = {0.604f, 0.319f, 0.214f};
        for (int y = 0; y < H; y += 2)
            for (int x = 0; x < W; x += 2) {
                px[size_t(y) * W + x] = v(lin[0] * exposure * noise());
                px[size_t(y) * W + x + 1] = v(lin[1] * exposure * noise());
                px[size_t(y + 1) * W + x] = v(lin[1] * exposure * noise());
                px[size_t(y + 1) * W + x + 1] = v(lin[2] * exposure * noise());
            }
        scope::Settings s;
        s.what = scope::kVector;
        s.step = 2;
        s.grey = -3.5f;
        scope::Result out;
        scope::Sample(Of(px), s, out);
        double sx = 0, sy = 0, n = 0;
        for (int y = 0; y < scope::kVec; ++y)
            for (int x = 0; x < scope::kVec; ++x) {
                const double c = out.vector[size_t(y) * scope::kVec + x];
                sx += c * (x + 0.5 - scope::kVec / 2.0), sy += c * (scope::kVec / 2.0 - y - 0.5), n += c;
            }
        const double angle = std::atan2(sy, sx) * 180 / M_PI;
        std::printf("skin at exposure %.2f: %.1f deg, radius %.1f of %d\n", exposure, angle, std::hypot(sx, sy) / std::max(1.0, n), scope::kVec / 2);
        CHECK(n > 0);
        CHECK(std::fabs(angle - 123) < 8);
    }
    // the noise floor: log2 of the read noise (of the range), stops under the clip; unknown: 0
    {
        auto px = Frame([](int, int, float& r, float& g, float& b) { r = g = b = 0.1f; });
        scope::Frame f = Of(px);
        scope::Settings s;
        s.what = scope::kHistogram;
        scope::Result out;
        scope::Sample(f, s, out);
        CHECK(out.floor == 0);
        f.noise = 1.0f / 256;
        scope::Sample(f, s, out);
        CHECK(std::fabs(out.floor + 8) < 1e-4f);
    }
    // the lens's shading undone: a grey fallen off to the corners as the map's gains say reads as
    // one grey (a stop under, everywhere); without the map, the corners darker
    {
        constexpr int MW = 17, MH = 13;   // (as fine as a phone's: the bilinear between its points near the curve)
        auto gainAt = [](float u, float v) { return 1.0f + 3.0f * ((u - 0.5f) * (u - 0.5f) + (v - 0.5f) * (v - 0.5f)) / 0.5f; };
        std::vector<float> map(size_t(MW) * MH * 4);
        for (int p = 0; p < 4; ++p)
            for (int y = 0; y < MH; ++y)
                for (int x = 0; x < MW; ++x) map[size_t(p) * MW * MH + size_t(y) * MW + x] = gainAt(float(x) / (MW - 1), float(y) / (MH - 1));
        auto px = Frame([&](int x, int y, float& r, float& g, float& b) {
            r = g = b = 0.5f / gainAt((x + 1.0f) / W, (y + 1.0f) / H);
        });
        scope::Frame f = Of(px);
        scope::Settings s;
        s.what = scope::kOverlay;
        scope::Result flat, fallen;
        scope::Sample(f, s, fallen);
        f.shading = map.data();
        f.mapW = MW, f.mapH = MH;
        scope::Sample(f, s, flat);
        float lo = 99, hi = -99;
        for (size_t i = 0; i < flat.overlay.size(); i += 4) {
            lo = std::min(lo, scope::StopsOf(flat.overlay[i]));
            hi = std::max(hi, scope::StopsOf(flat.overlay[i]));
        }
        CHECK(hi - lo < 0.35f);
        CHECK(std::fabs((hi + lo) / 2 + 1) < 0.3f);
        CHECK(scope::StopsOf(fallen.overlay[0]) < scope::StopsOf(fallen.overlay[size_t(fallen.width / 2 + fallen.height / 2 * fallen.width) * 4]) - 0.8f);
    }
    // the black taken off each position's own: a frame at its blacks is all under the stops shown
    {
        std::vector<uint16_t> px(size_t(W) * H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) px[size_t(y) * W + x] = uint16_t(60 + (y & 1) * 2 + (x & 1));
        scope::Frame f = Of(px);
        f.black[0] = 60, f.black[1] = 61, f.black[2] = 62, f.black[3] = 63;
        scope::Settings s;
        s.what = scope::kOverlay;
        scope::Result out;
        scope::Sample(f, s, out);
        CHECK(out.overlay[0] == 0 && out.overlay[1] == 0);
    }
    // the overlay alone (its own loop, each frame's) as the overlay with the scopes: the clipped's
    // and the brightest channel's exactly, the stops within a code (the shading's sums in another
    // order); with a lens shading map and without, every value from black to past the white
    {
        std::vector<uint16_t> px(size_t(W) * H);
        uint32_t r = 12345;
        for (auto& v : px) {
            r = r * 1664525u + 1013904223u;
            v = uint16_t(40 + (r >> 16) % 1000);
        }
        std::vector<float> shading(size_t(5) * 4 * 4);
        for (size_t i = 0; i < shading.size(); ++i) shading[i] = 1.0f + 0.07f * float(i % 13);
        for (bool shaded : {false, true}) {
            scope::Frame f = Of(px);
            f.gain[0] = 1.9f, f.gain[2] = 1.4f;
            if (shaded) f.shading = shading.data(), f.mapW = 5, f.mapH = 4;
            scope::Settings alone, with;
            alone.what = scope::kOverlay;
            with.what = scope::kOverlay | scope::kHistogram;
            alone.step = with.step = 2;
            scope::Result a, b;
            scope::Sample(f, alone, a);
            scope::Sample(f, with, b);
            CHECK(a.width == b.width && a.height == b.height && a.overlay.size() == b.overlay.size());
            CHECK(a.histogram.empty() && a.cells == b.cells);
            int worst = 0;
            bool same = a.overlay.size() == b.overlay.size();
            for (size_t i = 0; same && i < a.overlay.size(); i += 4) {
                worst = std::max(worst, std::abs(int(a.overlay[i]) - int(b.overlay[i])));
                same = (a.overlay[i] == 255) == (b.overlay[i] == 255) && a.overlay[i + 1] == b.overlay[i + 1] &&
                       a.overlay[i + 2] == 0 && a.overlay[i + 3] == 255;
            }
            CHECK(same);
            CHECK(worst <= 1);
        }
    }
    // the picture's values (Look): a developer that squares (any curve); the grey's values binned
    // evenly over 0 .. 1, the clipped counted apart, the waveform's level the picture's luma; grey's
    // level said
    {
        struct Square : scope::Develop {
            void operator()(float rgb[3]) const override { for (int c = 0; c < 3; ++c) rgb[c] *= rgb[c]; }
        } square;
        const float g = 0.5f;
        auto px = Frame([&](int x, int, float& r, float& gg, float& b) {
            const float v = x < W / 2 ? g : 1.0f;
            r = gg = b = v;
        });
        scope::Settings s;
        s.what = scope::kHistogram | scope::kWaveform;
        s.step = 4;
        s.grey = -1;   // (a half: 0.25 developed)
        s.develop = &square;
        scope::Result out;
        scope::Sample(Of(px), s, out);
        CHECK(out.developed);
        CHECK(std::fabs(out.greyLevel - 0.25f) < 0.01f);
        const int bin = int(0.25f * scope::kBins);
        for (int c = 0; c < 3; ++c) {
            const uint32_t n = out.histogram[size_t(c) * scope::kBins + bin] + out.histogram[size_t(c) * scope::kBins + bin - 1];
            CHECK(n == out.cells / 2);
            CHECK(out.clipped[c] == out.cells / 2);
        }
        const int lv = int(0.25f * scope::kLevels);
        CHECK(out.waveform[size_t(0) * scope::kLevels + lv] + out.waveform[size_t(0) * scope::kLevels + lv - 1] > 0);
        const int last = (out.width ? out.width : W / 4) - 1;
        CHECK(out.waveform[size_t(last * scope::kCols / (W / 4)) * scope::kLevels + scope::kLevels - 1] > 0);
        std::printf("look: grey level %.3f\n", out.greyLevel);
    }

    // in bands on threads: the same scopes as on one (the waveform's dither apart: its total the
    // same); a camera's frame (4080 x 2294, a shading map, every scope) timed both ways
    {
        constexpr int BW = 4080, BH = 2294;
        std::vector<uint16_t> px(size_t(BW) * BH);
        uint32_t r = 12345;
        for (int y = 0; y < BH; ++y)
            for (int x = 0; x < BW; ++x) {
                r = r * 1664525u + 1013904223u;
                const float v = float(x) / BW * float(y + 200) / BH;   // (a ramp, the clip in its corner)
                px[size_t(y) * BW + x] = uint16_t(std::min(1023.0f, kBlack + v * 1100.0f + float(r >> 29)));
            }
        std::vector<float> shading(size_t(4) * 17 * 13);
        for (size_t i = 0; i < shading.size(); ++i) shading[i] = 1.0f + float(i % 17) * 0.05f;
        scope::Frame f;
        f.pixels = px.data();
        f.stride = BW;
        f.width = BW, f.height = BH;
        for (float& b : f.black) b = kBlack;
        f.white = kWhite;
        f.gain[0] = 2.0f, f.gain[2] = 1.6f;
        const float m[9] = {1.6f, -0.5f, -0.1f, -0.2f, 1.4f, -0.2f, 0.0f, -0.5f, 1.5f};
        std::copy(m, m + 9, f.toSrgb);
        f.shading = shading.data();
        f.mapW = 17, f.mapH = 13;
        auto timed = [&](const scope::Settings& s, scope::Result& out) {
            scope::Sample(f, s, out);   // (its tables made)
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < 5; ++i) scope::Sample(f, s, out);
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 5;
        };
        for (int what : {int(scope::kOverlay), scope::kHistogram | scope::kOverlay, scope::kParade | scope::kVector,
                         scope::kWaveform | scope::kHistogram}) {
            scope::Settings s;
            s.what = what;
            s.step = 4;
            scope::Result one, four;
            const double ms1 = timed(s, one);
            s.threads = 4;
            const double ms4 = timed(s, four);
            CHECK(one.histogram == four.histogram);
            CHECK(one.overlay == four.overlay);
            CHECK(one.vector == four.vector);
            CHECK(std::equal(one.clipped, one.clipped + 3, four.clipped));
            CHECK(one.cells == four.cells);
            CHECK(one.waveform.size() == four.waveform.size());
            uint64_t a = 0, b = 0;
            for (uint16_t v : one.waveform) a += v;
            for (uint16_t v : four.waveform) b += v;
            CHECK(a == 0 ? b == 0 : std::fabs(double(a) - double(b)) / double(a) < 0.001);
            std::printf("bands (what %d): one thread %.1f ms, four %.1f ms\n", what, ms1, ms4);
        }
    }

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("scopes: all checks passed\n");
    return 0;
}
