// SPDX-License-Identifier: GPL-2.0-or-later
#include "htj2k/htj2k.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef MLVCAM_HTJ2K
#include <ojph_codestream.h>
#include <ojph_file.h>
#include <ojph_mem.h>
#include <ojph_params.h>
#include <exception>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#endif

namespace mlvcam::htj2k {
namespace {

constexpr double kLogThresh = 0.0061;
constexpr double kLogStops = 9.72;
constexpr uint16_t kMaxCode = 4095;

uint32_t Get32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

// Decompositions the plane has room for (5 as MLV-App's, fewer for a small one)
int Levels(int w, int h) {
    int n = 0;
    while (n < 5 && (std::min(w, h) >> (n + 1)) >= 4) ++n;
    return n;
}

}  // namespace

float step(Quality q) {
    switch (q) {
        case Quality::Low: return 0.010f;
        case Quality::Medium: return 0.0065f;
        case Quality::High: return 0.0045f;
        case Quality::VeryHigh: return 0.0032f;
    }
    return 0.0045f;
}

const char* name(Quality q) {
    switch (q) {
        case Quality::Low: return "low";
        case Quality::Medium: return "medium";
        case Quality::High: return "high";
        case Quality::VeryHigh: return "very high";
    }
    return "?";
}

uint16_t logEncode(uint16_t x, uint16_t black, uint16_t top) {
    double v;
    if (x <= black) v = 0.0;
    else if (x >= top) v = 1.0;
    else v = double(x - black) / double(top - black);
    double e;
    if (v < kLogThresh) {
        const double yThresh = (std::log2(kLogThresh) - 1.0) / kLogStops + 1.0;
        const double slope = 1.0 / (kLogThresh * kLogStops * std::log(2.0));
        e = slope * (v - kLogThresh) + yThresh;
    } else {
        e = (std::log2(v) - 1.0) / kLogStops + 1.0;
    }
    const double r = e * kMaxCode + 0.5;
    return uint16_t(std::clamp(r, 0.0, double(kMaxCode)));
}

uint16_t logDecode(uint16_t code, uint16_t black, uint16_t top) {
    const double yThresh = (std::log2(kLogThresh) - 1.0) / kLogStops + 1.0;
    const double slope = 1.0 / (kLogThresh * kLogStops * std::log(2.0));
    const double v = double(std::min(code, kMaxCode)) / kMaxCode;
    const double d = v >= yThresh ? std::pow(2.0, (v - 1.0) * kLogStops + 1.0) : kLogThresh + (v - yThresh) / slope;
    const double r = d * double(top - black) + double(black) + 0.5;
    return uint16_t(std::clamp(r, 0.0, 65535.0));
}

Curve makeCurve(int black, int white, int bits) {
    Curve c;
    const uint16_t bl = uint16_t(std::clamp(black, 0, 65535));
    const uint32_t top = 1u << std::clamp(bits, 1, 16);
    const uint16_t t = uint16_t(std::min<uint32_t>(top, 65535));
    c.encode.resize(65536);
    for (uint32_t i = 0; i < 65536; ++i) c.encode[i] = logEncode(uint16_t(i), bl, t);
    const uint32_t clipped = uint32_t(std::clamp(white > 0 ? white : int(top - 1), 1, 65535));
    const uint16_t to = uint16_t(std::min<int>(kMaxCode, c.encode[clipped] + kClipMargin));
    for (uint32_t i = clipped; i < 65536; ++i) c.encode[i] = std::max(c.encode[i], to);
    c.decode.resize(4096);
    for (uint32_t i = 0; i < 4096; ++i) c.decode[i] = std::min<uint16_t>(logDecode(uint16_t(i), bl, t), uint16_t(top - 1));
    return c;
}

Encoder::Encoder() = default;
Encoder::~Encoder() = default;

#ifdef MLVCAM_HTJ2K

bool available() { return true; }

size_t Encoder::encode(const uint16_t* image, size_t stride, int width, int height, const Curve& curve, float q, uint8_t* out,
                       size_t capacity, std::string* error) {
    if (width < 2 || height < 2 || (width & 1) || (height & 1) || curve.encode.size() != 65536) {
        if (error) *error = "HTJ2K: bad frame";
        return 0;
    }
    const int hw = width / 2, hh = height / 2;
    plane_.resize(size_t(hw) * hh);
    const uint16_t* lut = curve.encode.data();
    size_t total = kHeaderBytes;
    for (int c = 0; c < 4; ++c) {
        const int xo = c & 1, yo = c >> 1;
        ojph::mem_outfile file;
        try {
            ojph::codestream cs;
            ojph::param_siz siz = cs.access_siz();
            siz.set_image_extent(ojph::point(ojph::ui32(hw), ojph::ui32(hh)));
            siz.set_num_components(1);
            siz.set_component(0, ojph::point(1, 1), 12, false);
            siz.set_image_offset(ojph::point(0, 0));
            siz.set_tile_size(ojph::size(0, 0));
            siz.set_tile_offset(ojph::point(0, 0));
            ojph::param_cod cod = cs.access_cod();
            cod.set_num_decomposition(ojph::ui32(Levels(hw, hh)));
            cod.set_block_dims(64, 64);
            cod.set_progression_order("RPCL");
            cod.set_color_transform(false);
            cod.set_reversible(false);
            cs.access_qcd().set_irrev_quant(q);
            cs.set_planar(false);
            file.open();
            cs.write_headers(&file);
            ojph::ui32 next = 0;
            ojph::line_buf* line = cs.exchange(nullptr, next);
            for (int y = 0; y < hh; ++y) {
                const uint16_t* src = image + size_t(y * 2 + yo) * stride + xo;
                ojph::si32* dst = line->i32;
                for (int x = 0; x < hw; ++x) dst[x] = lut[src[x * 2]];
                line = cs.exchange(line, next);
            }
            cs.flush();
            cs.close();
        } catch (const std::exception& e) {
            if (error) *error = std::string("HTJ2K: ") + e.what();
            return 0;
        }
        coded_[c].assign(file.get_data(), file.get_data() + file.get_used_size());
        total += coded_[c].size();
    }
    if (total > capacity) {
        if (error) *error = "HTJ2K: the frame is larger than its room";
        return 0;
    }
    uint32_t head[9] = {1};
    uint32_t at = uint32_t(kHeaderBytes);
    for (int c = 0; c < 4; ++c) {
        head[1 + c * 2] = at;
        head[2 + c * 2] = uint32_t(coded_[c].size());
        std::memcpy(out + at, coded_[c].data(), coded_[c].size());
        at += uint32_t(coded_[c].size());
    }
    std::memcpy(out, head, kHeaderBytes);
    return total;
}

namespace {

// Two planes' lines (their values clamped to 0 .. 4095) interleaved into a frame row
void Interleave(const ojph::si32* a, const ojph::si32* b, int n, uint16_t* dst) {
    int x = 0;
#if defined(__aarch64__)
    const uint16x8_t top = vdupq_n_u16(kMaxCode);
    for (; x + 8 <= n; x += 8) {
        // (a saturating narrow: negatives to 0; then the top)
        const uint16x8_t va = vminq_u16(vcombine_u16(vqmovun_s32(vld1q_s32(a + x)), vqmovun_s32(vld1q_s32(a + x + 4))), top);
        const uint16x8_t vb = vminq_u16(vcombine_u16(vqmovun_s32(vld1q_s32(b + x)), vqmovun_s32(vld1q_s32(b + x + 4))), top);
        const uint16x8x2_t pair = {{va, vb}};
        vst2q_u16(dst + 2 * x, pair);
    }
#endif
    for (; x < n; ++x) {
        dst[2 * x] = uint16_t(std::clamp<ojph::si32>(a[x], 0, kMaxCode));
        dst[2 * x + 1] = uint16_t(std::clamp<ojph::si32>(b[x], 0, kMaxCode));
    }
}

}  // namespace

bool decode(const uint8_t* data, size_t size, int width, int height, std::vector<uint16_t>& codes, std::string* error) {
    auto fail = [&](const std::string& e) {
        if (error) *error = "HTJ2K: " + e;
        return false;
    };
    if (size < kHeaderBytes || Get32(data) != 1) return fail("not a version 1 frame");
    const int hw = width / 2, hh = height / 2;
    codes.resize(size_t(width) * height);   // (every value written below)
    try {
        // The four planes decoded together, a line of each at a time: each frame row written once,
        // whole (R G R G ... from planes 0 and 1, G B G B ... from 2 and 3)
        ojph::mem_infile in[4];
        ojph::codestream cs[4];
        for (int c = 0; c < 4; ++c) {
            const uint32_t off = Get32(data + 4 + c * 8), len = Get32(data + 8 + c * 8);
            if (uint64_t(off) + len > size) return fail("a plane past the frame's end");
            in[c].open(data + off, len);
            cs[c].read_headers(&in[c]);
            ojph::param_siz siz = cs[c].access_siz();
            if (int(siz.get_recon_width(0)) != hw || int(siz.get_recon_height(0)) != hh) return fail("a plane of the wrong size");
            cs[c].set_planar(false);
            cs[c].create();
        }
        if (width & 1) std::fill(codes.begin(), codes.end(), 0);   // (an odd width: its last column 0, as before)
        for (int y = 0; y < hh; ++y) {
            ojph::line_buf* line[4];
            for (int c = 0; c < 4; ++c) {
                ojph::ui32 comp = 0;
                line[c] = cs[c].pull(comp);
            }
            for (int r = 0; r < 2; ++r)
                Interleave(line[2 * r]->i32, line[2 * r + 1]->i32, hw, codes.data() + size_t(y * 2 + r) * width);
        }
        for (auto& c : cs) c.close();
    } catch (const std::exception& e) {
        return fail(e.what());
    }
    if (height & 1) std::fill_n(codes.data() + size_t(height - 1) * width, width, 0);   // (no plane holds it)
    return true;
}

#else

bool available() { return false; }
size_t Encoder::encode(const uint16_t*, size_t, int, int, const Curve&, float, uint8_t*, size_t, std::string* error) {
    if (error) *error = "HTJ2K isn't in this build";
    return 0;
}
bool decode(const uint8_t*, size_t, int, int, std::vector<uint16_t>&, std::string* error) {
    if (error) *error = "HTJ2K isn't in this build";
    return false;
}

#endif

}  // namespace mlvcam::htj2k
