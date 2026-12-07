// SPDX-License-Identifier: GPL-2.0-or-later
#include "htj2k/htj2k.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef MLVREC_HTJ2K
#include <ojph_codestream.h>
#include <ojph_file.h>
#include <ojph_mem.h>
#include <ojph_params.h>
#include <exception>
#endif

namespace mlvrec::htj2k {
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

#ifdef MLVREC_HTJ2K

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

bool decode(const uint8_t* data, size_t size, int width, int height, std::vector<uint16_t>& codes, std::string* error) {
    auto fail = [&](const std::string& e) {
        if (error) *error = "HTJ2K: " + e;
        return false;
    };
    if (size < kHeaderBytes || Get32(data) != 1) return fail("not a version 1 frame");
    const int hw = width / 2, hh = height / 2;
    codes.assign(size_t(width) * height, 0);
    for (int c = 0; c < 4; ++c) {
        const uint32_t off = Get32(data + 4 + c * 8), len = Get32(data + 8 + c * 8);
        if (uint64_t(off) + len > size) return fail("a plane past the frame's end");
        try {
            ojph::mem_infile in;
            in.open(data + off, len);
            ojph::codestream cs;
            cs.read_headers(&in);
            ojph::param_siz siz = cs.access_siz();
            if (int(siz.get_recon_width(0)) != hw || int(siz.get_recon_height(0)) != hh) return fail("a plane of the wrong size");
            cs.set_planar(false);
            cs.create();
            const int xo = c & 1, yo = c >> 1;
            for (int y = 0; y < hh; ++y) {
                ojph::ui32 comp = 0;
                ojph::line_buf* line = cs.pull(comp);
                uint16_t* dst = codes.data() + size_t(y * 2 + yo) * width + xo;
                for (int x = 0; x < hw; ++x) dst[x * 2] = uint16_t(std::clamp<ojph::si32>(line->i32[x], 0, kMaxCode));
            }
            cs.close();
        } catch (const std::exception& e) {
            return fail(e.what());
        }
    }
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

}  // namespace mlvrec::htj2k
