// SPDX-License-Identifier: GPL-2.0-or-later
#include "play/render.h"

#include <algorithm>
#include <cmath>

namespace mlvrec::play {
namespace {


void Mul(const double* a, const double* b, double* out) {
    double t[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) t[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    std::copy_n(t, 9, out);
}

bool Invert(const double* m, double* out) {
    const double d = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (std::fabs(d) < 1e-12) return false;
    out[0] = (m[4] * m[8] - m[5] * m[7]) / d;
    out[1] = (m[2] * m[7] - m[1] * m[8]) / d;
    out[2] = (m[1] * m[5] - m[2] * m[4]) / d;
    out[3] = (m[5] * m[6] - m[3] * m[8]) / d;
    out[4] = (m[0] * m[8] - m[2] * m[6]) / d;
    out[5] = (m[2] * m[3] - m[0] * m[5]) / d;
    out[6] = (m[3] * m[7] - m[4] * m[6]) / d;
    out[7] = (m[1] * m[6] - m[0] * m[7]) / d;
    out[8] = (m[0] * m[4] - m[1] * m[3]) / d;
    return true;
}

bool Given(const Rational* r) {
    for (int i = 0; i < 9; ++i)
        if (r[i].num) return true;
    return false;
}

void Values(const Rational* r, double* out) {
    for (int i = 0; i < 9; ++i) out[i] = r[i].value();
}

// XYZ (D50) to linear sRGB (D65, Bradford), and XYZ (D65) to linear sRGB
constexpr double kXyzD50ToSrgb[9] = {3.1338561, -1.6168667, -0.4906146, -0.9787684, 1.9161415, 0.0334540,
                                     0.0719453, -0.2289914, 1.4052427};
constexpr double kXyzD65ToSrgb[9] = {3.2404542, -1.5371385, -0.4985314, -0.9692660, 1.8760108, 0.0415560,
                                     0.0556434, -0.2040259, 1.0572252};

// sRGB's curve, linear 0..1 in 4096 steps to 8 bits
const uint8_t* SrgbCurve() {
    static const std::vector<uint8_t> curve = [] {
        std::vector<uint8_t> c(4097);
        for (int i = 0; i <= 4096; ++i) {
            const double v = i / 4096.0;
            const double s = v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
            c[size_t(i)] = uint8_t(std::lround(std::clamp(s, 0.0, 1.0) * 255));
        }
        return c;
    }();
    return curve.data();
}

}  // namespace

Look makeLook(const PhoneCamera& camera, const PhoneFrame* frame, int width, int height, int bits) {
    Look l;
    const float white = frame && frame->white > 0 ? frame->white : camera.whiteLevel ? camera.whiteLevel : float((1 << bits) - 1);
    // the white balance as shot: the camera's values of a neutral; green 1
    double neutral[3] = {1, 1, 1};
    if (frame)
        for (int c = 0; c < 3; ++c)
            if (frame->asShotNeutral[c].value() > 0) neutral[c] = frame->asShotNeutral[c].value();
    const double wb[3] = {neutral[1] / neutral[0], 1, neutral[1] / neutral[2]};
    for (int p = 0; p < 4; ++p) {
        l.black[p] = frame ? frame->black[p] : 0;
        const int channel = p == 0 ? 0 : p == 3 ? 2 : 1;
        l.scale[p] = float(wb[channel] / std::max(1.0f, white - l.black[p]));
    }

    // white-balanced camera RGB to sRGB: the forward matrix (to XYZ D50) of the daylight
    // illuminant if there are two, else the colour matrix's inverse (it takes XYZ to the camera's)
    double m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const bool two = camera.flags & PhoneCamera::kIlluminant2;
    const bool second = two && camera.illuminant2 == 21;   // (D65)
    if ((camera.flags & PhoneCamera::kForward) && Given(second ? camera.forward2 : camera.forward1)) {
        double f[9];
        Values(second ? camera.forward2 : camera.forward1, f);
        Mul(kXyzD50ToSrgb, f, m);
    } else if (Given(second ? camera.colorMatrix2 : camera.colorMatrix1)) {
        double cm[9], inv[9];
        Values(second ? camera.colorMatrix2 : camera.colorMatrix1, cm);
        // the camera's balanced values: cm's rows over the neutral
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) cm[r * 3 + c] /= neutral[r] / neutral[1];
        if (Invert(cm, inv)) {
            Mul(kXyzD65ToSrgb, inv, m);
            for (int r = 0; r < 3; ++r) {   // a neutral to white
                const double sum = m[r * 3] + m[r * 3 + 1] + m[r * 3 + 2];
                if (sum > 1e-6)
                    for (int c = 0; c < 3; ++c) m[r * 3 + c] /= sum;
            }
        }
    }
    for (int i = 0; i < 9; ++i) l.matrix[i] = float(m[i]);

    // the shading map over the active array, the frame's cells on it
    if (frame && (frame->flags & PhoneFrame::kShading) && frame->mapWidth >= 2 && frame->mapHeight >= 2 &&
        frame->shading.size() == size_t(frame->mapWidth) * frame->mapHeight * 4) {
        const int* a = camera.activeArray;
        const int* r = camera.recordedArea;
        const double aw = a[2] - a[0], ah = a[3] - a[1];
        if (aw > 0 && ah > 0 && r[2] > r[0] && r[3] > r[1]) {
            l.mapWidth = frame->mapWidth;
            l.mapHeight = frame->mapHeight;
            l.shading = frame->shading;
            const double cellW = (r[2] - r[0]) / double(width / 2), cellH = (r[3] - r[1]) / double(height / 2);
            l.mapDx = cellW / aw * (l.mapWidth - 1);
            l.mapX0 = (r[0] - a[0]) / aw * (l.mapWidth - 1);
            l.mapDy = cellH / ah * (l.mapHeight - 1);
            l.mapY0 = (r[1] - a[1]) / ah * (l.mapHeight - 1);
        }
    }

    // upright: as a still would be (the device's rotation when it was taken)
    const int device = frame ? (frame->orientation + 45) / 90 * 90 % 360 : 0;
    l.rotation = camera.lensFacing == 1 ? (camera.sensorOrientation - device + 360) % 360 : (camera.sensorOrientation + device) % 360;
    return l;
}

void pictureSize(const Look& look, int width, int height, int* outWidth, int* outHeight) {
    const bool turned = look.rotation == 90 || look.rotation == 270;
    *outWidth = turned ? height / 2 : width / 2;
    *outHeight = turned ? width / 2 : height / 2;
}

void renderHalf(const uint16_t* raw, int width, int height, const Look& l, uint32_t* out, int outStride) {
    const int cw = width / 2, ch = height / 2;
    const uint8_t* curve = SrgbCurve();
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

}  // namespace mlvrec::play
