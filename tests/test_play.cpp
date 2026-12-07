// The player's rendering: a grey card comes out grey at its brightness through the white balance
// and the forward matrix, the shading map's gains are applied where the frame falls on it,
// clipped highlights are white, and the picture is turned upright.
//
// SPDX-License-Identifier: GPL-2.0-or-later
#include "play/render.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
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

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all play tests passed\n");
    return 0;
}
