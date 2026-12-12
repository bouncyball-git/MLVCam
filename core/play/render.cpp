// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "play/render.h"

#include <algorithm>
#include <cmath>
#include <mutex>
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
constexpr double kIdentity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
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

// v in [0, 1] as an index of the curve (0 to 4096); NaN 0 (std::clamp keeps a NaN, and a NaN
// converted to an int is undefined: on x86 INT_MIN, an index far outside the curve)
inline int CurveIndex(float v) { return v > 0 ? int((v < 1 ? v : 1) * 4096) : 0; }

// linear sRGB (Rec.709's colours, D65) to linear Display P3 and to linear BT.2020
constexpr double kSrgbToP3[9] = {0.8224621, 0.1775380, 0.0, 0.0331941, 0.9668058, 0.0, 0.0170827, 0.0723974, 0.9105199};
constexpr double kSrgbTo2020[9] = {0.6274040, 0.3292820, 0.0433136, 0.0690970, 0.9195400, 0.0113612,
                                   0.0163916, 0.0880132, 0.8955950};

// HLG (BT.2100): scene light 0..1 to the signal, and back
constexpr double kHlgA = 0.17883277, kHlgB = 0.28466892, kHlgC = 0.55991073;
double Hlg(double e) { return e <= 1.0 / 12 ? std::sqrt(3 * e) : kHlgA * std::log(12 * e - kHlgB) + kHlgC; }
double HlgInverse(double s) { return s <= 0.5 ? s * s / 3 : (std::exp((s - kHlgC) / kHlgA) + kHlgB) / 12; }

// The screens' encodings: linear 0..1 in kSteps steps to 8 or 10 bits (finer than the curve's
// 4096: HLG's start is steep, and a 10-bit raw's darkest values a step apart there)
constexpr int kSteps = 16384;
double SrgbEncode(double v) { return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055; }
const uint16_t* Encoding(Display d) {
    auto make = [](double (*f)(double), int top) {
        std::vector<uint16_t> t(kSteps + 1);
        for (int i = 0; i <= kSteps; ++i) t[size_t(i)] = uint16_t(std::lround(std::clamp(f(double(i) / kSteps), 0.0, 1.0) * top));
        return t;
    };
    static const std::vector<uint16_t> s8 = make(SrgbEncode, 255), s10 = make(SrgbEncode, 1023), h10 = make(Hlg, 1023);
    return d == Display::Sdr ? s8.data() : d == Display::P3 ? s10.data() : h10.data();
}

// A screen's encoding with the wheels' grade after it: a table per channel (R, G, B back to back).
// The last ones made kept: the player makes a look for every frame, the grade the same.
std::shared_ptr<const std::vector<uint16_t>> Graded(Display d, const color::Grade& grade) {
    static std::mutex m;
    static Display lastD = Display::Srgb;
    static color::Grade lastGrade;
    static std::shared_ptr<const std::vector<uint16_t>> last;
    std::lock_guard<std::mutex> lk(m);
    if (last && lastD == d && lastGrade == grade) return last;
    const int top = tenBits(d) ? 1023 : 255;
    double (*const f)(double) = d == Display::Hlg ? Hlg : SrgbEncode;
    auto t = std::make_shared<std::vector<uint16_t>>(size_t(3) * (kSteps + 1));
    for (int i = 0; i <= kSteps; ++i) {
        const double e = std::clamp(f(double(i) / kSteps), 0.0, 1.0);
        for (int c = 0; c < 3; ++c) (*t)[size_t(c) * (kSteps + 1) + size_t(i)] = uint16_t(std::lround(grade.apply(c, e) * top));
    }
    lastD = d;
    lastGrade = grade;
    last = t;
    return last;
}

constexpr int kShoulderSteps = 1024;

// A pixel's linear values (the screen's colours, scaled for it) as the screen's: Sdr's and P3's
// shoulder on the brightest (all three by its gain: the hue kept), then the encoding, packed
class Encoder {
public:
    explicit Encoder(const Look& l)
        : t_{l.graded ? l.graded->data() : Encoding(l.display), l.graded ? l.graded->data() + (kSteps + 1) : Encoding(l.display),
             l.graded ? l.graded->data() + 2 * (kSteps + 1) : Encoding(l.display)},
          ten_(tenBits(l.display)), knee_(l.knee), top_(l.top), g_(l.shoulder.data()),
          per_(l.shoulder.size() > 1 ? float(l.shoulder.size() - 1) / (l.top - l.knee) : 0), sat_(l.saturation),
          vib_(l.vibrance), y_{l.luma[0], l.luma[1], l.luma[2]} {}
    uint32_t operator()(float r, float g, float b) const {
        Shape(r, g, b);
        const uint32_t R = t_[0][int((r < 1 ? r : 1) * kSteps)], G = t_[1][int((g < 1 ? g : 1) * kSteps)],
                       B = t_[2][int((b < 1 ? b : 1) * kSteps)];
        return ten_ ? R | G << 10 | B << 20 | 3u << 30 : R | G << 8 | B << 16 | 0xFF000000u;
    }
    // (as floats: the codes over their top, 0 .. 1)
    void floats(float& r, float& g, float& b) const {
        Shape(r, g, b);
        const float per = ten_ ? 1.0f / 1023 : 1.0f / 255;
        r = float(t_[0][int((r < 1 ? r : 1) * kSteps)]) * per;
        g = float(t_[1][int((g < 1 ? g : 1) * kSteps)]) * per;
        b = float(t_[2][int((b < 1 ? b : 1) * kSteps)]) * per;
    }

private:
    // (the screen's linear values, its colours: saturation and vibrance, the gains; 0 .. 1 after)
    void Shape(float& r, float& g, float& b) const {
        if (sat_ != 1 || vib_ != 0) {   // (about the luminance: a grey stays grey)
            float k = sat_;
            if (vib_ != 0) {   // (the more the less saturated: its saturation (max - min) / max)
                const float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
                const float have = mx > 0 ? std::clamp((mx - mn) / mx, 0.0f, 1.0f) : 0;
                k *= 1 + vib_ * (1 - have) * (1 - have);
            }
            const float y = y_[0] * r + y_[1] * g + y_[2] * b;
            r = y + (r - y) * k, g = y + (g - y) * k, b = y + (b - y) * k;
        }
        r = r > 0 ? r : 0, g = g > 0 ? g : 0, b = b > 0 ? b : 0;   // (NaN: 0)
        const float mx = std::max(r, std::max(g, b));
        if (mx > knee_) {
            float k;
            if (mx >= top_ || !per_) {
                k = 1 / mx;
            } else {
                const float u = (mx - knee_) * per_;
                const int i = int(u);
                k = g_[i] + (g_[i + 1] - g_[i]) * (u - float(i));
            }
            r *= k, g *= k, b *= k;
        }
    }

    const uint16_t* t_[3];   // (each channel's encoding: the screen's, or graded)
    bool ten_;
    float knee_, top_;
    const float* g_;
    float per_;
    float sat_, vib_;
    float y_[3];
};

}  // namespace

struct Developer::Made {
    Look look;
    Encoder encode;   // (its tables the look's: made after it)
    explicit Made(const Look& l) : look(l), encode(look) {}
};

Developer::Developer(const Look& look) : made_(std::make_shared<const Made>(look)) {}

void Developer::operator()(float rgb[3]) const {
    const float* m = made_->look.matrix;
    const float r = std::min(rgb[0], 1.0f), g = std::min(rgb[1], 1.0f), b = std::min(rgb[2], 1.0f);
    float R = m[0] * r + m[1] * g + m[2] * b, G = m[3] * r + m[4] * g + m[5] * b, B = m[6] * r + m[7] * g + m[8] * b;
    made_->encode.floats(R, G, B);
    rgb[0] = R, rgb[1] = G, rgb[2] = B;
}

void setDisplay(Look& l, Display d, float greyStops, const Adjust& adjust) {
    l.display = d;
    l.knee = l.top = 1;
    l.shoulder.clear();
    l.saturation = 1;
    l.vibrance = 0;
    l.graded.reset();
    if (d == Display::Srgb) return;
    if (!adjust.grade.neutral()) l.graded = Graded(d, adjust.grade);
    // grey (a share of the clip) to the screen's: 18% (HLG: of its reference white, signal 75%)
    const double grey = std::pow(2.0, std::clamp(double(greyStops), -8.0, -1.0));
    // (the look's exposure: all of it brighter or darker, the contrast and the shoulder after)
    const double k = (d == Display::Hlg ? 0.18 * HlgInverse(0.75) : 0.18) / grey * std::exp2(std::clamp(double(adjust.exposure), -5.0, 5.0));
    const double* to = d == Display::P3 ? kSrgbToP3 : d == Display::Hlg ? kSrgbTo2020 : kIdentity;
    double m[9];
    for (int i = 0; i < 9; ++i) m[i] = l.matrix[i];
    Mul(to, m, m);
    for (int i = 0; i < 9; ++i) l.matrix[i] = float(m[i] * k);
    // (the screen's luminance weights: its primaries' Y)
    static constexpr float kY[3][3] = {{0.2126f, 0.7152f, 0.0722f}, {0.2290f, 0.6917f, 0.0793f}, {0.2627f, 0.6780f, 0.0593f}};
    const int yi = d == Display::P3 ? 1 : d == Display::Hlg ? 2 : 0;
    std::copy_n(kY[yi], 3, l.luma);
    const double g = d == Display::Hlg ? 0.18 * HlgInverse(0.75) : 0.18;   // (grey, the screen's)
    if (!adjust.neutral()) {
        // the gains from 0 to the clip (past it: all at the top): the contrast, then (SDR) the
        // shoulder from 0.6 to its new top; HLG's cut at 1
        const double contrast = std::clamp(double(adjust.contrast), 0.3, 3.0);
        l.saturation = std::clamp(adjust.saturation, 0.0f, 3.0f);
        l.vibrance = std::clamp(adjust.vibrance, -1.0f, 2.0f);
        const double top = g * std::pow(k / g, contrast);   // (the clip, contrasted)
        const double knee = d == Display::Hlg || top <= 1 ? 1e9 : std::min(0.6, top * 0.5);
        const double a = 1 / (1 - std::min(knee, 0.99)), span = 1 - std::exp(-a * (top - knee));
        l.knee = 0;
        l.top = float(k);
        l.shoulder.resize(kShoulderSteps * 4 + 1);   // (finer: the power steep near 0)
        const int n = int(l.shoulder.size()) - 1;
        for (int i = 0; i <= n; ++i) {
            const double v = std::max(k * i / n, 1e-6);
            double c = g * std::pow(v / g, contrast);
            if (c > knee) c = knee + (1 - knee) * (1 - std::exp(-a * (c - knee))) / span;
            l.shoulder[size_t(i)] = float(std::min(c, 1.0) / v);
        }
        return;
    }
    if (d == Display::Hlg) {   // (the clip under HLG's top: all of it shown; past it, cut)
        l.knee = l.top = 1;
        return;
    }
    // the shoulder: straight to the knee, then easing (exponentially, its slope 1 at the knee,
    // about) so the clip (at k) lands on white; with the clip at white or under it, none
    l.top = float(k);
    if (k <= 1) {
        l.knee = l.top;
        return;
    }
    const double knee = std::min(0.6, k * 0.5), a = 1 / (1 - knee), span = 1 - std::exp(-a * (k - knee));
    l.knee = float(knee);
    l.shoulder.resize(kShoulderSteps + 1);
    for (int i = 0; i <= kShoulderSteps; ++i) {
        const double v = knee + (k - knee) * i / kShoulderSteps;
        const double f = knee + (1 - knee) * (1 - std::exp(-a * (v - knee))) / span;
        l.shoulder[size_t(i)] = float(f / v);
    }
}

Look makeLook(const PhoneCamera& camera, const PhoneFrame* frame, int width, int height, int bits) {
    Look l;
    // (a damaged file's numbers, NaN or infinite, not taken: the levels, the matrix, the maps)
    const float white = frame && frame->white > 0 && std::isfinite(frame->white) ? frame->white
                        : camera.whiteLevel                                   ? camera.whiteLevel
                                                                              : float((1 << bits) - 1);
    // the white balance as shot: the camera's values of a neutral; green 1
    double neutral[3] = {1, 1, 1};
    if (frame)
        for (int c = 0; c < 3; ++c)
            if (frame->asShotNeutral[c].value() > 0) neutral[c] = frame->asShotNeutral[c].value();
    const double wb[3] = {neutral[1] / neutral[0], 1, neutral[1] / neutral[2]};
    for (int p = 0; p < 4; ++p) {
        l.black[p] = frame && std::isfinite(frame->black[p]) ? std::clamp(frame->black[p], 0.0f, white) : 0;
        const int channel = p == 0 ? 0 : p == 3 ? 2 : 1;
        l.scale[p] = float(wb[channel] / std::max(1.0f, white - l.black[p]));
    }

    // white-balanced camera RGB to sRGB: the forward matrix (to XYZ D50) of the daylight
    // illuminant if there are two, else the colour matrix's inverse (it takes XYZ to the camera's)
    double m[9];
    std::copy_n(kIdentity, 9, m);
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
    if (!std::all_of(m, m + 9, [](double v) { return std::isfinite(v) && std::fabs(v) < 1e6; }))
        std::copy_n(kIdentity, 9, m);
    for (int i = 0; i < 9; ++i) l.matrix[i] = float(m[i]);

    // the shading map over the active array, the frame's cells on it
    if (frame && (frame->flags & PhoneFrame::kShading) && frame->mapWidth >= 2 && frame->mapHeight >= 2 &&
        frame->shading.size() == size_t(frame->mapWidth) * frame->mapHeight * 4) {
        const int* a = camera.activeArray;
        const int* r = camera.recordedArea;
        // (in double: a file's numbers, their differences past an int's range)
        const double aw = double(a[2]) - a[0], ah = double(a[3]) - a[1];
        if (aw > 0 && ah > 0 && r[2] > r[0] && r[3] > r[1]) {
            l.mapWidth = frame->mapWidth;
            l.mapHeight = frame->mapHeight;
            l.shading = frame->shading;
            for (float& g : l.shading) g = std::isfinite(g) ? std::clamp(g, 0.0f, 256.0f) : 1.0f;
            const double cellW = (double(r[2]) - r[0]) / (width / 2), cellH = (double(r[3]) - r[1]) / (height / 2);
            l.mapDx = cellW / aw * (l.mapWidth - 1);
            l.mapX0 = (double(r[0]) - a[0]) / aw * (l.mapWidth - 1);
            l.mapDy = cellH / ah * (l.mapHeight - 1);
            l.mapY0 = (double(r[1]) - a[1]) / ah * (l.mapHeight - 1);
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
    i[0] = uint16_t(CurveIndex(m[0] * R + m[1] * G + m[2] * B));
    i[1] = uint16_t(CurveIndex(m[3] * R + m[4] * G + m[5] * B));
    i[2] = uint16_t(CurveIndex(m[6] * R + m[7] * G + m[8] * B));
}

// Each 2x2 cell's gain for each CFA position, a cell row at a time: the shading map's (down
// between its two rows, then along: one multiply-add a cell between two map columns) times the
// white balance scale; the scales alone without a map
class CellGains {
public:
    CellGains(const Look& l, int cells) : l_(l), shading_(!l.shading.empty()), gains_(size_t(4) * cells) {
        for (int p = 0; p < 4; ++p) g[p] = gains_.data() + size_t(p) * cells;
        if (!shading_) {
            for (int p = 0; p < 4; ++p) std::fill_n(g[p], cells, l.scale[p]);
            return;
        }
        // the map's columns for each cell: where each pair of columns' cells start, each cell's
        // weight between them
        segStart_.assign(size_t(l.mapWidth), cells);
        fx_.resize(size_t(cells));
        for (int x = cells - 1; x >= 0; --x) {
            const double u = std::clamp(l.mapX0 + (x + 0.5) * l.mapDx, 0.0, double(l.mapWidth - 1));
            const int j = std::min(int(u), l.mapWidth - 2);
            fx_[size_t(x)] = float(u - j);
            segStart_[size_t(j)] = x;
        }
        for (int j = l.mapWidth - 2; j >= 0; --j) segStart_[size_t(j)] = std::min(segStart_[size_t(j)], segStart_[size_t(j) + 1]);
        col_.resize(size_t(l.mapWidth));
    }
    void row(int y) {
        if (!shading_ || y == row_) return;
        row_ = y;
        const size_t plane = size_t(l_.mapWidth) * l_.mapHeight;
        const double v = std::clamp(l_.mapY0 + (y + 0.5) * l_.mapDy, 0.0, double(l_.mapHeight - 1));
        const int my = std::min(int(v), l_.mapHeight - 2);
        const float fy = float(v - my);
        float* c = col_.data();
        for (int p = 0; p < 4; ++p) {
            const float* s = l_.shading.data() + p * plane + size_t(my) * l_.mapWidth;
            for (int j = 0; j < l_.mapWidth; ++j) c[j] = (s[j] + (s[l_.mapWidth + j] - s[j]) * fy) * l_.scale[p];
            for (int j = 0; j + 1 < l_.mapWidth; ++j) {
                const float c0 = c[j], d = c[j + 1] - c[j];
                for (int x = segStart_[size_t(j)]; x < segStart_[size_t(j) + 1]; ++x) g[p][x] = c0 + d * fx_[size_t(x)];
            }
        }
    }
    float* g[4];

private:
    const Look& l_;
    bool shading_;
    std::vector<float> gains_, fx_, col_;
    std::vector<int> segStart_;
    int row_ = -1;
};

// A band of `rows` picture rows (from row y0 of a cw x ch picture, upright as stored) out, turned:
// at 90 and 270 degrees a column becomes a row, the band's rows together in it (NEON: 4 x 4 blocks
// transposed in registers)
void PutBand(const uint32_t* b, int rows, int y0, int cw, int ch, int rotation, uint32_t* out, int outStride) {
    if (rotation == 90 || rotation == 270) {
        const bool cw90 = rotation == 90;
        // (x, y) to (ch - 1 - y, x) at 90, to (y, cw - 1 - x) at 270
        auto dest = [&](int x) { return cw90 ? out + size_t(x) * outStride + (ch - y0 - rows) : out + size_t(cw - 1 - x) * outStride + y0; };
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
    } else if (rotation == 180) {   // (x, y) to (cw - 1 - x, ch - 1 - y)
        for (int yy = 0; yy < rows; ++yy) {
            uint32_t* d = out + size_t(ch - 1 - y0 - yy) * outStride;
            const uint32_t* src = b + size_t(yy) * cw;
            for (int x = 0; x < cw; ++x) d[cw - 1 - x] = src[x];
        }
    } else {
        for (int yy = 0; yy < rows; ++yy) std::copy_n(b + size_t(yy) * cw, cw, out + size_t(y0 + yy) * outStride);
    }
}

// renderHalf for a screen (Display other than Srgb): each cell's three values clipped at white,
// the matrix (to the screen's colours, scaled for it), then the Encoder
void RenderHalfFor(const uint16_t* raw, int width, int height, const Look& l, uint32_t* out, int outStride) {
    const int cw = width / 2, ch = height / 2;
    const float* m = l.matrix;
    const Encoder encode(l);
    CellGains gains(l, cw);
    float* const* gp = gains.g;
    std::vector<float> lin(size_t(3) * cw);
    float* lr = lin.data();
    float* lg = lr + cw;
    float* lb = lg + cw;
    std::vector<uint32_t> band(size_t(kBand) * cw);
    for (int y0 = 0; y0 < ch; y0 += kBand) {
        const int rows = std::min(kBand, ch - y0);
        for (int yy = 0; yy < rows; ++yy) {
            const int y = y0 + yy;
            const uint16_t* r0 = raw + size_t(2 * y) * width;
            const uint16_t* r1 = r0 + width;
            gains.row(y);
            int x = 0;
#if defined(__aarch64__)
            {
                const float32x4_t one = vdupq_n_f32(1), half = vdupq_n_f32(0.5f);
                const float32x4_t b0 = vdupq_n_f32(l.black[0]), b1 = vdupq_n_f32(l.black[1]), b2 = vdupq_n_f32(l.black[2]),
                                  b3 = vdupq_n_f32(l.black[3]);
                auto f = [](uint16x4_t v) { return vcvtq_f32_u32(vmovl_u16(v)); };
                auto row = [&](float32x4_t R, float32x4_t G, float32x4_t B, int k) {
                    float32x4_t v = vmulq_n_f32(R, m[k]);
                    v = vfmaq_n_f32(v, G, m[k + 1]);
                    return vfmaq_n_f32(v, B, m[k + 2]);
                };
                for (; x + 8 <= cw; x += 8) {
                    const uint16x8x2_t a = vld2q_u16(r0 + 2 * x), b = vld2q_u16(r1 + 2 * x);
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
                        vst1q_f32(lr + o, row(R, G, B, 0));
                        vst1q_f32(lg + o, row(R, G, B, 3));
                        vst1q_f32(lb + o, row(R, G, B, 6));
                    }
                }
            }
#endif
            for (; x < cw; ++x) {
                const uint16_t* c0 = r0 + 2 * x;
                const uint16_t* c1 = r1 + 2 * x;
                const float R = std::min(1.0f, (c0[0] - l.black[0]) * gp[0][x]);
                const float G = std::min(1.0f, 0.5f * ((c0[1] - l.black[1]) * gp[1][x] + (c1[0] - l.black[2]) * gp[2][x]));
                const float B = std::min(1.0f, (c1[1] - l.black[3]) * gp[3][x]);
                lr[x] = m[0] * R + m[1] * G + m[2] * B;
                lg[x] = m[3] * R + m[4] * G + m[5] * B;
                lb[x] = m[6] * R + m[7] * G + m[8] * B;
            }
            uint32_t* dst = band.data() + size_t(yy) * cw;
            for (x = 0; x < cw; ++x) dst[x] = encode(lr[x], lg[x], lb[x]);
        }
        PutBand(band.data(), rows, y0, cw, ch, l.rotation, out, outStride);
    }
}

}  // namespace

void renderHalf(const uint16_t* raw, int width, int height, const Look& l, uint32_t* out, int outStride) {
    const int cw = width / 2, ch = height / 2;
    if (cw < 1 || ch < 1) return;
    if (l.display != Display::Srgb) return RenderHalfFor(raw, width, height, l, out, outStride);
    const uint8_t* curve = SrgbCurve();
    const float* m = l.matrix;
    CellGains gains(l, cw);
    float* const* gp = gains.g;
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
            gains.row(y);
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
        PutBand(band.data(), rows, y0, cw, ch, l.rotation, out, outStride);
    }
}

void fullPictureSize(const Look& look, int width, int height, int* outWidth, int* outHeight) {
    const bool turned = look.rotation == 90 || look.rotation == 270;
    *outWidth = turned ? height : width;
    *outHeight = turned ? width : height;
}

void renderFull(const uint16_t* raw, int width, int height, const Look& l, uint32_t* out, int outStride, int rowBegin, int rowEnd) {
    const int w = width, h = height;
    if (w < 2 || h < 2) return;
    if (rowEnd < 0 || rowEnd > h) rowEnd = h;
    rowBegin = std::clamp(rowBegin, 0, rowEnd);
    const uint8_t* curve = SrgbCurve();
    const float* m = l.matrix;
    const bool screen = l.display != Display::Srgb;   // (else as it is: the curve)
    const Encoder encode(l);
    CellGains gains(l, w / 2);
    // each stored row's values, black off and its gains on (its own CFA positions'): three at a
    // time, the one above and below mirrored at the edges (the same colours two away)
    std::vector<float> lines(size_t(3) * w);
    auto mirror = [&](int y) { return y < 0 ? -y : y >= h ? 2 * h - 2 - y : y; };
    auto linear = [&](int y, float* d) {
        y = mirror(y);
        gains.row(y / 2);
        const uint16_t* r = raw + size_t(y) * w;
        const int py = (y & 1) * 2;
        const float b0 = l.black[py], b1 = l.black[py + 1];
        const float* g0 = gains.g[py];
        const float* g1 = gains.g[py + 1];
        for (int x = 0; x + 1 < w; x += 2) {
            d[x] = (r[x] - b0) * g0[x >> 1];
            d[x + 1] = (r[x + 1] - b1) * g1[x >> 1];
        }
    };
    float* rows3[3] = {lines.data(), lines.data() + w, lines.data() + 2 * w};
    int have = rowBegin - 2;   // (the row rows3[1] holds)
    std::vector<uint32_t> band(size_t(kBand) * w);
    for (int y0 = rowBegin; y0 < rowEnd; y0 += kBand) {
        const int rows = std::min(kBand, rowEnd - y0);
        for (int yy = 0; yy < rows; ++yy) {
            const int y = y0 + yy;
            if (have == y - 1) {   // (on a row: one new below)
                std::swap(rows3[0], rows3[1]);
                std::swap(rows3[1], rows3[2]);
                linear(y + 1, rows3[2]);
            } else {
                linear(y - 1, rows3[0]);
                linear(y, rows3[1]);
                linear(y + 1, rows3[2]);
            }
            have = y;
            const float* A = rows3[0];
            const float* B = rows3[1];
            const float* C = rows3[2];
            uint32_t* dst = band.data() + size_t(yy) * w;
            const bool blueRow = y & 1;
            for (int x = 0; x < w; ++x) {
                const int xm = x ? x - 1 : 1, xp = x + 1 < w ? x + 1 : w - 2;
                float R, G, Bl;
                const bool odd = x & 1;
                if (!blueRow && !odd) {   // R
                    R = B[x], G = 0.25f * (A[x] + C[x] + B[xm] + B[xp]), Bl = 0.25f * (A[xm] + A[xp] + C[xm] + C[xp]);
                } else if (!blueRow) {   // G on an R row
                    G = B[x], R = 0.5f * (B[xm] + B[xp]), Bl = 0.5f * (A[x] + C[x]);
                } else if (!odd) {   // G on a B row
                    G = B[x], R = 0.5f * (A[x] + C[x]), Bl = 0.5f * (B[xm] + B[xp]);
                } else {   // B
                    Bl = B[x], G = 0.25f * (A[x] + C[x] + B[xm] + B[xp]), R = 0.25f * (A[xm] + A[xp] + C[xm] + C[xp]);
                }
                // as renderHalf: clipped at white, the matrix, sRGB's curve (or the screen's)
                R = std::min(1.0f, R), G = std::min(1.0f, G), Bl = std::min(1.0f, Bl);
                if (screen) {
                    dst[x] = encode(m[0] * R + m[1] * G + m[2] * Bl, m[3] * R + m[4] * G + m[5] * Bl, m[6] * R + m[7] * G + m[8] * Bl);
                    continue;
                }
                const int r = CurveIndex(m[0] * R + m[1] * G + m[2] * Bl);
                const int gg = CurveIndex(m[3] * R + m[4] * G + m[5] * Bl);
                const int b = CurveIndex(m[6] * R + m[7] * G + m[8] * Bl);
                dst[x] = uint32_t(curve[r]) | uint32_t(curve[gg]) << 8 | uint32_t(curve[b]) << 16 | 0xFF000000u;
            }
        }
        PutBand(band.data(), rows, y0, w, h, l.rotation, out, outStride);
    }
}

}  // namespace mlvcam::play
