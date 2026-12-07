// SPDX-License-Identifier: GPL-2.0-or-later
#include "lj92/lj92_encoder.h"

#include <cstring>

namespace mlvrec::lj92 {
namespace {

constexpr int kRange = 2048;  // the lookup table: differences -2048 .. 2047

// The size category: the bits in |diff| (0 for 0), without a branch
inline int Ssss(int diff) {
    const unsigned a = unsigned(diff < 0 ? -diff : diff);
    return 31 - __builtin_clz(2 * a + 1);
}

inline uint64_t Bswap64(uint64_t x) { return __builtin_bswap64(x); }

}  // namespace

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
void Encoder::Diffs(const Image& im, int r, int16_t* d) const {
    const int w = im.width;
    const int base = 1 << (im.bits - 1);
    if (options_.layout == Layout::Camera) {
        // a Bayer row; predictor 1 per component (two values back); the first two from the
        // start value (row 0) or from above
        const uint16_t* cur = im.data + size_t(r) * im.stride;
        if (r == 0) {
            d[0] = int16_t(cur[0] - base);
            d[1] = int16_t(cur[1] - base);
        } else {
            const uint16_t* up = cur - im.stride;
            d[0] = int16_t(cur[0] - up[0]);
            d[1] = int16_t(cur[1] - up[1]);
        }
        for (int i = 2; i < w; ++i) d[i] = int16_t(cur[i] - cur[i - 2]);
        return;
    }
    // MlvApp: Bayer rows 2r and 2r + 1 one after the other; predictor 6 (the first row from the
    // left, the first value from above)
    const uint16_t* a = im.data + size_t(2 * r) * im.stride;
    const uint16_t* b = a + im.stride;
    if (r == 0) {
        d[0] = int16_t(a[0] - base);
        for (int i = 1; i < w; ++i) d[i] = int16_t(a[i] - a[i - 1]);
        d[w] = int16_t(b[0] - a[w - 1]);
        for (int i = 1; i < w; ++i) d[w + i] = int16_t(b[i] - b[i - 1]);
        return;
    }
    const uint16_t* ua = a - 2 * im.stride;
    const uint16_t* ub = ua + im.stride;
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
    e[w++] = uint8_t(im.bits);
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
        im.bits < 2 || im.bits > 16)
        return 0;
    const int x = camera ? im.width / 2 : im.width * 2, y = camera ? im.height : im.height / 2;
    if (x > 65535 || y > 65535) return 0;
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
    for (int r = 0; r < rows; ++r) {
        Diffs(im, r, d);
        if (onePass && (r & 3) == 0)
            for (int i = 0; i < perRow; ++i) {
                const int diff = d[i];
                ++hist[unsigned(diff + kRange) < 2u * kRange ? (table[diff + kRange] >> 8) & 0xFF : uint64_t(Ssss(diff))];
            }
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
    std::memcpy(hist_, hist, sizeof hist_);
    haveHist_ = true;
    return w;
}

}  // namespace mlvrec::lj92
