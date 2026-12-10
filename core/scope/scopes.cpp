// SPDX-License-Identifier: GPL-2.0-or-later
#include "scope/scopes.h"

#include <algorithm>
#include <cmath>

namespace mlvcam::scope {

namespace {

// (stops below the clip of a value of the range, 0..1 and on: a table by 1/kSteps of the range's
// 1/1024ths, log2 being slow for every cell)
constexpr int kSteps = 4096;
struct Tables {
    uint8_t code[kSteps * 2 + 1];     // the overlay's R: (stops + kStops) / kStops * 255, 0..2 of the range
    uint8_t level[kSteps * 2 + 1];    // the waveform's / histogram's row: tenths of a stop, 0..kLevels - 1
    float rec709[1025];               // Rec.709's curve, 0..1 by 1/1024
    Tables() {
        for (int i = 0; i <= kSteps * 2; ++i) {
            const double v = double(i) / kSteps;
            const double st = v > 0 ? std::log2(v) : -100.0;
            code[i] = uint8_t(std::clamp(std::lround((st + kStops) / kStops * 255.0), 0L, 255L));
            level[i] = uint8_t(std::clamp(long(std::floor((st + kStops) * 10.0)), 0L, long(kLevels - 1)));
        }
        for (int i = 0; i <= 1024; ++i) {
            const double v = i / 1024.0;
            rec709[i] = float(v < 0.018 ? 4.5 * v : 1.099 * std::pow(v, 0.45) - 0.099);
        }
    }
};
const Tables& T() {
    static const Tables t;
    return t;
}

}  // namespace

void Sample(const Frame& f, const Settings& s, Result& out) {
    const Tables& t = T();
    out.what = s.what;
    out.cells = 0;
    const int step = std::max(2, s.step / 2 * 2);
    const int cw = f.width / step, ch = f.height / step;
    // (whole numbers: the black each position's, rounded; the range, the white over the mean black)
    int black[4];
    for (int i = 0; i < 4; ++i) black[i] = int(std::lround(f.black[i]));
    const float range = f.white - (f.black[0] + f.black[1] + f.black[2] + f.black[3]) / 4;
    if (!f.pixels || cw <= 0 || ch <= 0 || range < 4) {
        out.width = out.height = 0;
        return;
    }
    const int irange = int(range);
    const int clipAt = int(range * 0.985f);   // (at the white, give or take its noise)
    const bool overlay = s.what & kOverlay, hist = s.what & kHistogram, wave = s.what & kWaveform,
               parade = s.what & kParade, vec = s.what & kVector;
    bool matrix = false;
    for (float m : f.toSrgb) matrix |= m != 0;
    // the luminance of a cell straight from its raw channels: balanced, through the matrix, Rec.709's
    // weights; in kSteps of the range (the tables' index)
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (matrix) std::copy(f.toSrgb, f.toSrgb + 9, m);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r * 3 + c] *= f.gain[c];
    const float k = float(kSteps) / range;
    const float lr = (0.2126f * m[0] + 0.7152f * m[3] + 0.0722f * m[6]) * k;
    const float lg = (0.2126f * m[1] + 0.7152f * m[4] + 0.0722f * m[7]) * k * 0.5f;   // (the two greens' sum)
    const float lb = (0.2126f * m[2] + 0.7152f * m[5] + 0.0722f * m[8]) * k;
    // a raw channel's table index, and the brightest's G (255: the white level), by its value
    std::vector<uint16_t>& at = out.indexCache;
    std::vector<uint8_t>& lin = out.linearCache;
    if (out.cacheRange != irange) {
        at.resize(size_t(irange) + 1);
        lin.resize(size_t(irange) + 1);
        for (int v = 0; v <= irange; ++v) {
            at[size_t(v)] = uint16_t(std::min(kSteps * 2, int(int64_t(v) * kSteps / irange)));
            lin[size_t(v)] = uint8_t(std::min(255, (v * 255 + irange / 2) / irange));
        }
        out.cacheRange = irange;
    }
    const uint16_t* idx = at.data();
    const uint8_t* linear = lin.data();
    const uint8_t* code = t.code;
    const uint8_t* level = t.level;

    out.width = overlay ? cw : 0;
    out.height = overlay ? ch : 0;
    if (overlay) out.overlay.assign(size_t(cw) * ch * 4, 255);
    else out.overlay.clear();
    if (hist) out.histogram.assign(3 * kBins, 0);
    else out.histogram.clear();
    uint32_t clippedN[3] = {0, 0, 0};
    const int planes = parade ? 3 : wave ? 1 : 0;
    out.waveform.assign(size_t(planes) * kCols * kLevels, 0);
    if (vec) out.vector.assign(kVec * kVec, 0);
    else out.vector.clear();
    const int across = s.axis == 0 ? cw : ch;
    uint8_t* o = overlay ? out.overlay.data() : nullptr;
    uint32_t* histo = hist ? out.histogram.data() : nullptr;
    uint16_t* wf = planes ? out.waveform.data() : nullptr;
    uint16_t* vs = vec ? out.vector.data() : nullptr;
    const size_t stride = f.stride;
    const int b0 = black[0], b1 = black[1], b2 = black[2], b3 = black[3];
    auto clampv = [irange](int v) { return v < 0 ? 0 : v > irange ? irange : v; };
    auto bump = [](uint16_t& c) { if (c != 0xFFFF) ++c; };
    // (the vectorscope's: balanced, to sRGB, of the range)
    const float inv = 1.0f / range;

    for (int cy = 0; cy < ch; ++cy) {
        const uint16_t* r0 = f.pixels + size_t(cy) * step * stride;
        const uint16_t* r1 = r0 + stride;
        const int rowCol = s.axis == 1 ? cy * kCols / across : 0;
        for (int cx = 0; cx < cw; ++cx) {
            const int x = cx * step;
            const int R = clampv(int(r0[x]) - b0), G1 = clampv(int(r0[x + 1]) - b1);
            const int G2 = clampv(int(r1[x]) - b2), B = clampv(int(r1[x + 1]) - b3);
            const int top = std::max(std::max(R, B), std::max(G1, G2));
            const bool clipped = top >= clipAt;
            const int yi = std::min(kSteps * 2, std::max(0, int(lr * float(R) + lg * float(G1 + G2) + lb * float(B))));
            if (o) {
                o[0] = clipped ? 255 : code[yi];
                o[1] = linear[top];
                o[2] = 0;
                o += 4;
            }
            if (histo) {
                const int G = (G1 + G2) >> 1;
                if (R >= clipAt) ++clippedN[0];
                else ++histo[level[idx[R]]];
                if (std::max(G1, G2) >= clipAt) ++clippedN[1];
                else ++histo[kBins + level[idx[G]]];
                if (B >= clipAt) ++clippedN[2];
                else ++histo[2 * kBins + level[idx[B]]];
            }
            if (wf) {
                int col = s.axis == 0 ? cx * kCols / across : rowCol;
                if (s.reversed) col = kCols - 1 - col;
                if (parade) {
                    const int G = (G1 + G2) >> 1;
                    bump(wf[(size_t(0) * kCols + col) * kLevels + (R >= clipAt ? kLevels - 1 : level[idx[R]])]);
                    bump(wf[(size_t(1) * kCols + col) * kLevels + (std::max(G1, G2) >= clipAt ? kLevels - 1 : level[idx[G]])]);
                    bump(wf[(size_t(2) * kCols + col) * kLevels + (B >= clipAt ? kLevels - 1 : level[idx[B]])]);
                } else {
                    bump(wf[size_t(col) * kLevels + (clipped ? kLevels - 1 : level[yi])]);
                }
            }
            // (every other cell each way: enough; the darkest, under 8 stops, and the clipped out)
            if (vs && !((cx | cy) & 1) && !clipped && yi > kSteps / 256) {
                const float cr = float(R) * inv, cg = float(G1 + G2) * 0.5f * inv, cb = float(B) * inv;
                const float sr = m[0] * cr + m[1] * cg + m[2] * cb;
                const float sg = m[3] * cr + m[4] * cg + m[5] * cb;
                const float sb = m[6] * cr + m[7] * cg + m[8] * cb;
                auto curve = [&](float v) { return t.rec709[std::clamp(int(v * 1024.0f + 0.5f), 0, 1024)]; };
                const float pr = curve(sr), pg = curve(sg), pb = curve(sb);
                const float py = 0.2126f * pr + 0.7152f * pg + 0.0722f * pb;
                const float u = (pb - py) / 1.8556f, w = (pr - py) / 1.5748f;   // (Cb, Cr: each -0.5 .. 0.5)
                const int vx = std::clamp(int((u + 0.5f) * kVec), 0, kVec - 1);
                const int vy = std::clamp(int((0.5f - w) * kVec), 0, kVec - 1);
                bump(vs[size_t(vy) * kVec + vx]);
            }
        }
    }
    out.cells = uint32_t(cw) * uint32_t(ch);
    std::copy(clippedN, clippedN + 3, out.clipped);
}

}  // namespace mlvcam::scope
