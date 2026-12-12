// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "scope/scopes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace mlvcam::scope {

namespace {

// Rec.709's curve, 0..1 by 1/1024, read between its points
struct Curve {
    float v[1026];
    Curve() {
        for (int i = 0; i <= 1024; ++i) {
            const double x = i / 1024.0;
            v[i] = float(x < 0.018 ? 4.5 * x : 1.099 * std::pow(x, 0.45) - 0.099);
        }
        v[1025] = v[1024];
    }
    float operator()(float x) const {
        x = std::clamp(x, 0.0f, 1.0f) * 1024.0f;
        const int i = int(x);
        return v[i] + (v[i + 1] - v[i]) * (x - float(i));
    }
};
const Curve& Rec709() {
    static const Curve c;
    return c;
}

// log2 of x > 0, within a hundredth (the float's exponent, its mantissa's by a parabola): a
// table by the range's steps was a stop wide a step 12 stops down, the shadows in rows
inline float FastLog2(float x) {
    uint32_t i;
    std::memcpy(&i, &x, 4);
    const float e = float(int((i >> 23) & 255) - 128);
    i = (i & 0x007FFFFFu) | 0x3F800000u;
    float m;
    std::memcpy(&m, &i, 4);
    return e + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f;
}
// a value of the range (1: the clip) to the waveform's row, tenths of a stop over kStops
inline int LevelOf(float v) {
    if (v <= 0) return 0;
    return std::clamp(int((FastLog2(v) + float(kStops)) * 10.0f), 0, kLevels - 1);
}
// ... to the overlay's R: (stops + kStops) / kStops * 255, 255 kept for the clipped. By a table of
// the float's top 16 bits (its sign, exponent and 7 bits of mantissa: 1/128 of a stop's span, a
// code is 12/255 of a stop), each entry the code of its span's middle: one load, not a log
struct CodeTable {
    uint8_t code[65536];
    CodeTable() {
        for (uint32_t i = 0; i < 65536; ++i) {
            const uint32_t bits = (i << 16) | 0x8000u;
            float v;
            std::memcpy(&v, &bits, 4);
            code[i] = !(v > 0) || !std::isfinite(v) ? (v > 0 ? 254 : 0)
                : uint8_t(std::clamp(int((std::log2(v) + float(kStops)) * (255.0f / kStops) + 0.5f), 0, 254));
        }
    }
};
const CodeTable& Codes() {
    static const CodeTable t;
    return t;
}
inline uint8_t CodeOf(const uint8_t* table, float v) {
    uint32_t bits;
    std::memcpy(&bits, &v, 4);
    return table[bits >> 16];
}

constexpr int kBlock = 4;   // the vectorscope's cells averaged, each way

}  // namespace

namespace {

// f(0) .. f(n - 1), each on a thread of its own (f(0) the caller's); back when all are done. (The
// threads take the caller's priority: Linux's nice a thread's, its new threads' too)
template <class F>
void RunBands(int n, F&& f) {
    if (n <= 1) {
        f(0);
        return;
    }
    std::vector<std::thread> t;
    t.reserve(size_t(n - 1));
    for (int b = 1; b < n; ++b) t.emplace_back([&f, b] { f(b); });
    f(0);
    for (std::thread& x : t) x.join();
}

}  // namespace

void Sample(const Frame& f, const Settings& s, Result& out) {
    const Curve& curve = Rec709();
    const uint8_t* codes = Codes().code;
    out.what = s.what;
    out.cells = 0;
    out.developed = false;
    out.floor = f.noise > 0 && f.noise < 1 ? std::log2(f.noise) : 0;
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
    // weights; of the range (1: the clip)
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (matrix) std::copy(f.toSrgb, f.toSrgb + 9, m);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r * 3 + c] *= f.gain[c];
    const float k = 1.0f / range;
    const float lr = (0.2126f * m[0] + 0.7152f * m[3] + 0.0722f * m[6]) * k;
    const float lg = (0.2126f * m[1] + 0.7152f * m[4] + 0.0722f * m[7]) * k * 0.5f;   // (the two greens' sum)
    const float lb = (0.2126f * m[2] + 0.7152f * m[5] + 0.0722f * m[8]) * k;
    // the brightest raw channel's G (255: the white level), by its value
    std::vector<uint8_t>& lin = out.linearCache;
    if (out.cacheRange != irange) {
        lin.resize(size_t(irange) + 1);
        out.spanLo.resize(size_t(irange) + 1);
        out.spanHi.resize(size_t(irange) + 1);
        for (int v = 0; v <= irange; ++v) {
            lin[size_t(v)] = uint8_t(std::min(255, (v * 255 + irange / 2) / irange));
            // (the value's span, v +- 1/2, in bins: tenths of a stop over kStops under the clip)
            auto bin = [&](double x) { return float(std::clamp((std::log2(x / irange) + kStops) * 10.0, 0.0, double(kBins))); };
            out.spanLo[size_t(v)] = v == 0 ? 0.0f : bin(v - 0.5);
            out.spanHi[size_t(v)] = v == 0 ? 0.0f : bin(v + 0.5);
        }
        out.cacheRange = irange;
    }
    const uint8_t* linear = lin.data();

    out.width = overlay ? cw : 0;
    out.height = overlay ? ch : 0;
    if (overlay) out.overlay.assign(size_t(cw) * ch * 4, 255);
    else out.overlay.clear();
    if (hist) {
        out.histogram.assign(3 * kBins, 0);
        out.rawCounts.assign(3 * (size_t(irange) + 1), 0);
    } else {
        out.histogram.clear();
    }
    // (the picture's values: the histogram counted straight into its bins)
    const Develop* dev = s.develop;
    uint32_t* rawN = hist && !dev ? out.rawCounts.data() : nullptr;
    uint32_t* devH = hist && dev ? out.histogram.data() : nullptr;
    const float wb[3] = {f.gain[0] / range, f.gain[1] / range, f.gain[2] / range};
    if (dev) {
        out.developed = true;
        float g[3] = {std::exp2(s.grey), std::exp2(s.grey), std::exp2(s.grey)};
        (*dev)(g);
        out.greyLevel = 0.2126f * g[0] + 0.7152f * g[1] + 0.0722f * g[2];
    }
    auto devLevel = [](float v) { return std::clamp(int(v * kLevels), 0, kLevels - 1); };
    const size_t rawStride = size_t(irange) + 1;
    uint32_t clippedN[3] = {0, 0, 0};
    const int planes = parade ? 3 : wave ? 1 : 0;
    out.waveform.assign(size_t(planes) * kCols * kLevels, 0);
    if (vec) out.vector.assign(kVec * kVec, 0);
    else out.vector.clear();
    const int across = s.axis == 0 ? cw : ch;
    uint8_t* o = overlay ? out.overlay.data() : nullptr;
    uint16_t* wf = planes ? out.waveform.data() : nullptr;
    uint16_t* vs = vec ? out.vector.data() : nullptr;
    uint32_t* const band0RawN = rawN;
    uint32_t* const band0DevH = devH;
    uint16_t* const band0Wf = wf;
    uint16_t* const band0Vs = vs;
    uint32_t* const band0Clipped = clippedN;
    const size_t stride = f.stride;
    const int b0 = black[0], b1 = black[1], b2 = black[2], b3 = black[3];
    auto clampv = [irange](int v) { return v < 0 ? 0 : v > irange ? irange : v; };
    auto bump = [](uint16_t& c) { if (c != 0xFFFF) ++c; };
    // (the waveform's: each value dithered over its span, ±½ of a raw step, so the shadows' few
    // values aren't a comb of lines: a cheap random; each column's cells counted, to even them)
    const float perStep = 1.0f / range;
    const float lumStep = lr + 2 * lg + lb;
    std::vector<uint32_t> colN(wf ? size_t(kCols) : 0);
    // (one draw a cell, three 10-bit parts of it; and every other cell row, or column when the
    // columns are rows, the parade every fourth: enough to fill the bins, the columns evened after)
    auto part = [](uint32_t r, int at) { return float((r >> (2 + 10 * at)) & 1023) * (1.0f / 1024.0f) - 0.5f; };
    // (the vectorscope's: balanced, to sRGB, of the range, middle grey brought to 18%; a block of
    // kBlock x kBlock cells averaged: one cell's a pixel a channel, its colour mostly noise)
    const float inv = 0.18f / std::exp2(s.grey) * std::exp2(s.exposure) / range;
    const int blocksW = vs ? cw / kBlock : 0;
    // the shading map's gains at each cell: its columns' places once, each row's map lerped once
    const bool shaded = f.shading && f.mapW >= 2 && f.mapH >= 2;
    std::vector<int> mapX;
    std::vector<float> mapA;
    if (shaded) {
        mapX.resize(size_t(cw));
        mapA.resize(size_t(cw));
        for (int cx = 0; cx < cw; ++cx) {
            const float fx = (cx + 0.5f) / cw * float(f.mapW - 1);
            mapX[size_t(cx)] = std::min(int(fx), f.mapW - 2);
            mapA[size_t(cx)] = fx - float(mapX[size_t(cx)]);
        }
    }
    // (the rows in bands, one a thread (Settings' threads): each band's counts its own, added after;
    // the vectorscope's blocks of rows whole in a band; band 0's straight into `out`)
    const int unit = vs ? kBlock : 2;
    const int bands = std::clamp(std::min(s.threads, ch / (unit * 16)), 1, 8);
    const int perBand = (ch / unit + bands - 1) / bands * unit;
    auto rowsOf = [&](int b, int& from, int& to) { from = std::min(ch, b * perBand), to = b == bands - 1 ? ch : std::min(ch, (b + 1) * perBand); };

    // the overlay alone (zebras or false colour, each frame): a loop of its own, nothing else's
    // bookkeeping in it; the shading's gains and the luminance's weights made one per cell, once a row
    if (o && !rawN && !wf && !vs) {
        // (the shading: each map row's gains across the cells once, times the channel's weight;
        // a cell row then blends two of them, straight along)
        std::vector<float> across;
        const float weight[4] = {lr, lg, lg, lb};
        if (shaded) {
            const size_t n = size_t(f.mapW) * f.mapH;
            across.resize(size_t(4) * f.mapH * cw);
            for (int p = 0; p < 4; ++p)
                for (int my = 0; my < f.mapH; ++my) {
                    const float* src = f.shading + size_t(p) * n + size_t(my) * f.mapW;
                    float* dst = &across[(size_t(p) * f.mapH + my) * cw];
                    for (int cx = 0; cx < cw; ++cx) {
                        const int ix = mapX[size_t(cx)];
                        dst[cx] = weight[p] * (src[ix] + (src[ix + 1] - src[ix]) * mapA[size_t(cx)]);
                    }
                }
        }
        RunBands(bands, [&](int band) {
        std::vector<float> wR(size_t(cw), lr), wG1(size_t(cw), lg), wG2(size_t(cw), lg), wB(size_t(cw), lb);
        float* w[4] = {wR.data(), wG1.data(), wG2.data(), wB.data()};
        int from, to;
        rowsOf(band, from, to);
        for (int cy = from; cy < to; ++cy) {
            const uint16_t* r0 = f.pixels + size_t(cy) * step * stride;
            const uint16_t* r1 = r0 + stride;
            if (shaded) {
                const float fy = (cy + 0.5f) / ch * float(f.mapH - 1);
                const int iy = std::min(int(fy), f.mapH - 2);
                const float ay = fy - float(iy), by = 1 - ay;
                for (int p = 0; p < 4; ++p) {
                    const float* a = &across[(size_t(p) * f.mapH + iy) * cw];
                    const float* b = a + cw;
                    float* d = w[p];
                    for (int cx = 0; cx < cw; ++cx) d[cx] = a[cx] * by + b[cx] * ay;
                }
            }
            uint8_t* row = o + size_t(cy) * cw * 4;
            for (int cx = 0; cx < cw; ++cx) {
                const int x = cx * step;
                const int R = clampv(int(r0[x]) - b0), G1 = clampv(int(r0[x + 1]) - b1);
                const int G2 = clampv(int(r1[x]) - b2), B = clampv(int(r1[x + 1]) - b3);
                const int top = std::max(std::max(R, B), std::max(G1, G2));
                const float lum = wR[size_t(cx)] * float(R) + wG1[size_t(cx)] * float(G1) + wG2[size_t(cx)] * float(G2) + wB[size_t(cx)] * float(B);
                row[4 * cx] = top >= clipAt ? 255 : CodeOf(codes, lum);
                row[4 * cx + 1] = linear[top];
                row[4 * cx + 2] = 0;
            }
        }
        });
        out.cells = uint32_t(cw) * uint32_t(ch);
        return;
    }

    // (the waveform's cells; when it's all that's asked, the rest not looked at)
    auto wfTakes = [parade](int i) { return parade ? (i & 3) == 0 : (i & 1) == 0; };
    const bool wfOnly = wf && !o && !rawN && !devH && !vs;
    // (the other bands' counts, added to band 0's after)
    struct Part {
        std::vector<uint32_t> rawN, devH, colN;
        std::vector<uint16_t> wf, vs;
        uint32_t clipped[3] = {0, 0, 0};
    };
    std::vector<Part> parts(size_t(bands - 1));
    RunBands(bands, [&](int band) {
    Part* part0 = band ? &parts[size_t(band - 1)] : nullptr;
    uint32_t* rawN = band0RawN;
    uint32_t* devH = band0DevH;
    uint16_t* wf = band0Wf;
    uint16_t* vs = band0Vs;
    uint32_t* clippedN = band0Clipped;
    uint32_t* colNp = colN.data();
    if (part0) {
        Part& pt = *part0;
        if (rawN) pt.rawN.assign(out.rawCounts.size(), 0), rawN = pt.rawN.data();
        if (devH) pt.devH.assign(out.histogram.size(), 0), devH = pt.devH.data();
        if (wf) pt.wf.assign(out.waveform.size(), 0), wf = pt.wf.data();
        if (vs) pt.vs.assign(out.vector.size(), 0), vs = pt.vs.data();
        pt.colN.assign(colN.size(), 0);
        colNp = pt.colN.data();
        clippedN = pt.clipped;
    }
    uint32_t rnd = 0x9E3779B9u + uint32_t(band) * 0x6A09E667u;
    std::vector<float> acc(size_t(blocksW) * 4);   // (R, G, B, any clipped)
    std::vector<float> mapRow(shaded ? size_t(f.mapW) * 4 : 0);
    float gR = 1, gG1 = 1, gG2 = 1, gB = 1;
    int from, to;
    rowsOf(band, from, to);
    for (int cy = from; cy < to; ++cy) {
        if (wfOnly && s.axis == 0 && !wfTakes(cy)) continue;
        const uint16_t* r0 = f.pixels + size_t(cy) * step * stride;
        const uint16_t* r1 = r0 + stride;
        uint8_t* o = overlay ? out.overlay.data() + size_t(cy) * cw * 4 : nullptr;
        const int rowCol = s.axis == 1 ? cy * kCols / across : 0;
        if (shaded) {
            const float fy = (cy + 0.5f) / ch * float(f.mapH - 1);
            const int iy = std::min(int(fy), f.mapH - 2);
            const float ay = fy - float(iy);
            const size_t n = size_t(f.mapW) * f.mapH;
            for (int p = 0; p < 4; ++p)
                for (int mx = 0; mx < f.mapW; ++mx) {
                    const float* plane = f.shading + size_t(p) * n;
                    mapRow[size_t(p) * f.mapW + mx] = plane[size_t(iy) * f.mapW + mx] * (1 - ay) + plane[size_t(iy + 1) * f.mapW + mx] * ay;
                }
        }
        for (int cx = 0; cx < cw; ++cx) {
            if (wfOnly && s.axis == 1 && !wfTakes(cx)) continue;
            const int x = cx * step;
            const int R = clampv(int(r0[x]) - b0), G1 = clampv(int(r0[x + 1]) - b1);
            const int G2 = clampv(int(r1[x]) - b2), B = clampv(int(r1[x + 1]) - b3);
            const int top = std::max(std::max(R, B), std::max(G1, G2));
            const bool clipped = top >= clipAt;
            if (shaded) {
                const int ix = mapX[size_t(cx)];
                const float ax = mapA[size_t(cx)];
                auto gain = [&](int p) { const float* r = &mapRow[size_t(p) * f.mapW + ix]; return r[0] + (r[1] - r[0]) * ax; };
                gR = gain(0), gG1 = gain(1), gG2 = gain(2), gB = gain(3);
            }
            // (the shading undone: what's measured in stops)
            const float fR = float(R) * gR, fG1 = float(G1) * gG1, fG2 = float(G2) * gG2, fB = float(B) * gB;
            const float lum = lr * fR + lg * (fG1 + fG2) + lb * fB;
            const bool wfHere = wf && wfTakes(s.axis == 0 ? cy : cx);
            float d[3] = {0, 0, 0};   // (the picture's values: the cell developed)
            if (dev && (devH || wfHere)) {
                d[0] = R >= clipAt ? 1.0f : fR * wb[0];
                d[1] = std::max(G1, G2) >= clipAt ? 1.0f : (fG1 + fG2) * 0.5f * wb[1];
                d[2] = B >= clipAt ? 1.0f : fB * wb[2];
                (*dev)(d);
            }
            if (devH) {
                const bool cut[3] = {R >= clipAt, std::max(G1, G2) >= clipAt, B >= clipAt};
                for (int c = 0; c < 3; ++c) {
                    if (cut[c] || d[c] >= 0.999f) ++clippedN[c];
                    else ++devH[size_t(c) * kBins + std::min(kBins - 1, int(d[c] * kBins))];
                }
            }
            if (o) {
                o[0] = clipped ? 255 : CodeOf(codes, lum);
                o[1] = linear[top];
                o[2] = 0;
                o += 4;
            }
            if (rawN) {
                // (by raw value: spread over the stops after)
                auto at = [irange](float v) { return std::clamp(int(v + 0.5f), 0, irange); };   // (a gain under 0 or NaN: none here)
                if (R >= clipAt) ++clippedN[0];
                else ++rawN[at(fR)];
                if (std::max(G1, G2) >= clipAt) ++clippedN[1];
                else ++rawN[rawStride + at(fG1)], ++rawN[rawStride + at(fG2)];
                if (B >= clipAt) ++clippedN[2];
                else ++rawN[2 * rawStride + at(fB)];
            }
            if (wfHere) {
                rnd = rnd * 1664525u + 1013904223u;
                int col = s.axis == 0 ? cx * kCols / across : rowCol;
                if (s.reversed) col = kCols - 1 - col;
                ++colNp[size_t(col)];
                if (dev && parade) {
                    for (int c = 0; c < 3; ++c) bump(wf[(size_t(c) * kCols + col) * kLevels + devLevel(d[c])]);
                } else if (dev) {
                    bump(wf[size_t(col) * kLevels + devLevel(0.2126f * d[0] + 0.7152f * d[1] + 0.0722f * d[2])]);
                } else if (parade) {
                    const float G = (fG1 + fG2) * 0.5f, gG = (gG1 + gG2) * 0.5f;
                    bump(wf[(size_t(0) * kCols + col) * kLevels + (R >= clipAt ? kLevels - 1 : LevelOf((fR + part(rnd, 0) * gR) * perStep))]);
                    bump(wf[(size_t(1) * kCols + col) * kLevels + (std::max(G1, G2) >= clipAt ? kLevels - 1 : LevelOf((G + part(rnd, 1) * gG) * perStep))]);
                    bump(wf[(size_t(2) * kCols + col) * kLevels + (B >= clipAt ? kLevels - 1 : LevelOf((fB + part(rnd, 2) * gB) * perStep))]);
                } else {
                    bump(wf[size_t(col) * kLevels + (clipped ? kLevels - 1 : LevelOf(lum + part(rnd, 0) * lumStep))]);
                }
            }
            if (vs && cx < blocksW * kBlock) {
                float* a = &acc[size_t(cx / kBlock) * 4];
                a[0] += fR, a[1] += (fG1 + fG2) * 0.5f, a[2] += fB;
                if (clipped) a[3] = 1;
            }
        }
        // a row of blocks done: each block's mean (the clipped and the darkest, under 8 stops, out)
        if (vs && cy % kBlock == kBlock - 1) {
            constexpr float per = 1.0f / (kBlock * kBlock);
            for (int bx = 0; bx < blocksW; ++bx) {
                float* a = &acc[size_t(bx) * 4];
                const float cr = a[0] * per * inv, cg = a[1] * per * inv, cb = a[2] * per * inv;
                const bool skip = a[3] != 0 || lr * a[0] * per + 2 * lg * a[1] * per + lb * a[2] * per <= 1.0f / 256;
                a[0] = a[1] = a[2] = a[3] = 0;
                if (skip) continue;
                float sr = m[0] * cr + m[1] * cg + m[2] * cb;
                float sg = m[3] * cr + m[4] * cg + m[5] * cb;
                float sb = m[6] * cr + m[7] * cg + m[8] * cb;
                if (s.saturation != 1 || s.vibrance != 0) {   // (the look's, as the picture has it)
                    float k = s.saturation;
                    if (s.vibrance != 0) {
                        const float mx = std::max(sr, std::max(sg, sb)), mn = std::min(sr, std::min(sg, sb));
                        const float have = mx > 0 ? std::clamp((mx - mn) / mx, 0.0f, 1.0f) : 0;
                        k *= 1 + s.vibrance * (1 - have) * (1 - have);
                    }
                    const float y = 0.2126f * sr + 0.7152f * sg + 0.0722f * sb;
                    sr = std::max(0.0f, y + (sr - y) * k);
                    sg = std::max(0.0f, y + (sg - y) * k);
                    sb = std::max(0.0f, y + (sb - y) * k);
                }
                if (s.contrast != 1) {
                    const float mx = std::max(sr, std::max(sg, sb));
                    if (mx > 0) {
                        const float k = 0.18f * std::pow(mx / 0.18f, s.contrast) / mx;
                        sr *= k, sg *= k, sb *= k;
                    }
                }
                // (brought past white: all three down together, its hue and saturation kept, as a
                // picture's highlights roll off, not each channel clipped: that bends to yellow)
                const float top = std::max(sr, std::max(sg, sb));
                if (top > 1) sr /= top, sg /= top, sb /= top;
                float pr = curve(sr), pg = curve(sg), pb = curve(sb);
                if (!s.grade.neutral())
                    pr = float(s.grade.apply(0, pr)), pg = float(s.grade.apply(1, pg)), pb = float(s.grade.apply(2, pb));
                const float py = 0.2126f * pr + 0.7152f * pg + 0.0722f * pb;
                const float u = (pb - py) / 1.8556f, w = (pr - py) / 1.5748f;   // (Cb, Cr: each -0.5 .. 0.5)
                const int vx = std::clamp(int((u + 0.5f) * kVec), 0, kVec - 1);
                const int vy = std::clamp(int((0.5f - w) * kVec), 0, kVec - 1);
                bump(vs[size_t(vy) * kVec + vx]);
            }
        }
    }
    });
    // (the bands' counts added up)
    for (const Part& pt : parts) {
        for (size_t i = 0; i < pt.rawN.size(); ++i) band0RawN[i] += pt.rawN[i];
        for (size_t i = 0; i < pt.devH.size(); ++i) band0DevH[i] += pt.devH[i];
        for (size_t i = 0; i < pt.wf.size(); ++i) band0Wf[i] = uint16_t(std::min(65535u, uint32_t(band0Wf[i]) + pt.wf[i]));
        for (size_t i = 0; i < pt.vs.size(); ++i) band0Vs[i] = uint16_t(std::min(65535u, uint32_t(band0Vs[i]) + pt.vs[i]));
        for (size_t i = 0; i < pt.colN.size(); ++i) colN[i] += pt.colN[i];
        for (int c = 0; c < 3; ++c) clippedN[c] += pt.clipped[c];
    }
    // the waveform's columns evened: each as if it had the most cells (across 860 cells, 256
    // columns get 3 or 4: stripes)
    if (wf) {
        uint32_t most = 0;
        for (uint32_t n : colN) most = std::max(most, n);
        for (int p = 0; p < planes; ++p)
            for (int c = 0; c < kCols; ++c) {
                const uint32_t n = colN[size_t(c)];
                if (!n || n == most) continue;
                const float g = float(most) / float(n);
                uint16_t* col = wf + (size_t(p) * kCols + c) * kLevels;
                for (int l = 0; l < kLevels; ++l) col[l] = uint16_t(std::min(65535.0f, float(col[l]) * g + 0.5f));
            }
    }
    // the histogram: each raw value's count over the bins its span covers (a green's two a cell:
    // as one cell's worth), 16 to a value
    if (rawN) {
        for (int c = 0; c < 3; ++c) {
            uint32_t* h = out.histogram.data() + size_t(c) * kBins;
            const uint32_t* n = rawN + size_t(c) * rawStride;
            const float scale = c == 1 ? 8.0f : 16.0f;
            float bins[kBins] = {};
            for (int v = 0; v <= irange; ++v) {
                if (!n[v]) continue;
                const float lo = out.spanLo[size_t(v)], hi = out.spanHi[size_t(v)];
                const float amount = float(n[v]) * scale;
                if (hi - lo < 1e-6f) {
                    bins[std::min(kBins - 1, int(lo))] += amount;
                    continue;
                }
                for (int b = int(lo); b < kBins && float(b) < hi; ++b) {
                    const float share = std::min(hi, float(b + 1)) - std::max(lo, float(b));
                    if (share > 0) bins[b] += amount * share / (hi - lo);
                }
            }
            for (int b = 0; b < kBins; ++b) h[b] = uint32_t(bins[b] + 0.5f);
        }
    }
    out.cells = uint32_t(cw) * uint32_t(ch);
    std::copy(clippedN, clippedN + 3, out.clipped);
}

}  // namespace mlvcam::scope
