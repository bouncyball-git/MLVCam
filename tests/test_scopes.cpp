// The exposure aids and scopes from the raw frame: a grey's stops below the clip in the overlay,
// the histogram and the waveform; the clipped counted apart and marked; the waveform's columns along
// the axis asked, either way; the white balance and the black taken off; a grey at the
// vectorscope's centre, a red toward its red.
//
// SPDX-License-Identifier: GPL-2.0-or-later
#include "scope/scopes.h"

#include <algorithm>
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
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("scopes: all checks passed\n");
    return 0;
}
