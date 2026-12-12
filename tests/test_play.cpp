// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The player's rendering: a grey card comes out grey at its brightness through the white balance
// and the forward matrix, the shading map's gains are applied where the frame falls on it,
// clipped highlights are white, and the picture is turned upright.
#include "play/render.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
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

constexpr int W = 64, H = 48;   // (a stored frame: 32 x 24 cells)

PhoneCamera Camera() {
    PhoneCamera c;
    c.flags = PhoneCamera::kForward;
    // white balanced camera RGB straight to XYZ D50 (a neutral to D50's white)
    const double fm[9] = {0.9642, 0, 0, 0, 1, 0, 0, 0, 0.8249};
    for (int i = 0; i < 9; ++i) c.forward1[i] = {int32_t(std::lround(fm[i] * 10000)), 10000};
    c.whiteLevel = 1023;
    c.activeArray[2] = W, c.activeArray[3] = H;
    c.recordedArea[2] = W, c.recordedArea[3] = H;
    c.sensorOrientation = 0;
    return c;
}

PhoneFrame Frame() {
    PhoneFrame f;
    f.asShotNeutral[0] = {5, 10};
    f.asShotNeutral[1] = {1, 1};
    f.asShotNeutral[2] = {6, 10};
    for (float& b : f.black) b = 64;
    f.white = 1023;
    return f;
}

// a frame of grey `k` (linear, 1 at white) as the camera would see it under the frame's light
std::vector<uint16_t> Grey(double k) {
    std::vector<uint16_t> raw(size_t(W) * H);
    const double n[3] = {0.5, 1, 0.6};
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const int c = (y & 1) == 0 ? ((x & 1) == 0 ? 0 : 1) : ((x & 1) == 0 ? 1 : 2);
            raw[size_t(y) * W + x] = uint16_t(std::lround(64 + k * n[c] * (1023 - 64)));
        }
    return raw;
}

uint8_t C(uint32_t px, int c) { return uint8_t(px >> (8 * c)); }

int Srgb(double v) { return int(std::lround((v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055) * 255)); }

// The renderer as it was first written (a cell at a time, each written where it goes turned): the
// reference for the fast one
void ReferenceRender(const uint16_t* raw, int width, int height, const play::Look& l, uint32_t* out, int outStride) {
    const int cw = width / 2, ch = height / 2;
    static const std::vector<uint8_t> table = [] {
        std::vector<uint8_t> c(4097);
        for (int i = 0; i <= 4096; ++i) {
            const double v = i / 4096.0;
            const double s = v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
            c[size_t(i)] = uint8_t(std::lround(std::clamp(s, 0.0, 1.0) * 255));
        }
        return c;
    }();
    const uint8_t* curve = table.data();
    const float* m = l.matrix;
    const bool shading = !l.shading.empty();
    const size_t plane = size_t(l.mapWidth) * l.mapHeight;
    // the map's columns for each cell (index, weight)
    std::vector<int> mx;
    std::vector<float> fx;
    if (shading) {
        mx.resize(size_t(cw));
        fx.resize(size_t(cw));
        for (int x = 0; x < cw; ++x) {
            const double u = std::clamp(l.mapX0 + (x + 0.5) * l.mapDx, 0.0, double(l.mapWidth - 1));
            mx[size_t(x)] = std::min(int(u), l.mapWidth - 2);
            fx[size_t(x)] = float(u - mx[size_t(x)]);
        }
    }
    for (int y = 0; y < ch; ++y) {
        const uint16_t* r0 = raw + size_t(2 * y) * width;
        const uint16_t* r1 = r0 + width;
        int my = 0;
        float fy = 0;
        if (shading) {
            const double v = std::clamp(l.mapY0 + (y + 0.5) * l.mapDy, 0.0, double(l.mapHeight - 1));
            my = std::min(int(v), l.mapHeight - 2);
            fy = float(v - my);
        }
        for (int x = 0; x < cw; ++x) {
            float g[4] = {1, 1, 1, 1};
            if (shading) {
                const size_t i = size_t(my) * l.mapWidth + size_t(mx[size_t(x)]);
                const float a = fx[size_t(x)];
                for (int p = 0; p < 4; ++p) {
                    const float* s = l.shading.data() + p * plane + i;
                    const float top = s[0] + (s[1] - s[0]) * a;
                    const float bottom = s[l.mapWidth] + (s[l.mapWidth + 1] - s[l.mapWidth]) * a;
                    g[p] = top + (bottom - top) * fy;
                }
            }
            // white balanced, 1 at white; clipped there (a clipped highlight white, not magenta)
            const float R = std::min(1.0f, (r0[2 * x] - l.black[0]) * l.scale[0] * g[0]);
            const float G = std::min(1.0f, 0.5f * ((r0[2 * x + 1] - l.black[1]) * l.scale[1] * g[1] +
                                                   (r1[2 * x] - l.black[2]) * l.scale[2] * g[2]));
            const float B = std::min(1.0f, (r1[2 * x + 1] - l.black[3]) * l.scale[3] * g[3]);
            const int r = int(std::clamp(m[0] * R + m[1] * G + m[2] * B, 0.0f, 1.0f) * 4096);
            const int gg = int(std::clamp(m[3] * R + m[4] * G + m[5] * B, 0.0f, 1.0f) * 4096);
            const int b = int(std::clamp(m[6] * R + m[7] * G + m[8] * B, 0.0f, 1.0f) * 4096);
            const uint32_t px = uint32_t(curve[r]) | uint32_t(curve[gg]) << 8 | uint32_t(curve[b]) << 16 | 0xFF000000u;
            int ox = x, oy = y;
            switch (l.rotation) {
                case 90: ox = ch - 1 - y, oy = x; break;
                case 180: ox = cw - 1 - x, oy = ch - 1 - y; break;
                case 270: ox = y, oy = cw - 1 - x; break;
                default: break;
            }
            out[size_t(oy) * outStride + size_t(ox)] = px;
        }
    }
}

}  // namespace

int main() {
    const PhoneCamera cam = Camera();
    PhoneFrame f = Frame();
    std::vector<uint32_t> out(size_t(W / 2) * (H / 2));

    // a grey card: grey, at 18 %'s brightness
    play::Look l = play::makeLook(cam, &f, W, H, 10);
    play::renderHalf(Grey(0.18).data(), W, H, l, out.data(), W / 2);
    const int want = Srgb(0.18);
    bool grey = true;
    for (uint32_t px : out)
        for (int c = 0; c < 3; ++c) grey = grey && std::abs(C(px, c) - want) <= 2;
    CHECK(grey);
    std::printf("grey 0.18: %d %d %d (want %d)\n", C(out[0], 0), C(out[0], 1), C(out[0], 2), want);

    // the shading map: gains of 2 (the corners) where the frame is, the light half
    f.flags |= PhoneFrame::kShading;
    f.mapWidth = 3, f.mapHeight = 2;
    f.shading.assign(3 * 2 * 4, 2.0f);
    l = play::makeLook(cam, &f, W, H, 10);
    play::renderHalf(Grey(0.09).data(), W, H, l, out.data(), W / 2);
    CHECK(std::abs(C(out[100], 1) - want) <= 2);
    f.flags = 0;
    f.shading.clear();

    // clipped: white, not magenta (R and B past white once balanced)
    std::vector<uint16_t> clipped(size_t(W) * H, 1023);
    l = play::makeLook(cam, &f, W, H, 10);
    play::renderHalf(clipped.data(), W, H, l, out.data(), W / 2);
    CHECK(C(out[0], 0) == 255 && C(out[0], 1) == 255 && C(out[0], 2) == 255);

    // turned: the sensor 90 degrees, the phone upright; cell (0, 0) at the top right
    PhoneCamera turned = cam;
    turned.sensorOrientation = 90;
    l = play::makeLook(turned, &f, W, H, 10);
    int ow = 0, oh = 0;
    play::pictureSize(l, W, H, &ow, &oh);
    CHECK(l.rotation == 90 && ow == H / 2 && oh == W / 2);
    std::vector<uint16_t> marked = Grey(0.0);
    marked[0] = marked[1] = marked[size_t(W)] = marked[size_t(W) + 1] = 1023;
    std::vector<uint32_t> t(size_t(ow) * oh);
    play::renderHalf(marked.data(), W, H, l, t.data(), ow);
    CHECK(C(t[size_t(ow - 1)], 1) == 255 && C(t[0], 1) == 0);
    // held turned (the device at 90): upright again
    f.orientation = 270;
    CHECK(play::makeLook(turned, &f, W, H, 10).rotation == 0);

    // Full size: a grey card grey, clipped white, turned as the half picture; each 2x2 block about
    // the half picture's cell on a smooth frame; rows rendered in pieces (threads) the same
    {
        f = Frame();
        l = play::makeLook(cam, &f, W, H, 10);
        int fw = 0, fh = 0;
        play::fullPictureSize(l, W, H, &fw, &fh);
        CHECK(fw == W && fh == H);
        std::vector<uint32_t> full(size_t(W) * H);
        play::renderFull(Grey(0.18).data(), W, H, l, full.data(), W);
        bool g = true;
        for (uint32_t px : full)
            for (int c = 0; c < 3; ++c) g = g && std::abs(C(px, c) - want) <= 2;
        CHECK(g);
        play::renderFull(clipped.data(), W, H, l, full.data(), W);
        CHECK(C(full[0], 0) == 255 && C(full[0], 1) == 255 && C(full[0], 2) == 255);
        // turned: the marked corner cell at the top right
        play::Look lt = play::makeLook(turned, &f, W, H, 10);
        play::fullPictureSize(lt, W, H, &fw, &fh);
        CHECK(fw == H && fh == W);
        std::vector<uint32_t> ft(size_t(fw) * fh);
        play::renderFull(marked.data(), W, H, lt, ft.data(), fw);
        CHECK(C(ft[size_t(fw - 1)], 1) == 255 && C(ft[0], 1) == 0);
        // smooth: against the half picture
        std::vector<uint16_t> smooth(size_t(W) * H);
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) smooth[size_t(y) * W + x] = uint16_t(64 + (x / 2 * 7 + y / 2 * 5) % 600 / 3 + 200);
        std::vector<uint32_t> half(size_t(W / 2) * (H / 2));
        play::renderHalf(smooth.data(), W, H, l, half.data(), W / 2);
        play::renderFull(smooth.data(), W, H, l, full.data(), W);
        int worst = 0;
        for (int y = 2; y < H / 2 - 2; ++y)   // (inside: the edges mirror)
            for (int x = 2; x < W / 2 - 2; ++x)
                for (int c = 0; c < 3; ++c) {
                    int sum = 0;
                    for (int k = 0; k < 4; ++k) sum += C(full[size_t(2 * y + k / 2) * W + 2 * x + k % 2], c);
                    worst = std::max(worst, std::abs(sum / 4 - C(half[size_t(y) * (W / 2) + x], c)));
                }
        // (a few levels: the half picture's colours come each from one place in its cell, the full
        // one's are interpolated where each pixel is; and means after the curve)
        std::printf("full size against half: at most %d levels off (2x2 means)\n", worst);
        CHECK(worst <= 4);
        // in pieces: the same
        for (int rotation : {0, 90, 180, 270}) {
            play::Look lr = l;
            lr.rotation = rotation;
            play::fullPictureSize(lr, W, H, &fw, &fh);
            std::vector<uint32_t> whole(size_t(fw) * fh), parts(size_t(fw) * fh, 0);
            play::renderFull(smooth.data(), W, H, lr, whole.data(), fw);
            play::renderFull(smooth.data(), W, H, lr, parts.data(), fw, 0, 17);
            play::renderFull(smooth.data(), W, H, lr, parts.data(), fw, 17, 40);
            play::renderFull(smooth.data(), W, H, lr, parts.data(), fw, 40, -1);
            CHECK(whole == parts);
        }
    }

    // The same picture as the reference (within a level: the gains are worked out in another
    // order), every turn, sizes not a multiple of the NEON loop's 8 or the bands' 16, a map not
    // flat, values below black and past white, a wider output row
    {
        std::mt19937 rng(5);
        long values = 0, off = 0;
        int worst = 0;
        for (int rotation : {0, 90, 180, 270})
            for (int size = 0; size < 3; ++size) {
                const int w = size == 0 ? 64 : size == 1 ? 2 * 37 : 2 * 333, h = size == 0 ? 48 : size == 1 ? 2 * 21 : 2 * 61;
                std::vector<uint16_t> raw(size_t(w) * h);
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x)
                        raw[size_t(y) * w + x] = uint16_t(std::min<int>(1100, int(40 + (x * 997 + y * 613) % 900 + rng() % 120)));
                play::Look look;
                for (int p = 0; p < 4; ++p) look.black[p] = 60.0f + p, look.scale[p] = (p == 0 ? 1.9f : p == 3 ? 1.6f : 1.0f) / 960;
                const float mat[9] = {1.7f, -0.5f, -0.2f, -0.25f, 1.45f, -0.2f, 0.05f, -0.55f, 1.5f};
                std::copy_n(mat, 9, look.matrix);
                look.mapWidth = 17, look.mapHeight = 13;
                look.shading.resize(size_t(17) * 13 * 4);
                for (size_t i = 0; i < look.shading.size(); ++i) look.shading[i] = 1.0f + float(i % 29) / 20 + float(i % 7) / 50;
                look.mapX0 = 0.4, look.mapDx = 15.2 / (w / 2), look.mapY0 = 0.3, look.mapDy = 11.5 / (h / 2);
                look.rotation = rotation;
                int pw = 0, ph = 0;
                play::pictureSize(look, w, h, &pw, &ph);
                const int stride = pw + 3;
                std::vector<uint32_t> a(size_t(stride) * ph, 0x12345678), b(size_t(stride) * ph, 0x12345678);
                ReferenceRender(raw.data(), w, h, look, a.data(), stride);
                play::renderHalf(raw.data(), w, h, look, b.data(), stride);
                for (int y = 0; y < ph; ++y)
                    for (int x = 0; x < stride; ++x) {
                        const uint32_t pa = a[size_t(y) * stride + x], pb = b[size_t(y) * stride + x];
                        if (x >= pw) {
                            CHECK(pb == 0x12345678);   // (nothing past the picture's row)
                            continue;
                        }
                        for (int c = 0; c < 4; ++c) {
                            const int d = std::abs(C(pa, c) - C(pb, c));
                            worst = std::max(worst, d);
                            off += d != 0;
                            ++values;
                        }
                    }
            }
        std::printf("against the reference: %ld of %ld values off by at most %d\n", off, values, worst);
        CHECK(worst <= 1 && off * 200 < values);
    }

    // a damaged file's numbers (NaN, infinite): a finite look; and a NaN through the matrix to the
    // curve's index (as int, undefined: on x86 INT_MIN, read far outside the curve; ASan's to see)
    {
        const float nan = std::nanf(""), inf = INFINITY;
        PhoneFrame bad = f;
        bad.black[0] = nan, bad.black[1] = inf, bad.black[2] = -inf;
        bad.white = nan;
        for (size_t i = 0; i < bad.shading.size(); i += 3) bad.shading[i] = i % 2 ? nan : -inf;
        const play::Look lb = play::makeLook(cam, &bad, W, H, 10);
        bool finite = true;
        for (int p = 0; p < 4; ++p) finite = finite && std::isfinite(lb.black[p]) && std::isfinite(lb.scale[p]);
        for (float v : lb.matrix) finite = finite && std::isfinite(v);
        for (float v : lb.shading) finite = finite && std::isfinite(v);
        CHECK(finite);
        play::Look ln = l;
        ln.matrix[0] = ln.matrix[4] = ln.matrix[8] = nan;
        std::vector<uint32_t> full(size_t(W) * H);
        play::renderHalf(Grey(0.18).data(), W, H, ln, out.data(), W / 2);
        play::renderFull(Grey(0.18).data(), W, H, ln, full.data(), W);
        CHECK(std::all_of(out.begin(), out.end(), [](uint32_t v) { return v >> 24 == 0xFF; }));
    }

    // The screens (setDisplay): middle grey 3.5 stops under the clip at each one's grey (sRGB's
    // 18%; HLG's 18% of its reference white, signal 75%); the clip white on an SDR screen (the
    // shoulder's top), on an HDR one over its reference white with room left; 10 bits packed with
    // the alpha's 2; a pure grey stays grey (the shoulder on all three alike); half and full alike
    {
        const double greyAt = std::pow(2.0, -3.5);
        auto hlg = [](double e) { return e <= 1.0 / 12 ? std::sqrt(3 * e) : 0.17883277 * std::log(12 * e - 0.28466892) + 0.55991073; };
        const double refWhite = (std::exp((0.75 - 0.55991073) / 0.17883277) + 0.28466892) / 12;
        auto c10 = [](uint32_t v, int c) { return int(v >> (10 * c) & 1023); };
        auto make = [&](play::Display d) {
            play::Look s = play::makeLook(cam, &f, W, H, 10);
            play::setDisplay(s, d, -3.5f);
            return s;
        };
        auto all = [&](const std::vector<uint32_t>& v, bool ten, int want, int tol) {
            bool ok = true;
            for (uint32_t px : v)
                for (int c = 0; c < 3; ++c) ok = ok && std::abs((ten ? c10(px, c) : C(px, c)) - want) <= tol;
            return ok;
        };
        play::Look s = make(play::Display::Sdr);
        play::renderHalf(Grey(greyAt).data(), W, H, s, out.data(), W / 2);
        CHECK(all(out, false, Srgb(0.18), 2));
        std::printf("sdr grey: %d (want %d)\n", C(out[0], 1), Srgb(0.18));
        play::renderHalf(clipped.data(), W, H, s, out.data(), W / 2);
        CHECK(all(out, false, 255, 0));
        // (a bright grey, in the shoulder: under white, over where it'd be without, still grey)
        play::renderHalf(Grey(greyAt * 6).data(), W, H, s, out.data(), W / 2);
        CHECK(C(out[0], 1) > Srgb(0.6) && C(out[0], 1) < 255 && std::abs(C(out[0], 0) - C(out[0], 1)) <= 2 &&
              std::abs(C(out[0], 2) - C(out[0], 1)) <= 2);

        const int p3Grey = int(std::lround((1.055 * std::pow(0.18, 1 / 2.4) - 0.055) * 1023));
        s = make(play::Display::P3);
        play::renderHalf(Grey(greyAt).data(), W, H, s, out.data(), W / 2);
        // (the card a level off in 8 bits between its channels: 4 in 10)
        CHECK(all(out, true, p3Grey, 8) && (out[0] >> 30) == 3);
        std::printf("p3 grey: %d (want %d)\n", c10(out[0], 1), p3Grey);

        const int hlgGrey = int(std::lround(hlg(0.18 * refWhite) * 1023));
        s = make(play::Display::Hlg);
        play::renderHalf(Grey(greyAt).data(), W, H, s, out.data(), W / 2);
        CHECK(all(out, true, hlgGrey, 8));
        std::printf("hlg grey: %d (want %d)\n", c10(out[0], 1), hlgGrey);
        std::vector<uint32_t> full(size_t(W) * H);
        play::renderFull(Grey(greyAt).data(), W, H, s, full.data(), W);
        CHECK(all(full, true, hlgGrey, 8));
        play::renderHalf(clipped.data(), W, H, s, out.data(), W / 2);
        const int top = c10(out[0], 1);
        CHECK(top > 767 && top < 1023);
        std::printf("hlg clip: %d of 1023\n", top);

        // the finished look: grey where it was, the shadows darker (contrast), the clip at the top
        for (play::Display d : {play::Display::Sdr, play::Display::Hlg}) {
            const bool ten = play::tenBits(d);
            play::Look plain = play::makeLook(cam, &f, W, H, 10), done = plain;
            play::setDisplay(plain, d, -3.5f);
            play::Adjust a;
            a.contrast = 1.25f, a.saturation = 1.2f;
            play::setDisplay(done, d, -3.5f, a);
            std::vector<uint32_t> pa(out.size()), b(out.size());
            auto at = [&](const std::vector<uint32_t>& v) { return ten ? c10(v[0], 1) : C(v[0], 1); };
            play::renderHalf(Grey(greyAt).data(), W, H, plain, pa.data(), W / 2);
            play::renderHalf(Grey(greyAt).data(), W, H, done, b.data(), W / 2);
            CHECK(std::abs(at(pa) - at(b)) <= (ten ? 8 : 2));
            play::renderHalf(Grey(greyAt / 8).data(), W, H, plain, pa.data(), W / 2);
            play::renderHalf(Grey(greyAt / 8).data(), W, H, done, b.data(), W / 2);
            CHECK(at(b) < at(pa));
            const int shadow = at(b), plainShadow = at(pa);
            play::renderHalf(clipped.data(), W, H, done, b.data(), W / 2);
            CHECK(at(b) >= (ten ? 1000 : 254));
            std::printf("finished %s: shadow %d (plain %d), clip %d\n", ten ? "hlg" : "sdr", shadow, plainShadow, at(b));
        }

        // the wheels' grade (on the encoded values, each channel alone): neutral changes nothing;
        // gain on red alone: red brighter, green and blue as they were; lift: black lifted; offset
        // down: darker; gamma's power under 1: the middle brighter
        {
            play::Look plain = play::makeLook(cam, &f, W, H, 10);
            play::setDisplay(plain, play::Display::Sdr, -3.5f);
            std::vector<uint32_t> pa(out.size()), b(out.size());
            play::renderHalf(Grey(greyAt).data(), W, H, plain, pa.data(), W / 2);
            auto graded = [&](const color::Grade& g, const std::vector<uint16_t>& raw) {
                play::Look l = play::makeLook(cam, &f, W, H, 10);
                play::Adjust a;
                a.grade = g;
                play::setDisplay(l, play::Display::Sdr, -3.5f, a);
                play::renderHalf(raw.data(), W, H, l, b.data(), W / 2);
                return b[0];
            };
            color::Grade g;
            CHECK(graded(g, Grey(greyAt)) == pa[0]);
            g.gain[0] = 1.5f;
            uint32_t v = graded(g, Grey(greyAt));
            const int red = C(v, 0);
            CHECK(C(v, 0) > C(pa[0], 0) + 20 && C(v, 1) == C(pa[0], 1) && C(v, 2) == C(pa[0], 2));
            g = {};
            g.lift[0] = g.lift[1] = g.lift[2] = 0.2f;
            v = graded(g, Grey(0));
            CHECK(std::abs(C(v, 1) - 51) <= 2);
            g = {};
            g.offset[0] = g.offset[1] = g.offset[2] = -0.1f;
            CHECK(std::abs(C(graded(g, Grey(greyAt)), 1) - (C(pa[0], 1) - 26)) <= 1);
            g = {};
            g.power[0] = g.power[1] = g.power[2] = 0.5f;
            CHECK(C(graded(g, Grey(greyAt)), 1) > C(pa[0], 1) + 30);
            std::printf("grade: grey %d, red gained %d, lifted black %d\n", C(pa[0], 1), red, C(v, 1));

            // the tones: blacks up lifts the black (0.15 of white), whites down the white (to
            // 0.85); shadows up the grey brighter, highlights down it darker, the clip kept
            g = {};
            g.blacks = 1;
            const int black = C(graded(g, Grey(0)), 1);
            CHECK(std::abs(black - 38) <= 2);
            g = {};
            g.whites = -1;
            const int white = C(graded(g, clipped), 1);
            CHECK(std::abs(white - 217) <= 2);
            g = {};
            g.shadows = 1;
            const int shadows = C(graded(g, Grey(greyAt)), 1);
            CHECK(shadows > C(pa[0], 1) + 15);
            g = {};
            g.highlights = -1;
            CHECK(C(graded(g, Grey(greyAt)), 1) < C(pa[0], 1) - 10);
            CHECK(C(graded(g, clipped), 1) == 255);
            std::printf("tones: black %d, white %d, grey with shadows %d\n", black, white, shadows);
        }
    }

    // the Developer: the picture's values as floats, grey where the screen has it (SDR: 18%,
    // sRGB's 0.461), the clip at the top
    {
        const PhoneCamera cam = Camera();
        play::Look l = play::makeLook(cam, nullptr, W, H, 10);
        play::setDisplay(l, play::Display::Sdr, -3.5f);
        play::Developer d(l);
        const float g = std::exp2(-3.5f);
        float grey[3] = {g, g, g}, clip[3] = {1, 1, 1};
        d(grey);
        d(clip);
        CHECK(std::fabs(grey[1] - 0.461f) < 0.02f);
        CHECK(clip[0] > 0.99f && clip[1] > 0.99f && clip[2] > 0.99f);
        std::printf("developer: grey %.3f %.3f %.3f\n", grey[0], grey[1], grey[2]);
    }

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all play tests passed\n");
    return 0;
}
