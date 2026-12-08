// SPDX-License-Identifier: GPL-2.0-or-later
#include "play/render.h"

#include <algorithm>
#include <cmath>
#include <utility>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace mlvcam::play {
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

namespace {

constexpr int kBand = 16;   // rows made at a time, then written out turned

// One cell (the 2x2 RGGB values at r0, r1) to the curve's indices, as the NEON loop works it out
inline void Cell(const uint16_t* r0, const uint16_t* r1, const float* black, const float* g, const float* m, uint16_t* i) {
    const float R = std::min(1.0f, (r0[0] - black[0]) * g[0]);
    const float G = std::min(1.0f, 0.5f * ((r0[1] - black[1]) * g[1] + (r1[0] - black[2]) * g[2]));
    const float B = std::min(1.0f, (r1[1] - black[3]) * g[3]);
    i[0] = uint16_t(std::clamp(m[0] * R + m[1] * G + m[2] * B, 0.0f, 1.0f) * 4096);
    i[1] = uint16_t(std::clamp(m[3] * R + m[4] * G + m[5] * B, 0.0f, 1.0f) * 4096);
    i[2] = uint16_t(std::clamp(m[6] * R + m[7] * G + m[8] * B, 0.0f, 1.0f) * 4096);
}

}  // namespace

void renderHalf(const uint16_t* raw, int width, int height, const Look& l, uint32_t* out, int outStride) {
    const int cw = width / 2, ch = height / 2;
    if (cw < 1 || ch < 1) return;
    const uint8_t* curve = SrgbCurve();
    const float* m = l.matrix;
    const bool shading = !l.shading.empty();
    const size_t plane = size_t(l.mapWidth) * l.mapHeight;
    // the map's columns for each cell: where each pair of columns' cells start, and each cell's
    // weight between them
    std::vector<int> segStart;
    std::vector<float> fx;
    if (shading) {
        segStart.assign(size_t(l.mapWidth), cw);
        fx.resize(size_t(cw));
        for (int x = cw - 1; x >= 0; --x) {
            const double u = std::clamp(l.mapX0 + (x + 0.5) * l.mapDx, 0.0, double(l.mapWidth - 1));
            const int j = std::min(int(u), l.mapWidth - 2);
            fx[size_t(x)] = float(u - j);
            segStart[size_t(j)] = x;
        }
        for (int j = l.mapWidth - 2; j >= 0; --j) segStart[size_t(j)] = std::min(segStart[size_t(j)], segStart[size_t(j) + 1]);
    }
    // per row: each cell's gain for each CFA position (the map's, times the white balance scale)
    std::vector<float> gains(size_t(4) * cw);
    float* gp[4] = {gains.data(), gains.data() + cw, gains.data() + 2 * cw, gains.data() + 3 * cw};
    if (!shading)
        for (int p = 0; p < 4; ++p) std::fill_n(gp[p], cw, l.scale[p]);
    std::vector<uint16_t> idx(size_t(3) * cw);
    uint16_t* ir = idx.data();
    uint16_t* ig = ir + cw;
    uint16_t* ib = ig + cw;
    std::vector<uint32_t> band(size_t(kBand) * cw);

    for (int y0 = 0; y0 < ch; y0 += kBand) {
        const int rows = std::min(kBand, ch - y0);
        for (int yy = 0; yy < rows; ++yy) {
            const int y = y0 + yy;
            const uint16_t* r0 = raw + size_t(2 * y) * width;
            const uint16_t* r1 = r0 + width;
            if (shading) {
                const double v = std::clamp(l.mapY0 + (y + 0.5) * l.mapDy, 0.0, double(l.mapHeight - 1));
                const int my = std::min(int(v), l.mapHeight - 2);
                const float fy = float(v - my);
                for (int p = 0; p < 4; ++p) {
                    // the map's row here (down between its two rows), then along it, scaled
                    const float* s = l.shading.data() + p * plane + size_t(my) * l.mapWidth;
                    float col[64];
                    float* c = l.mapWidth <= 64 ? col : nullptr;
                    std::vector<float> big;
                    if (!c) big.resize(size_t(l.mapWidth)), c = big.data();
                    for (int j = 0; j < l.mapWidth; ++j) c[j] = (s[j] + (s[l.mapWidth + j] - s[j]) * fy) * l.scale[p];
                    for (int j = 0; j + 1 < l.mapWidth; ++j) {
                        const float c0 = c[j], d = c[j + 1] - c[j];
                        for (int x = segStart[size_t(j)]; x < segStart[size_t(j) + 1]; ++x) gp[p][x] = c0 + d * fx[size_t(x)];
                    }
                }
            }
            // each cell to the curve's indices
            int x = 0;
#if defined(__aarch64__)
            {
                // (the matrix times 4096, the clamp to 0 .. 4096: a power of two, the same values
                // as Cell's)
                const float32x4_t one = vdupq_n_f32(1), zero = vdupq_n_f32(0), steps = vdupq_n_f32(4096);
                float m4[9];
                for (int k = 0; k < 9; ++k) m4[k] = m[k] * 4096;
                const float32x4_t b0 = vdupq_n_f32(l.black[0]), b1 = vdupq_n_f32(l.black[1]), b2 = vdupq_n_f32(l.black[2]),
                                  b3 = vdupq_n_f32(l.black[3]);
                auto f = [](uint16x4_t v) { return vcvtq_f32_u32(vmovl_u16(v)); };
                auto index = [&](float32x4_t R, float32x4_t G, float32x4_t B, int k) {
                    float32x4_t v = vmulq_n_f32(R, m4[k]);
                    v = vfmaq_n_f32(v, G, m4[k + 1]);
                    v = vfmaq_n_f32(v, B, m4[k + 2]);
                    return vmovn_u32(vcvtq_u32_f32(vminq_f32(vmaxq_f32(v, zero), steps)));
                };
                const float32x4_t half = vdupq_n_f32(0.5f);
                for (; x + 8 <= cw; x += 8) {
                    const uint16x8x2_t a = vld2q_u16(r0 + 2 * x), b = vld2q_u16(r1 + 2 * x);
                    uint16x4_t outR[2], outG[2], outB[2];
                    for (int h = 0; h < 2; ++h) {
                        const int o = x + 4 * h;
                        const uint16x4_t vr = h ? vget_high_u16(a.val[0]) : vget_low_u16(a.val[0]);
                        const uint16x4_t vg1 = h ? vget_high_u16(a.val[1]) : vget_low_u16(a.val[1]);
                        const uint16x4_t vg2 = h ? vget_high_u16(b.val[0]) : vget_low_u16(b.val[0]);
                        const uint16x4_t vb = h ? vget_high_u16(b.val[1]) : vget_low_u16(b.val[1]);
                        const float32x4_t R = vminq_f32(one, vmulq_f32(vsubq_f32(f(vr), b0), vld1q_f32(gp[0] + o)));
                        const float32x4_t G = vminq_f32(one, vmulq_f32(half, vaddq_f32(vmulq_f32(vsubq_f32(f(vg1), b1), vld1q_f32(gp[1] + o)),
                                                                                    vmulq_f32(vsubq_f32(f(vg2), b2), vld1q_f32(gp[2] + o)))));
                        const float32x4_t B = vminq_f32(one, vmulq_f32(vsubq_f32(f(vb), b3), vld1q_f32(gp[3] + o)));
                        outR[h] = index(R, G, B, 0);
                        outG[h] = index(R, G, B, 3);
                        outB[h] = index(R, G, B, 6);
                    }
                    vst1q_u16(ir + x, vcombine_u16(outR[0], outR[1]));
                    vst1q_u16(ig + x, vcombine_u16(outG[0], outG[1]));
                    vst1q_u16(ib + x, vcombine_u16(outB[0], outB[1]));
                }
            }
#endif
            for (; x < cw; ++x) {
                const float g[4] = {gp[0][x], gp[1][x], gp[2][x], gp[3][x]};
                uint16_t i[3];
                Cell(r0 + 2 * x, r1 + 2 * x, l.black, g, m, i);
                ir[x] = i[0], ig[x] = i[1], ib[x] = i[2];
            }
            // through the curve
            uint32_t* row = band.data() + size_t(yy) * cw;
            for (x = 0; x < cw; ++x)
                row[x] = uint32_t(curve[ir[x]]) | uint32_t(curve[ig[x]]) << 8 | uint32_t(curve[ib[x]]) << 16 | 0xFF000000u;
        }
        // the band out, turned: at 90 and 270 degrees a cell column becomes a picture row, a band's
        // rows together in it (NEON: 4 x 4 blocks transposed in registers)
        const uint32_t* b = band.data();
        if (l.rotation == 90 || l.rotation == 270) {
            const bool cw90 = l.rotation == 90;
            // cell (x, y) to (ch - 1 - y, x) at 90, to (y, cw - 1 - x) at 270
            auto dest = [&](int x) {
                return cw90 ? out + size_t(x) * outStride + (ch - y0 - rows) : out + size_t(cw - 1 - x) * outStride + y0;
            };
            int x = 0;
#if defined(__aarch64__)
            if (rows == kBand)
                for (; x + 4 <= cw; x += 4)
                    for (int yy = 0; yy < rows; yy += 4) {
                        uint32x4_t r[4];
                        for (int k = 0; k < 4; ++k) r[k] = vld1q_u32(b + size_t(yy + k) * cw + x);
                        if (cw90) std::swap(r[0], r[3]), std::swap(r[1], r[2]);   // (the rows reversed)
                        const uint32x4_t t0 = vtrn1q_u32(r[0], r[1]), t1 = vtrn2q_u32(r[0], r[1]);
                        const uint32x4_t t2 = vtrn1q_u32(r[2], r[3]), t3 = vtrn2q_u32(r[2], r[3]);
                        const uint64x2_t u0 = vreinterpretq_u64_u32(t0), u1 = vreinterpretq_u64_u32(t1);
                        const uint64x2_t u2 = vreinterpretq_u64_u32(t2), u3 = vreinterpretq_u64_u32(t3);
                        const uint32x4_t col[4] = {vreinterpretq_u32_u64(vtrn1q_u64(u0, u2)), vreinterpretq_u32_u64(vtrn1q_u64(u1, u3)),
                                                   vreinterpretq_u32_u64(vtrn2q_u64(u0, u2)), vreinterpretq_u32_u64(vtrn2q_u64(u1, u3))};
                        const int at = cw90 ? rows - 4 - yy : yy;
                        for (int k = 0; k < 4; ++k) vst1q_u32(dest(x + k) + at, col[k]);
                    }
#endif
            for (; x < cw; ++x) {
                uint32_t* d = dest(x);
                for (int yy = 0; yy < rows; ++yy) d[cw90 ? rows - 1 - yy : yy] = b[size_t(yy) * cw + x];
            }
        } else if (l.rotation == 180) {   // cell (x, y) to (cw - 1 - x, ch - 1 - y)
            for (int yy = 0; yy < rows; ++yy) {
                uint32_t* d = out + size_t(ch - 1 - y0 - yy) * outStride;
                const uint32_t* src = b + size_t(yy) * cw;
                for (int x = 0; x < cw; ++x) d[cw - 1 - x] = src[x];
            }
        } else {
            for (int yy = 0; yy < rows; ++yy) std::copy_n(b + size_t(yy) * cw, cw, out + size_t(y0 + yy) * outStride);
        }
    }
}

}  // namespace mlvcam::play
