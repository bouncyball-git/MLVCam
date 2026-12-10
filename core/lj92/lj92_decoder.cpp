// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "lj92/lj92_decoder.h"

#include <cstring>
#include <vector>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace mlvcam::lj92 {
namespace {

inline int Be16(const uint8_t* p) { return p[0] << 8 | p[1]; }

// The parts of a stream decode() needs
struct Stream {
    StreamInfo info;
    const uint8_t* counts = nullptr;   // the table: codes of each length 1 .. 16
    const uint8_t* values = nullptr;   // and their size categories, in code order
    size_t scan = 0;                   // where the coded data starts
};

// SOI, then only a Huffman table (one), the lossless frame header and the scan header; anything
// else (other segments, several tables, other predictors) is left to liblj92
bool Parse(const uint8_t* d, size_t size, Stream* s) {
    if (size < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    size_t pos = 2;
    bool table = false, frame = false;
    for (;;) {
        if (pos + 4 > size || d[pos] != 0xFF) return false;
        const int marker = d[pos + 1];
        const size_t len = size_t(Be16(d + pos + 2));
        const uint8_t* seg = d + pos + 4;   // after the length
        if (len < 2 || pos + 2 + len >= size) return false;
        const size_t n = len - 2;
        if (marker == 0xC4) {   // DHT
            if (table || n < 17) return false;
            int total = 0;
            for (int k = 1; k <= 16; ++k) total += seg[k];
            if (n != size_t(17 + total) || total == 0) return false;
            for (int k = 0; k < total; ++k)
                if (seg[17 + k] > 16) return false;
            s->counts = seg + 1;
            s->values = seg + 17;
            table = true;
        } else if (marker == 0xC3) {   // SOF3
            if (frame || n < 6) return false;
            StreamInfo& i = s->info;
            i.bits = seg[0];
            i.height = Be16(seg + 1);
            i.width = Be16(seg + 3);
            i.components = seg[5];
            if (n != size_t(6 + 3 * i.components) || i.bits < 2 || i.bits > 16 || i.width < 1 || i.height < 1 ||
                i.components < 1 || i.components > 4)
                return false;
            frame = true;
        } else if (marker == 0xDA) {   // SOS
            if (!table || !frame || n < 4) return false;
            const int ns = seg[0];
            if (n != size_t(4 + 2 * ns) || ns != s->info.components) return false;
            const int pred = seg[1 + 2 * ns];
            if (pred != 1 && !(pred == 6 && s->info.components == 1)) return false;
            s->info.predictor = pred;
            s->scan = pos + 2 + len;
            // (liblj92: a row of one value per component, or no table code, is corrupt)
            return s->info.width * s->info.components > s->info.components;
        } else {
            return false;
        }
        pos += 2 + len;
    }
}

// liblj92's table, built as it builds it: indexed by the next `bits` bits (the longest code's
// length), category << 8 | code length; 0 where no code starts (an incomplete table)
int FullTable(const Stream& s, std::vector<uint16_t>& lut) {
    int maxbits = 16;
    while (maxbits > 0 && !s.counts[maxbits - 1]) --maxbits;
    lut.assign(size_t(1) << maxbits, 0);
    size_t i = 0;
    int hv = 0;
    for (int len = 1; len <= maxbits; ++len)
        for (int c = 0; c < s.counts[len - 1]; ++c, ++hv)
            for (size_t r = 0; r < (size_t(1) << (maxbits - len)) && i < lut.size(); ++r)
                lut[i++] = uint16_t(s.values[hv] << 8 | len);
    return maxbits;
}

constexpr int kFast = 12;   // the multi-sample table's index bits

inline int Diff(int t, int v) {   // a category's value bits to the difference
    return t == 0 ? 0 : t == 16 ? 32768 : v < (1 << (t - 1)) ? v - (1 << t) + 1 : v;
}

// Per 12 bits: the whole samples in them (up to 3): the bits they use (bits 0-5: a shift by the
// entry itself is a shift by them), their count (6-7), their differences (16 bits each from bit
// 16). 0 samples: read from the full table.
void FastTable(const std::vector<uint16_t>& lut, int lutbits, uint64_t* fast) {
    for (int idx = 0; idx < (1 << kFast); ++idx) {
        int pos = 0, c = 0;
        uint64_t e = 0;
        while (c < 3 && pos < kFast) {
            const int rest = kFast - pos;
            const int w = (idx << pos) & ((1 << kFast) - 1);   // the bits left, from the top
            const int k = lutbits <= kFast ? w >> (kFast - lutbits) : w << (lutbits - kFast);
            const int len = lut[size_t(k)] & 0xFF, t = lut[size_t(k)] >> 8;
            const int extra = t == 0 || t == 16 ? 0 : t;
            if (len == 0 || len + extra > rest) break;   // (a code's first len bits decide it)
            const int v = (w >> (kFast - len - extra)) & ((1 << extra) - 1);
            e |= uint64_t(uint16_t(Diff(t, v))) << (16 + 16 * c);
            ++c;
            pos += len + extra;
        }
        fast[idx] = e | uint64_t(c) << 6 | uint64_t(pos);
    }
}

// The bits, as liblj92 reads them: a stuffed 0xFF (FF 00) is 0xFF; a marker or the end reads as
// zeros from there on. 8 bytes at once when none is 0xFF, else byte by byte. A lookup refills
// when fewer than 12 bits wait (all it uses): the fewer refills the fewer mispredicted branches;
// one every 4 lookups without the check was slower (its load then waits on the lookups).
struct Bits {
    const uint8_t* p;
    const uint8_t* end;
    uint64_t buf = 0;   // the bits waiting, from the top
    int n = 0;          // how many

    void bytes() {
        while (n < 32) {
            uint32_t byte = 0;
            if (p < end) {
                byte = *p;
                if (byte == 0xFF) {
                    if (p + 1 < end && p[1] == 0x00) p += 2;
                    else byte = 0;
                } else {
                    ++p;
                }
            }
            buf |= uint64_t(byte) << (56 - n);
            n += 8;
        }
    }
    void refill() {
        if (p + 8 <= end) {
            uint64_t w;
            std::memcpy(&w, p, 8);
            const uint64_t t = ~w;
            if (((t - 0x0101010101010101ull) & ~t & 0x8080808080808080ull) == 0) {
                buf |= __builtin_bswap64(w) >> n;
                p += (63 - n) >> 3;
                n |= 56;
                return;
            }
        }
        bytes();
    }
};

// One sample from the full table (a 16-bit code and 15 value bits at most: 32 bits waiting)
inline uint16_t SlowDiff(Bits& r, const uint16_t* lut, int lutbits) {
    if (r.n < 32) r.refill();
    const uint16_t f = lut[r.buf >> (64 - lutbits)];
    const int len = f & 0xFF, t = f >> 8;
    r.buf <<= len;
    r.n -= len;
    int v = 0;
    if (t != 0 && t != 16) {
        v = int(r.buf >> (64 - t));
        r.buf <<= t;
        r.n -= t;
    }
    return uint16_t(Diff(t, v));
}

// A row's differences into values, in place (`up`: the row above, null for the first)
void Predict(uint16_t* row, const uint16_t* up, int w, int comps, int pred, int base) {
    for (int c = 0; c < comps; ++c) row[c] = uint16_t((up ? up[c] : base) + row[c]);
    if (!up || pred == 1) {
        if (comps == 2) {   // (camera frames: the two running values kept in registers)
            int i = 2;
#if defined(__aarch64__)
            // 8 at a time: a running sum two lanes apart within the vector (shifted by 2, then
            // by 4), plus the last two values before it
            const uint16x8_t zero = vdupq_n_u16(0);
            uint16x8_t carry = vreinterpretq_u16_u32(vdupq_n_u32(uint32_t(row[0]) | uint32_t(row[1]) << 16));
            for (; i + 8 <= w; i += 8) {
                uint16x8_t v = vld1q_u16(row + i);
                v = vaddq_u16(v, vextq_u16(zero, v, 6));
                v = vaddq_u16(v, vextq_u16(zero, v, 4));
                v = vaddq_u16(v, carry);
                vst1q_u16(row + i, v);
                carry = vreinterpretq_u16_u32(vdupq_laneq_u32(vreinterpretq_u32_u16(v), 3));
            }
#endif
            uint16_t a = row[i - 2], b = row[i - 1];
            for (; i + 2 <= w; i += 2) {
                a = uint16_t(a + row[i]);
                b = uint16_t(b + row[i + 1]);
                row[i] = a;
                row[i + 1] = b;
            }
            if (i < w) row[i] = uint16_t(a + row[i]);
        } else if (comps == 1) {
            int i = 1;
#if defined(__aarch64__)
            const uint16x8_t zero = vdupq_n_u16(0);
            uint16x8_t carry = vdupq_n_u16(row[0]);
            for (; i + 8 <= w; i += 8) {
                uint16x8_t v = vld1q_u16(row + i);
                v = vaddq_u16(v, vextq_u16(zero, v, 7));
                v = vaddq_u16(v, vextq_u16(zero, v, 6));
                v = vaddq_u16(v, vextq_u16(zero, v, 4));
                v = vaddq_u16(v, carry);
                vst1q_u16(row + i, v);
                carry = vdupq_laneq_u16(v, 7);
            }
#endif
            for (; i < w; ++i) row[i] = uint16_t(row[i - 1] + row[i]);
        } else {
            for (int i = comps; i < w; ++i) row[i] = uint16_t(row[i - comps] + row[i]);
        }
        return;
    }
    // predictor 6 (1 component): above + (left - above left) / 2, as liblj92 works it out
    int left = row[0];
    for (int i = 1; i < w; ++i) {
        const int px = up[i] + ((left - up[i - 1]) >> 1);
        left = uint16_t(px + row[i]);
        row[i] = uint16_t(left);
    }
}

}  // namespace

bool streamInfo(const uint8_t* data, size_t size, StreamInfo* info) {
    Stream s;
    if (!data || !Parse(data, size, &s)) return false;
    if (info) *info = s.info;
    return true;
}

bool decode(const uint8_t* data, size_t size, uint16_t* out, size_t count) {
    Stream s;
    if (!data || !out || !Parse(data, size, &s)) return false;
    const int comps = s.info.components, w = s.info.width * comps, h = s.info.height;
    if (count != size_t(w) * size_t(h)) return false;
    std::vector<uint16_t> lut;
    const int lutbits = FullTable(s, lut);
    std::vector<uint64_t> fastTable(size_t(1) << kFast);
    const uint64_t* fast = fastTable.data();
    FastTable(lut, lutbits, fastTable.data());

    Bits r{data + s.scan, data + size};
    const int base = 1 << (s.info.bits - 1);
    uint16_t* o = out;
    uint16_t* const safe = count > 3 ? out + count - 3 : out;   // (each step stores 4 values)
    for (int y = 0; y < h; ++y) {
        uint16_t* const row = out + size_t(y) * size_t(w);
        uint16_t* const rowEnd = row + w;
        // the differences, up to the row's end (a step may put one or two of the next row's)
        uint16_t* const stop = rowEnd < safe ? rowEnd : safe;
        while (o < stop) {
            if (r.n < kFast) r.refill();
            const uint64_t e = fast[r.buf >> (64 - kFast)];
            const int c = int(e >> 6) & 3;
            if (c) [[likely]] {
                r.buf <<= (e & 63);
                r.n -= int(e & 15);
                const uint64_t diffs = e >> 16;
                std::memcpy(o, &diffs, 8);
                o += c;
            } else {
                *o++ = SlowDiff(r, lut.data(), lutbits);
            }
        }
        while (o < rowEnd) *o++ = SlowDiff(r, lut.data(), lutbits);   // (the frame's last values)
        Predict(row, y ? row - w : nullptr, w, comps, s.info.predictor, base);
    }
    return true;
}

}  // namespace mlvcam::lj92
