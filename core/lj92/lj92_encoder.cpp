// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "lj92/lj92_encoder.h"

#include <algorithm>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#define MLVCAM_LJ92_NEON 1
#endif

namespace mlvcam::lj92 {
namespace {

constexpr int kRange = 2048;  // the lookup table: differences -2048 .. 2047

// The size category: the bits in |diff| (0 for 0), without a branch
inline int Ssss(int diff) {
    const unsigned a = unsigned(diff < 0 ? -diff : diff);
    return 31 - __builtin_clz(2 * a + 1);
}

inline uint64_t Bswap64(uint64_t x) { return __builtin_bswap64(x); }

// The chunked coder's tables: each category's code (its low and high bytes) and code length,
// 32 entries (17 used) for NEON's table lookups
struct ChunkTables {
    alignas(16) uint8_t codeLo[32], codeHi[32], length[32];
    // NEON's: per category (0-15), the code shifted past the value bits (low bytes, then high
    // bytes at 16), and the bits in all when 16 or fewer, else 128 (category 16: always 128)
    alignas(16) uint8_t shifted[32], fits[32];
};

// Chunks of four samples (`n` of `d`, n a multiple of 8): each sample's bits (its code, then its
// value's low bits: a negative one as diff - 1), merged first to last (the first at the top), and
// their length; over 64, `bits` undefined (the caller puts those four one by one).
void ChunksPlain(const int16_t* d, int n, const ChunkTables& t, uint64_t* bits, uint32_t* lens) {
    for (int q = 0; q < n / 4; ++q) {
        uint64_t b[4];
        int l[4];
        for (int k = 0; k < 4; ++k) {
            const int diff = d[4 * q + k], s = Ssss(diff), e = s & 15;
            const uint32_t value = uint32_t(diff + (diff >> 15)) & ((1u << e) - 1);
            const uint32_t code = uint32_t(t.codeLo[s]) | uint32_t(t.codeHi[s]) << 8;
            b[k] = uint64_t(code << e | value);
            l[k] = t.length[s] + e;
        }
        const uint64_t p0 = b[0] << l[1] | b[1], p1 = b[2] << l[3] | b[3];
        const int lp0 = l[0] + l[1], lp1 = l[2] + l[3];
        bits[q] = lp0 + lp1 <= 64 ? p0 << lp1 | p1 : 0;
        lens[q] = uint32_t(lp0 + lp1);
    }
}

#ifdef MLVCAM_LJ92_NEON
// The same, eight samples at a time: each sample's category from its leading zeros, its code
// (shifted) and length by table lookup, the sample built in its 16-bit lane, then pairs merged in
// 32-bit lanes and fours in 64-bit ones. A sample over 16 bits (rare) has length 128: its four's
// is then over 64 and the caller puts it sample by sample (no branch here).
void ChunksNeon(const int16_t* d, int n, const ChunkTables& t, uint64_t* bits, uint32_t* lens) {
    const uint8x16x2_t shifted = vld1q_u8_x2(t.shifted), fits = vld1q_u8_x2(t.fits);
    const uint16x8_t sixteen = vdupq_n_u16(16), ones = vdupq_n_u16(0xFFFF), hiIndex = vdupq_n_u16(0x1000), noHi = vdupq_n_u16(0xFF00);
    const uint32x4_t low16 = vdupq_n_u32(0xFFFF);
    const uint64x2_t low32 = vdupq_n_u64(0xFFFFFFFFull);
    for (int i = 0; i < n; i += 8) {
        const int16x8_t dv = vld1q_s16(d + i);
        const uint16x8_t z = vclzq_u16(vreinterpretq_u16_s16(vabsq_s16(dv)));   // (-32768: 0, category 16)
        const uint16x8_t s = vsubq_u16(sixteen, z);
        // lane bytes (s, s + 16): the code's low and high bytes; (s, out of range): the length
        const uint16x8_t code = vreinterpretq_u16_u8(vqtbl2q_u8(shifted, vreinterpretq_u8_u16(vmlaq_n_u16(hiIndex, s, 0x0101))));
        const uint16x8_t len = vreinterpretq_u16_u8(vqtbl2q_u8(fits, vreinterpretq_u8_u16(vorrq_u16(s, noHi))));
        // the value's low s bits (a negative one as diff - 1)
        const uint16x8_t mask = vshlq_u16(ones, vnegq_s16(vreinterpretq_s16_u16(z)));
        const uint16x8_t val = vandq_u16(vreinterpretq_u16_s16(vsraq_n_s16(dv, dv, 15)), mask);
        const uint32x4_t b = vreinterpretq_u32_u16(vorrq_u16(code, val));
        // pairs: the first (low half) shifted by the second's length (high half), plus the second
        const uint32x4_t lOdd = vshrq_n_u32(vreinterpretq_u32_u16(len), 16);
        const uint64x2_t p = vreinterpretq_u64_u32(vsraq_n_u32(vshlq_u32(vandq_u32(b, low16), vreinterpretq_s32_u32(lOdd)), b, 16));
        const uint32x4_t pl = vpaddlq_u16(len);
        // fours: the same in 64-bit lanes
        const uint64x2_t plOdd = vshrq_n_u64(vreinterpretq_u64_u32(pl), 32);
        vst1q_u64(bits + i / 4, vsraq_n_u64(vshlq_u64(vandq_u64(p, low32), vreinterpretq_s64_u64(plOdd)), p, 32));
        vst1_u32(lens + i / 4, vmovn_u64(vpaddlq_u32(pl)));
    }
}
#endif

// One sample's bits and length (bits << 8 | length), from the table: the chunked coder's rare cases
[[gnu::noinline]] uint64_t SampleBits(const ChunkTables& t, int diff) {
    const int s = Ssss(diff), e = s & 15;
    const uint32_t value = uint32_t(diff + (diff >> 15)) & ((1u << e) - 1);
    const uint32_t code = uint32_t(t.codeLo[s]) | uint32_t(t.codeHi[s]) << 8;
    return uint64_t(code << e | value) << 8 | uint64_t(t.length[s] + e);
}

// A row's fours (and the samples after them, from `tail`) as bytes at `p`, unstuffed: the bits
// waiting kept at the top of `top` (`n` of them, fewer than 8), 8 bytes stored each step (the whole
// ones kept). Two fours in one step when they add up to 56 bits or less. Returns the end.
uint8_t* WriteRow(const uint64_t* qb, const uint32_t* ql, int nq, const int16_t* d, int tail, int count,
                  const ChunkTables& t, uint64_t& topRef, int& nRef, uint8_t* p) {
    uint64_t top = topRef;
    int n = nRef;
    auto put = [&](uint64_t b, int len) __attribute__((always_inline)) {   // 1 <= len <= 56
        top |= b << (64 - n - len);
        n += len;
        const uint64_t be = Bswap64(top);
        std::memcpy(p, &be, 8);
        p += n >> 3;
        top <<= n & ~7;
        n &= 7;
    };
    auto four = [&](int q) __attribute__((always_inline)) {
        const int len = int(ql[q]);
        if (len <= 56) {
            put(qb[q], len);
        } else if (len <= 64) {
            put(qb[q] >> 32, len - 32);
            put(qb[q] & 0xFFFFFFFFull, 32);
        } else {
            for (int k = 0; k < 4; ++k) {
                const uint64_t e = SampleBits(t, d[4 * q + k]);
                put(e >> 8, int(e & 0xFF));
            }
        }
    };
    for (int q = 0; q + 2 <= nq; q += 2) {
        const int l0 = int(ql[q]), l1 = int(ql[q + 1]);
        if (l0 + l1 <= 56) [[likely]] {
            put(qb[q] << l1 | qb[q + 1], l0 + l1);
        } else {
            four(q);
            four(q + 1);
        }
    }
    if (nq & 1) four(nq - 1);
    for (int i = tail; i < count; ++i) {
        const uint64_t e = SampleBits(t, d[i]);
        put(e >> 8, int(e & 0xFF));
    }
    topRef = top;
    nRef = n;
    return p;
}

// `len` bytes to `out`, each 0xFF followed by a 0x00; `out` has room for 2 * len + 8. Returns the
// bytes written.
size_t Stuff(const uint8_t* src, size_t len, uint8_t* out) {
    uint8_t* o = out;
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t x;
        std::memcpy(&x, src + i, 8);
        const uint64_t y = ~x;   // a 0xFF in x: a zero byte in y
        std::memcpy(o, &x, 8);
        if (((y - 0x0101010101010101ull) & ~y & 0x8080808080808080ull) == 0) [[likely]] {
            o += 8;
        } else {
            for (int k = 0; k < 8; ++k) {
                *o++ = src[i + k];
                if (src[i + k] == 0xFF) *o++ = 0x00;
            }
        }
    }
    for (; i < len; ++i) {
        *o++ = src[i];
        if (src[i] == 0xFF) *o++ = 0x00;
    }
    return size_t(o - out);
}

// A row's size categories counted (every 4th row, one pass: the next frame's table), four counts
// apart (a category repeating then doesn't wait on its own count)
void CountRow(const int16_t* d, int count, const uint64_t* table, uint32_t (*h)[17]) {
    auto cat = [&](int diff) { return unsigned(diff + kRange) < 2u * kRange ? int(table[diff + kRange] >> 8) & 0xFF : Ssss(diff); };
    int i = 0;
    for (; i + 4 <= count; i += 4) {
        ++h[0][cat(d[i])];
        ++h[1][cat(d[i + 1])];
        ++h[2][cat(d[i + 2])];
        ++h[3][cat(d[i + 3])];
    }
    for (; i < count; ++i) ++h[0][cat(d[i])];
}

}  // namespace

bool Encoder::neon() {
#ifdef MLVCAM_LJ92_NEON
    return true;
#else
    return false;
#endif
}

Encoder::Encoder(const Options& options) : options_(options) {}

void Encoder::BuildTable(const uint64_t* freqIn, Table* t) {
    // JPEG's optimal table (T.81 Annex K.2, K.3; libjpeg's jpeg_gen_optimal_table): symbol 17
    // takes the all-ones code, so no code is all ones
    uint64_t freq[18];
    std::memcpy(freq, freqIn, 17 * sizeof(uint64_t));
    freq[17] = 1;
    int codesize[18] = {}, others[18];
    for (int& o : others) o = -1;
    for (;;) {
        int c1 = -1, c2 = -1;
        uint64_t v = ~0ull;
        for (int i = 0; i < 18; ++i)
            if (freq[i] && freq[i] <= v) {
                v = freq[i];
                c1 = i;
            }
        v = ~0ull;
        for (int i = 0; i < 18; ++i)
            if (freq[i] && freq[i] <= v && i != c1) {
                v = freq[i];
                c2 = i;
            }
        if (c2 < 0) break;
        freq[c1] += freq[c2];
        freq[c2] = 0;
        ++codesize[c1];
        while (others[c1] >= 0) {
            c1 = others[c1];
            ++codesize[c1];
        }
        others[c1] = c2;
        ++codesize[c2];
        while (others[c2] >= 0) {
            c2 = others[c2];
            ++codesize[c2];
        }
    }
    int bits[33] = {};
    for (int i = 0; i < 18; ++i)
        if (codesize[i]) ++bits[codesize[i]];
    // no code longer than 16 bits
    for (int i = 32; i > 16; --i) {
        while (bits[i] > 0) {
            int j = i - 2;
            while (bits[j] == 0) --j;
            bits[i] -= 2;
            bits[i - 1] += 1;
            bits[j + 1] += 2;
            bits[j] -= 1;
        }
    }
    // symbol 17's code out
    int i = 16;
    while (bits[i] == 0) --i;
    bits[i] -= 1;

    *t = Table{};
    for (int len = 1; len <= 16; ++len) t->bits[len] = uint8_t(bits[len]);
    for (int len = 1; len <= 32; ++len)
        for (int s = 0; s < 17; ++s)
            if (codesize[s] == len) t->values[t->count++] = uint8_t(s);
    uint32_t code = 0;
    int k = 0;
    for (int len = 1; len <= 16; ++len) {
        for (int n = 0; n < t->bits[len]; ++n) {
            const int s = t->values[k++];
            t->code[s] = code++;
            t->length[s] = uint8_t(len);
        }
        code <<= 1;
    }
}

// The differences of JPEG row `r`, in the stream's sample order
const uint16_t* Encoder::Row(const Image& im, int y) const {
    const uint16_t* src = im.data + size_t(y) * im.stride;
    if (!im.curve) return src;
    const int slot = y & 3;
    uint16_t* m = mapped_.data() + size_t(slot) * im.width;
    if (mappedRow_[slot] != y) {
        const unsigned top = (1u << im.bits) - 1;
        const uint16_t* c = im.curve;
        int x = 0;
        // (four loads at a time, kept scalar: NEON has no gather, and clang's emulation of one is slower)
#if defined(__clang__)
#pragma clang loop vectorize(disable) interleave(disable)
#endif
        for (; x + 4 <= im.width; x += 4) {
            const uint16_t a = c[std::min<unsigned>(src[x], top)], b = c[std::min<unsigned>(src[x + 1], top)];
            const uint16_t e = c[std::min<unsigned>(src[x + 2], top)], f = c[std::min<unsigned>(src[x + 3], top)];
            m[x] = a, m[x + 1] = b, m[x + 2] = e, m[x + 3] = f;
        }
        for (; x < im.width; ++x) m[x] = c[std::min<unsigned>(src[x], top)];
        mappedRow_[slot] = y;
    }
    return m;
}

void Encoder::Diffs(const Image& im, int r, int16_t* d) const {
    const int w = im.width;
    const int base = 1 << ((im.curve ? im.curveBits : im.bits) - 1);
    if (options_.layout == Layout::Camera) {
        // a Bayer row; predictor 1 per component (two values back); the first two from the
        // start value (row 0) or from above
        const uint16_t* cur = Row(im, r);
        if (r == 0) {
            d[0] = int16_t(cur[0] - base);
            d[1] = int16_t(cur[1] - base);
        } else {
            const uint16_t* up = Row(im, r - 1);
            d[0] = int16_t(cur[0] - up[0]);
            d[1] = int16_t(cur[1] - up[1]);
        }
        for (int i = 2; i < w; ++i) d[i] = int16_t(cur[i] - cur[i - 2]);
        return;
    }
    // MlvApp: Bayer rows 2r and 2r + 1 one after the other; predictor 6 (the first row from the
    // left, the first value from above)
    const uint16_t* a = Row(im, 2 * r);
    const uint16_t* b = Row(im, 2 * r + 1);
    if (r == 0) {
        d[0] = int16_t(a[0] - base);
        for (int i = 1; i < w; ++i) d[i] = int16_t(a[i] - a[i - 1]);
        d[w] = int16_t(b[0] - a[w - 1]);
        for (int i = 1; i < w; ++i) d[w + i] = int16_t(b[i] - b[i - 1]);
        return;
    }
    const uint16_t* ua = Row(im, 2 * r - 2);
    const uint16_t* ub = Row(im, 2 * r - 1);
    d[0] = int16_t(a[0] - ua[0]);
    for (int i = 1; i < w; ++i) d[i] = int16_t(a[i] - (ua[i] + ((a[i - 1] - ua[i - 1]) >> 1)));
    d[w] = int16_t(b[0] - (ub[0] + ((a[w - 1] - ua[w - 1]) >> 1)));
    for (int i = 1; i < w; ++i) d[w + i] = int16_t(b[i] - (ub[i] + ((b[i - 1] - ub[i - 1]) >> 1)));
}

size_t Encoder::Header(const Image& im, uint8_t* e) const {
    const bool camera = options_.layout == Layout::Camera;
    const int x = camera ? im.width / 2 : im.width * 2, y = camera ? im.height : im.height / 2;
    const int nf = camera ? 2 : 1;
    size_t w = 0;
    e[w++] = 0xFF;
    e[w++] = 0xD8;  // SOI
    e[w++] = 0xFF;
    e[w++] = 0xC4;  // DHT
    const int lh = 2 + 1 + 16 + table_.count;
    e[w++] = uint8_t(lh >> 8);
    e[w++] = uint8_t(lh);
    e[w++] = 0;  // class 0 (DC, as lossless uses), table 0
    for (int len = 1; len <= 16; ++len) e[w++] = table_.bits[len];
    for (int k = 0; k < table_.count; ++k) e[w++] = table_.values[k];
    e[w++] = 0xFF;
    e[w++] = 0xC3;  // SOF3: lossless, Huffman
    const int lf = 8 + 3 * nf;
    e[w++] = uint8_t(lf >> 8);
    e[w++] = uint8_t(lf);
    e[w++] = uint8_t(im.curve ? im.curveBits : im.bits);
    e[w++] = uint8_t(y >> 8);
    e[w++] = uint8_t(y);
    e[w++] = uint8_t(x >> 8);
    e[w++] = uint8_t(x);
    e[w++] = uint8_t(nf);
    for (int c = 0; c < nf; ++c) {
        e[w++] = uint8_t(c);  // id
        e[w++] = 0x11;        // sampling
        e[w++] = 0;
    }
    e[w++] = 0xFF;
    e[w++] = 0xDA;  // SOS
    const int ls = 6 + 2 * nf;
    e[w++] = uint8_t(ls >> 8);
    e[w++] = uint8_t(ls);
    e[w++] = uint8_t(nf);
    for (int c = 0; c < nf; ++c) {
        e[w++] = uint8_t(c);  // id
        e[w++] = 0;           // table 0
    }
    e[w++] = camera ? 1 : 6;  // predictor
    e[w++] = 0;
    e[w++] = 0;  // point transform 0
    return w;
}

size_t Encoder::encode(const Image& im, uint8_t* out, size_t capacity) {
    const bool camera = options_.layout == Layout::Camera;
    if (!im.data || im.width < 2 || im.height < 2 || (im.width & 1) || (im.height & 1) || im.stride < size_t(im.width) ||
        im.bits < 2 || im.bits > 16 || (im.curve && (im.curveBits < 2 || im.curveBits > 16)))
        return 0;
    if (im.curve) {   // (the rows through the curve: a new frame)
        if (mapped_.size() < size_t(4) * im.width) mapped_.resize(size_t(4) * im.width);
        for (int& r : mappedRow_) r = -1;
    }
    const int x = camera ? im.width / 2 : im.width * 2, y = camera ? im.height : im.height / 2;
    // (a row of one sample a component: no decoder takes it, liblj92 calls it corrupt)
    if (x > 65535 || y > 65535 || x < 2) return 0;
    const int rows = y, perRow = camera ? im.width : im.width * 2;
    if (diffs_.size() < size_t(perRow)) diffs_.resize(size_t(perRow));
    int16_t* d = diffs_.data();

    // The table: from this frame (a first pass) or from the last one
    uint64_t freq[17];
    const bool onePass = options_.reuseTable && haveHist_;
    if (onePass) {
        for (int s = 0; s < 17; ++s) freq[s] = uint64_t(hist_[s]) + 1;  // every category has a code
    } else {
        uint8_t cat[2 * kRange];
        for (int k = 0; k < 2 * kRange; ++k) cat[k] = uint8_t(Ssss(k - kRange));
        uint64_t h[4][17] = {};
        for (int r = 0; r < rows; ++r) {
            Diffs(im, r, d);
            int i = 0;
            auto c = [&](int v) { return unsigned(v + kRange) < 2u * kRange ? cat[v + kRange] : Ssss(v); };
            for (; i + 4 <= perRow; i += 4) {
                ++h[0][c(d[i])];
                ++h[1][c(d[i + 1])];
                ++h[2][c(d[i + 2])];
                ++h[3][c(d[i + 3])];
            }
            for (; i < perRow; ++i) ++h[0][c(d[i])];
        }
        for (int s = 0; s < 17; ++s) freq[s] = h[0][s] + h[1][s] + h[2][s] + h[3][s];
    }
    BuildTable(freq, &table_);

    if (capacity < 256) return 0;
    size_t w = Header(im, out);

    // per difference: the bits (code, then the value's low bits; a negative value as diff - 1),
    // its category, their count
    if (lookup_.empty()) lookup_.resize(2 * kRange);
    auto entry = [&](int diff) -> uint64_t {
        const int s = Ssss(diff), e = s < 16 ? s : 0;
        const uint64_t value = uint64_t(uint32_t(diff - (diff < 0))) & ((1u << e) - 1);
        const uint64_t bits = (uint64_t(table_.code[s]) << e) | value;
        return bits << 16 | uint64_t(s) << 8 | uint64_t(table_.length[s] + e);
    };
    for (int k = 0; k < 2 * kRange; ++k) lookup_[k] = entry(k - kRange);
    const uint64_t* table = lookup_.data();

    // The statistics for the next frame's table (one pass): two passes have this frame's; one pass
    // counts every 4th row as it writes (enough for a table, and a count on every sample would wait
    // on the last one whenever the category repeats)
    // Groups of four if a sample takes 7 bits or less on average (by the table's statistics), else
    // pairs: the test on a group's size then mostly goes the same way
    uint64_t total = 0, weighted = 0;
    for (int c = 0; c < 17; ++c) {
        total += freq[c];
        weighted += freq[c] * (table_.length[c] + (c < 16 ? c : 0));
    }
    const bool quads = weighted <= total * 7;

    uint32_t hist[17] = {};
    if (!onePass)
        for (int s = 0; s < 17; ++s) hist[s] = uint32_t(freq[s] > 0xFFFFFFFFull ? 0xFFFFFFFFull : freq[s]);
    uint64_t acc = 0;  // the bits waiting, at its bottom (fewer than 32 between samples)
    int nbits = 0;
    const size_t limit = capacity - 16;  // room for an 8-byte store, or 7 bytes all stuffed
    uint32_t counts[4][17] = {};
    auto countRow = [&](int r) {
        if (onePass && (r & 3) == 0) CountRow(d, perRow, table, counts);
    };

    using C = Options::Coder;
    const bool chunked = options_.coder == C::Chunked || options_.coder == C::ChunkedPlain || (options_.coder == C::Auto && neon());
    if (chunked) {
        // Four samples merged at a time (NEON: eight at once), apart from the bits waiting; then a
        // row's bits written without stuffing (no branch: the waiting bits at the top of a 64-bit
        // word, 8 bytes stored each time, the whole ones kept), into a row buffer; then copied out
        // with a 0x00 after each 0xFF
        ChunkTables ct{};
        for (int c = 0; c < 17; ++c) {
            ct.codeLo[c] = uint8_t(table_.code[c]);
            ct.codeHi[c] = uint8_t(table_.code[c] >> 8);
            ct.length[c] = table_.length[c];
            const int e = c & 15, all = table_.length[c] + e;
            const uint32_t sh = table_.code[c] << e;
            if (c < 16) {
                ct.shifted[c] = uint8_t(sh);
                ct.shifted[16 + c] = uint8_t(sh >> 8);
            }
            ct.fits[c] = uint8_t(c < 16 && all <= 16 ? all : 128);
        }
        const int n8 = perRow & ~7;
        if (chunkBits_.size() < size_t(n8 / 4 + 1)) chunkBits_.resize(size_t(n8 / 4 + 1)), chunkLens_.resize(size_t(n8 / 4 + 1));
        if (rowBytes_.size() < size_t(perRow) * 4 + 32) rowBytes_.resize(size_t(perRow) * 4 + 32);
        uint64_t* qb = chunkBits_.data();
        uint32_t* ql = chunkLens_.data();
        uint64_t top = 0;   // the bits waiting, at the top (fewer than 8 between steps)
        int n = 0;
        for (int r = 0; r < rows; ++r) {
            Diffs(im, r, d);
            countRow(r);
#ifdef MLVCAM_LJ92_NEON
            if (options_.coder != C::ChunkedPlain) ChunksNeon(d, n8, ct, qb, ql);
            else
#endif
                ChunksPlain(d, n8, ct, qb, ql);
            uint8_t* const row = rowBytes_.data();
            const size_t len = size_t(WriteRow(qb, ql, n8 / 4, d, n8, perRow, ct, top, n, row) - row);
            // out, stuffed
            if (w + 2 * len + 16 <= capacity) [[likely]] {
                w += Stuff(row, len, out + w);
            } else {   // (near the end of the buffer: byte by byte)
                for (size_t k = 0; k < len; ++k) {
                    if (w + 2 > capacity) return 0;
                    out[w++] = row[k];
                    if (row[k] == 0xFF) out[w++] = 0x00;
                }
            }
        }
        acc = n ? top >> (64 - n) : 0;   // (the end below: bits at the bottom)
        nbits = n;
    } else {
        for (int r = 0; r < rows; ++r) {
            Diffs(im, r, d);
            countRow(r);
            // Samples two at a time: when both codes are 16 bits or less (nearly always) they go in
            // together, one shift of the accumulator and one check for whole bytes for the pair
            auto lookup = [&](int diff) {
                return unsigned(diff + kRange) < 2u * kRange ? table[diff + kRange] : entry(diff);
            };
            auto flush = [&]() -> bool {
                if (nbits < 32) return true;
                if (w >= limit) return false;
                const int n = nbits >> 3;                     // whole bytes: 4 .. 7
                const uint64_t top = acc << (64 - nbits);      // them first, from the top
                const uint64_t mask = ~0ull << (64 - 8 * n);   // their bytes
                // a 0xFF among them? (~top has a zero byte there; the others set to 0x01)
                const uint64_t t = (~top & mask) | (0x0101010101010101ull & ~mask);
                if (((t - 0x0101010101010101ull) & ~t & 0x8080808080808080ull) == 0) {
                    const uint64_t be = Bswap64(top);
                    std::memcpy(out + w, &be, 8);  // (the bytes after the n are written over later)
                    w += size_t(n);
                } else {
                    for (int k = 0; k < n; ++k) {
                        const uint8_t byte = uint8_t(top >> (56 - 8 * k));
                        out[w++] = byte;
                        if (byte == 0xFF) out[w++] = 0x00;
                    }
                }
                nbits -= 8 * n;
                return true;
            };
            auto put = [&](uint64_t e) -> bool {  // one sample: at most 31 bits on fewer than 32
                const int len = int(e & 0xFF);
                acc = (acc << len) | (e >> 16);
                nbits += len;
                return flush();
            };
            // two samples whose codes add up to 32 bits or less: one shift into the accumulator
            auto pair = [&](uint64_t e1, uint64_t e2) -> bool {
                const int l1 = int(e1 & 0xFF), l2 = int(e2 & 0xFF);
                if (l1 + l2 > 32) return put(e1) && put(e2);
                acc = (acc << (l1 + l2)) | ((e1 >> 16) << l2) | (e2 >> 16);
                nbits += l1 + l2;
                return flush();
            };
            int i = 0;
            if (quads) {
                // four at a time when they add up to 32 bits or less: their bits put together apart
                // from the accumulator, then one shift into it
                for (; i + 4 <= perRow; i += 4) {
                    const uint64_t e1 = lookup(d[i]), e2 = lookup(d[i + 1]), e3 = lookup(d[i + 2]), e4 = lookup(d[i + 3]);
                    const int l1 = int(e1 & 0xFF), l2 = int(e2 & 0xFF), l3 = int(e3 & 0xFF), l4 = int(e4 & 0xFF);
                    const int l34 = l3 + l4, l234 = l2 + l34, all = l1 + l234;
                    if (all <= 32) {
                        acc = (acc << all) | ((e1 >> 16) << l234) | ((e2 >> 16) << l34) | ((e3 >> 16) << l4) | (e4 >> 16);
                        nbits += all;
                        if (!flush()) return 0;
                    } else if (!pair(e1, e2) || !pair(e3, e4)) {
                        return 0;
                    }
                }
            }
            for (; i + 2 <= perRow; i += 2)
                if (!pair(lookup(d[i]), lookup(d[i + 1]))) return 0;
            for (; i < perRow; ++i)
                if (!put(lookup(d[i]))) return 0;
        }
    }
    // the last bits: whole bytes, then one padded with zeros (as liblj92); then EOI
    while (nbits > 0) {
        if (w + 4 > capacity) return 0;
        const uint8_t byte = nbits >= 8 ? uint8_t(acc >> (nbits - 8)) : uint8_t(acc << (8 - nbits));
        out[w++] = byte;
        if (byte == 0xFF) out[w++] = 0x00;
        nbits = nbits >= 8 ? nbits - 8 : 0;
    }
    if (w + 2 > capacity) return 0;
    out[w++] = 0xFF;
    out[w++] = 0xD9;
    for (int c = 0; c < 17; ++c) hist[c] += counts[0][c] + counts[1][c] + counts[2][c] + counts[3][c];
    std::memcpy(hist_, hist, sizeof hist_);
    haveHist_ = true;
    return w;
}

}  // namespace mlvcam::lj92
