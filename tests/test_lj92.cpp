// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The LJ92 encoder's tests: every stream decoded by liblj92 as MLV-App runs it (the original
// decoder) and as MLVRaw Lab runs it (the fast one), and by our decoder, value for value, in both
// layouts, one pass and two, on noise, flat, extreme, cropped and photo-like frames; and never a
// byte past the buffer it's given. Our decoder also against liblj92 on damaged streams.
#include "bayer_synth.h"
#include "lj92.h"
#include "lj92/lj92_curve.h"
#include "lj92/lj92_decoder.h"
#include "lj92/lj92_encoder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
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

// Decodes with liblj92 (fast or the original), as a w x h raster
static bool Decode(const uint8_t* data, size_t size, int w, int h, bool fast, std::vector<uint16_t>& out) {
    lj92_fast = fast ? 1 : 0;
    std::vector<uint8_t> copy(data, data + size);  // (lj92_open writes into its data)
    ::lj92 dec = nullptr;
    int jw = 0, jh = 0, jbits = 0, comps = 0;
    if (lj92_open(&dec, copy.data(), int(copy.size()), &jw, &jh, &jbits, &comps) != LJ92_ERROR_NONE) return false;
    bool ok = size_t(jw) * jh * comps == size_t(w) * h;
    out.assign(size_t(w) * h, 0);
    if (ok) ok = lj92_decode(dec, out.data(), jw * jh * comps, 0, nullptr, 0) == LJ92_ERROR_NONE;
    lj92_close(dec);
    lj92_fast = 1;
    return ok;
}

static const char* Name(mlvcam::lj92::Layout l) { return l == mlvcam::lj92::Layout::Camera ? "camera" : "mlvapp"; }

// Encodes, checks the guard bytes and both decoders; returns the stream's size (0: failed)
static size_t RoundTrip(mlvcam::lj92::Encoder& enc, const mlvcam::lj92::Image& im, const std::string& what) {
    const size_t cap = mlvcam::lj92::Encoder::worstCase(size_t(im.width) * im.height);
    std::vector<uint8_t> buf(cap + 64, 0xA5);
    const size_t n = enc.encode(im, buf.data(), cap);
    if (!n) {
        std::fprintf(stderr, "%s: encode failed\n", what.c_str());
        ++failures;
        return 0;
    }
    for (size_t i = cap; i < buf.size(); ++i)
        if (buf[i] != 0xA5) {
            std::fprintf(stderr, "%s: wrote past its buffer\n", what.c_str());
            ++failures;
            break;
        }
    for (int which = 0; which < 3; ++which) {   // liblj92's original decoder, its fast one, ours
        const bool fast = which == 1;
        const char* name = which == 0 ? "original" : which == 1 ? "fast" : "our";
        std::vector<uint16_t> back(size_t(im.width) * im.height);
        if (which == 2 ? !mlvcam::lj92::decode(buf.data(), n, back.data(), back.size())
                       : !Decode(buf.data(), n, im.width, im.height, fast, back)) {
            std::fprintf(stderr, "%s: %s decoder failed\n", what.c_str(), name);
            ++failures;
            continue;
        }
        size_t bad = 0;
        for (int y = 0; y < im.height; ++y)
            for (int x = 0; x < im.width; ++x)
                if (back[size_t(y) * im.width + x] != im.data[size_t(y) * im.stride + x]) ++bad;
        if (bad) {
            std::fprintf(stderr, "%s: %s decoder: %zu values differ\n", what.c_str(), name, bad);
            ++failures;
        }
    }
    return n;
}

int main() {
    std::mt19937 rng(7);
    const mlvcam::lj92::Layout layouts[] = {mlvcam::lj92::Layout::MlvApp, mlvcam::lj92::Layout::Camera};

    for (mlvcam::lj92::Layout layout : layouts) {
        for (bool reuse : {false, true}) {
            mlvcam::lj92::Encoder::Options opt;
            opt.layout = layout;
            opt.reuseTable = reuse;
            const std::string tag = std::string(Name(layout)) + (reuse ? " 1-pass" : " 2-pass");

            // noise at every depth, odd-ish sizes
            for (int bits : {10, 12, 14, 16}) {
                mlvcam::lj92::Encoder enc(opt);
                for (int f = 0; f < 3; ++f) {  // (1-pass: the 2nd and 3rd frames use the 1st's table)
                    const int w = 66, h = 34;
                    std::vector<uint16_t> v(size_t(w) * h);
                    for (auto& x : v) x = uint16_t(rng() & ((1u << bits) - 1));
                    RoundTrip(enc, {v.data(), w, h, size_t(w), bits}, tag + " noise " + std::to_string(bits));
                }
            }
            // flat (one category), then extremes: differences past the table and the 16-bit wrap
            {
                mlvcam::lj92::Encoder enc(opt);
                std::vector<uint16_t> v(64 * 16, 512);
                RoundTrip(enc, {v.data(), 64, 16, 64, 10}, tag + " flat");
                for (size_t i = 0; i < v.size(); ++i) v[i] = (i / 3) & 1 ? 65535 : 0;
                v[5] = 32768;
                RoundTrip(enc, {v.data(), 64, 16, 64, 16}, tag + " extremes");
            }
            // a crop out of a wider buffer, from an odd row (as an RGGB start on a GRBG sensor)
            {
                mlvcam::lj92::Encoder enc(opt);
                const int bw = 100, bh = 50;
                std::vector<uint16_t> big(size_t(bw) * bh);
                for (auto& x : big) x = uint16_t(rng() & 1023);
                RoundTrip(enc, {big.data() + bw + 1, 96, 46, size_t(bw), 10}, tag + " crop");
            }
            // photo-like, a few frames (10 bits: the encoder's groups of four; 12 and 14: its pairs)
            for (int bits : {10, 12, 14}) {
                mlvcam::lj92::Encoder enc(opt);
                BayerSynth p;
                p.width = 640;
                p.height = 480;
                p.bits = bits;
                p.black = 64 << (bits - 10);
                for (int f = 0; f < 3; ++f) {
                    auto v = makeBayer(p, f);
                    const size_t n = RoundTrip(enc, {v.data(), p.width, p.height, size_t(p.width), bits},
                                               tag + " photo " + std::to_string(bits) + " " + std::to_string(f));
                    if (f == 2)
                        std::printf("%-15s photo-like %d-bit: %.2f bits/pixel\n", tag.c_str(), bits, 8.0 * n / v.size());
                }
            }
        }
    }

    // The coders write the same streams: scalar, chunked (NEON on arm64), chunked in plain C++;
    // every depth, both layouts, one and two passes, rows not a multiple of 8, the extremes (fours
    // over 64 bits, category 16), crops, photo-like frames
    {
        using Coder = mlvcam::lj92::Encoder::Options::Coder;
        std::printf("coders compared: scalar, chunked (%s), chunked plain\n", mlvcam::lj92::Encoder::neon() ? "NEON" : "plain");
        int compared = 0;
        for (mlvcam::lj92::Layout layout : layouts)
            for (bool reuse : {false, true}) {
                auto make = [&](Coder c) { return mlvcam::lj92::Encoder(mlvcam::lj92::Encoder::Options{layout, reuse, c}); };
                mlvcam::lj92::Encoder es = make(Coder::Scalar), ec = make(Coder::Chunked), ep = make(Coder::ChunkedPlain);
                auto same = [&](const mlvcam::lj92::Image& im, const std::string& what) {
                    const size_t cap = mlvcam::lj92::Encoder::worstCase(size_t(im.width) * im.height);
                    std::vector<uint8_t> a(cap), b(cap), c(cap);
                    const size_t na = es.encode(im, a.data(), cap), nb = ec.encode(im, b.data(), cap), nc = ep.encode(im, c.data(), cap);
                    const bool ok = na > 0 && na == nb && na == nc && std::memcmp(a.data(), b.data(), na) == 0 &&
                                    std::memcmp(a.data(), c.data(), na) == 0;
                    if (!ok) std::fprintf(stderr, "coders differ: %s %s: %zu %zu %zu bytes\n", Name(layout), what.c_str(), na, nb, nc);
                    CHECK(ok);
                    ++compared;
                };
                for (int bits : {2, 8, 10, 12, 14, 15, 16})
                    for (int w : {2, 6, 8, 66, 130}) {
                        std::vector<uint16_t> v(size_t(w) * 12);
                        if (layout == mlvcam::lj92::Layout::Camera && w == 2) {   // (a sample a row: refused, every coder)
                            std::vector<uint8_t> out(mlvcam::lj92::Encoder::worstCase(v.size()));
                            CHECK(es.encode({v.data(), w, 12, size_t(w), bits}, out.data(), out.size()) == 0);
                            CHECK(ec.encode({v.data(), w, 12, size_t(w), bits}, out.data(), out.size()) == 0);
                            CHECK(ep.encode({v.data(), w, 12, size_t(w), bits}, out.data(), out.size()) == 0);
                            continue;
                        }
                        for (int f = 0; f < 3; ++f) {   // (the tables of one frame used by the next: one pass)
                            for (auto& x : v) x = uint16_t(rng() & ((1u << bits) - 1));
                            same({v.data(), w, 12, size_t(w), bits}, "noise " + std::to_string(bits) + " w" + std::to_string(w));
                        }
                    }
                {
                    std::vector<uint16_t> v(64 * 16);
                    for (size_t i = 0; i < v.size(); ++i) v[i] = (i / 3) & 1 ? 65535 : 0;
                    v[5] = 32768;
                    v[77] = 32767;
                    same({v.data(), 64, 16, 64, 16}, "extremes");
                    for (size_t i = 0; i < v.size(); ++i) v[i] = uint16_t(i % 7 == 0 ? 16383 : (i * 2654435761u) >> 18 & 0x3FFF);
                    same({v.data(), 64, 16, 64, 14}, "spikes 14");
                    std::fill(v.begin(), v.end(), 512);
                    same({v.data(), 64, 16, 64, 10}, "flat");
                }
                {
                    const int bw = 100, bh = 50;
                    std::vector<uint16_t> big(size_t(bw) * bh);
                    for (auto& x : big) x = uint16_t(rng() & 1023);
                    same({big.data() + bw + 1, 96, 46, size_t(bw), 10}, "crop");
                }
                for (int bits : {10, 12, 14}) {
                    BayerSynth p;
                    p.width = 648;   // (not a multiple of 16: a tail)
                    p.height = 96;
                    p.bits = bits;
                    p.black = 64 << (bits - 10);
                    for (int f = 0; f < 3; ++f) {
                        auto v = makeBayer(p, f);
                        same({v.data(), p.width, p.height, size_t(p.width), bits}, "photo " + std::to_string(bits));
                    }
                }
            }
        std::printf("coders compared: %d frames, the same\n", compared);
    }

    // Our decoder on damaged streams: where it decodes one, liblj92's values (its fast decoder),
    // nothing written past the frame. Bytes changed in the data and the headers, cut short, a
    // marker in the data; every 4th stream from liblj92's own encoder (predictor 6 there too)
    {
        std::mt19937 mrng(11);
        int handled = 0, declined = 0, theirsHandled = 0;
        for (int k = 0; k < 600; ++k) {
            const bool camera = k % 2 == 0;
            const int bits = 2 + int(mrng() % 15), w = 2 * (1 + int(mrng() % 40)), h = 2 * (2 + int(mrng() % 12));
            BayerSynth p;
            p.width = w < 8 ? 8 : w;
            p.height = h < 8 ? 8 : h;
            std::vector<uint16_t> v(size_t(w) * h);
            if (k % 3 == 0)
                for (auto& x : v) x = uint16_t(mrng() & ((1u << bits) - 1));
            else
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) v[size_t(y) * w + x] = uint16_t(((x * 37 + y * 11) % 97 + (mrng() & 7)) & ((1u << bits) - 1));
            std::vector<uint8_t> stream;
            if (k % 4 == 3) {   // liblj92's encoder: its own layout (1 component)
                uint8_t* theirs = nullptr;
                int len = 0;
                if (lj92_encode(v.data(), w, h, bits, w * h, 0, nullptr, 0, &theirs, &len) != LJ92_ERROR_NONE) continue;
                stream.assign(theirs, theirs + len);
                free(theirs);
            } else {
                mlvcam::lj92::Encoder enc(mlvcam::lj92::Encoder::Options{camera ? mlvcam::lj92::Layout::Camera : mlvcam::lj92::Layout::MlvApp});
                stream.resize(mlvcam::lj92::Encoder::worstCase(v.size()));
                stream.resize(enc.encode({v.data(), w, h, size_t(w), bits}, stream.data(), stream.size()));
            }
            // the damage
            const size_t hdr = 64;   // (about the headers' size: the damage mostly after them)
            switch (stream.size() < 2 * hdr ? 0 : k % 6) {
                case 0: break;   // none
                case 1: for (int f = 0; f < 4; ++f) stream[hdr + mrng() % (stream.size() - hdr)] ^= uint8_t(1u << (mrng() % 8)); break;
                case 2: stream.resize(hdr + mrng() % (stream.size() - hdr)); break;
                case 3: stream[mrng() % hdr] ^= uint8_t(1u << (mrng() % 8)); break;
                case 4: { const size_t at = hdr + mrng() % (stream.size() - hdr - 1); stream[at] = 0xFF; stream[at + 1] = uint8_t(0xD0 + mrng() % 8); } break;
                case 5: for (int f = 0; f < 16; ++f) stream[hdr + mrng() % (stream.size() - hdr)] = 0xFF; break;
            }
            mlvcam::lj92::StreamInfo info;
            if (!mlvcam::lj92::streamInfo(stream.data(), stream.size(), &info)) {
                ++declined;
                continue;
            }
            const size_t count = size_t(info.width) * info.components * info.height;
            std::vector<uint16_t> ours(count + 8, 0xBEEF), theirs;
            const bool ok = mlvcam::lj92::decode(stream.data(), stream.size(), ours.data(), count);
            const bool theirsOk = Decode(stream.data(), stream.size(), info.width * info.components, info.height, true, theirs);
            bool same = ok && theirsOk && std::memcmp(ours.data(), theirs.data(), count * 2) == 0;
            for (size_t i = count; i < ours.size(); ++i) same &= ours[i] == 0xBEEF;
            if (!same) std::fprintf(stderr, "damaged stream %d: ours %d, liblj92's %d, differ\n", k, ok, theirsOk);
            CHECK(same);
            ++handled;
            theirsHandled += k % 4 == 3;
        }
        std::printf("damaged streams: %d decoded the same as liblj92 (%d from its encoder), %d left to it\n", handled,
                    theirsHandled, declined);
        CHECK(handled > 300 && theirsHandled > 80);
    }

    // Lossy: the noise curve (rising; black exact; from white on white; each value back within
    // half its step; the codes within the bits it says), and frames through it: liblj92 and our
    // decoder give back each value's code, the frames smaller than lossless
    {
        struct Case { int black, white, bits; double scale; } cases[] = {{64, 1023, 10, 1}, {256, 4092, 12, 0.25}, {0, 1023, 10, 1}};
        for (const Case& k : cases)
            for (double step : {0.5, 1.0}) {
                double noise[8];
                for (int p = 0; p < 4; ++p) noise[2 * p] = 3e-4 * k.scale * (1 + 0.1 * p), noise[2 * p + 1] = 2e-6 * k.scale;
                const mlvcam::lj92::Curve c = mlvcam::lj92::noiseCurve(k.black, k.white, k.bits, noise, step);
                const int top = (1 << k.bits) - 1;
                bool ok = !c.empty() && int(c.encode.size()) == top + 1 && c.decode.size() == (size_t(1) << c.bits);
                double worst = 0;   // the error over the noise
                for (int x = 0; ok && x <= top; ++x) {
                    const int code = c.encode[size_t(x)], back = c.decode[size_t(code)];
                    ok &= code < (1 << c.bits) && (x == 0 || code >= c.encode[size_t(x) - 1]);
                    if (x == k.black) ok &= back == k.black;
                    if (x >= k.white) ok &= back == k.white;
                    if (x < k.white) {
                        const double range = k.white - k.black, d = std::max(0, x - k.black);
                        const double sigma = range * std::sqrt(3e-4 * k.scale * d / range + 2e-6 * k.scale);
                        ok &= std::abs(back - x) <= std::max(0.5, step * sigma / 2) + 0.5;
                        worst = std::max(worst, std::abs(back - x) / std::max(1.0, sigma));
                    }
                }
                std::printf("noise curve %d bits, black %d, step %.1f: %d bits of codes, error at most %.2f of the noise\n", k.bits,
                            k.black, step, c.bits, worst);
                CHECK(ok);
                // frames through it, both layouts
                for (mlvcam::lj92::Layout layout : layouts) {
                    BayerSynth p;
                    p.width = 640, p.height = 480, p.bits = k.bits, p.black = k.black;
                    auto v = makeBayer(p, 3);
                    mlvcam::lj92::Encoder lossless(mlvcam::lj92::Encoder::Options{layout, false}), lossy(mlvcam::lj92::Encoder::Options{layout, false});
                    std::vector<uint8_t> a(mlvcam::lj92::Encoder::worstCase(v.size())), b(a.size());
                    mlvcam::lj92::Image im{v.data(), p.width, p.height, size_t(p.width), k.bits};
                    const size_t na = lossless.encode(im, a.data(), a.size());
                    im.curve = c.encode.data();
                    im.curveBits = c.bits;
                    const size_t nb = lossy.encode(im, b.data(), b.size());
                    std::vector<uint16_t> theirs, ours(v.size());
                    const bool decoded = Decode(b.data(), nb, p.width, p.height, true, theirs) &&
                                         mlvcam::lj92::decode(b.data(), nb, ours.data(), ours.size());
                    bool codes = decoded;
                    for (size_t i = 0; codes && i < v.size(); ++i) codes = theirs[i] == c.encode[v[i]] && ours[i] == theirs[i];
                    CHECK(nb > 0 && nb < na && codes);
                }
            }
    }

    // A buffer too small: 0, and nothing past it
    {
        mlvcam::lj92::Encoder enc;
        std::vector<uint16_t> v(64 * 64);
        for (auto& x : v) x = uint16_t(rng() & 1023);
        for (size_t cap : {size_t(0), size_t(100), size_t(300), size_t(4000)}) {
            std::vector<uint8_t> buf(cap + 64, 0xA5);
            CHECK(enc.encode({v.data(), 64, 64, 64, 10}, buf.data(), cap) == 0);
            bool clean = true;
            for (size_t i = cap; i < buf.size(); ++i) clean &= buf[i] == 0xA5;
            CHECK(clean);
        }
    }
    // Invalid images
    {
        mlvcam::lj92::Encoder enc;
        std::vector<uint16_t> v(16, 0);
        std::vector<uint8_t> buf(4096);
        CHECK(enc.encode({v.data(), 3, 4, 3, 10}, buf.data(), buf.size()) == 0);   // odd width
        CHECK(enc.encode({v.data(), 4, 4, 2, 10}, buf.data(), buf.size()) == 0);   // stride < width
        CHECK(enc.encode({v.data(), 4, 4, 4, 17}, buf.data(), buf.size()) == 0);   // precision
        CHECK(enc.encode({nullptr, 4, 4, 4, 10}, buf.data(), buf.size()) == 0);
    }
    // The same stream as liblj92's own encoder for its layout? (the tables may differ: theirs is
    // built in floats; the sizes should be close)
    {
        BayerSynth p;
        p.width = 640;
        p.height = 480;
        auto v = makeBayer(p);
        mlvcam::lj92::Encoder enc;
        std::vector<uint8_t> buf(mlvcam::lj92::Encoder::worstCase(v.size()));
        const size_t ours = enc.encode({v.data(), p.width, p.height, size_t(p.width), 10}, buf.data(), buf.size());
        uint8_t* theirs = nullptr;
        int theirsLen = 0;
        CHECK(lj92_encode(v.data(), p.width * 2, p.height / 2, 10, p.width * 2 * (p.height / 2), 0, nullptr, 0, &theirs,
                          &theirsLen) == LJ92_ERROR_NONE);
        std::printf("liblj92's encoder: %d bytes, ours: %zu (%+.3f%%)\n", theirsLen, ours,
                    100.0 * (double(ours) - theirsLen) / theirsLen);
        CHECK(ours <= size_t(theirsLen) * 1001 / 1000);
        free(theirs);
    }

    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
