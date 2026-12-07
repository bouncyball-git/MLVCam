// MLV-App's HTJ2K raw frames (its "JPEG 2000" MLVs: MLVI video class flag 0x10, as MLVRaw Lab
// writes and reads them): the frame's values through MLV-App's log curve onto 12 bits (a CURV
// block of 4096 entries takes the codes back to raw values), its 2x2 cells' four planes (plane c:
// x = c & 1, y = c >> 1, half the frame each way) coded each as one HTJ2K codestream (irreversible,
// at a quantisation step: lossy); the frame data u32 version 1, each plane's u32 offset and u32 size
// (from the frame data's start, the first at 36), the codestreams. OpenJPH codes them.
//
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mlvrec::htj2k {

bool available();   // built with OpenJPH

// Quality: the quantisation step (MLVRaw Lab's presets)
enum class Quality { Low, Medium, High, VeryHigh };
float step(Quality q);
const char* name(Quality q);

// MLV-App's log curve (src/mlv/video_mlv.c), `black` to `top` (1 << the bit depth) onto 0..4095
uint16_t logEncode(uint16_t x, uint16_t black, uint16_t top);
uint16_t logDecode(uint16_t code, uint16_t black, uint16_t top);

// A recording's curve: every value's code (values from `white` on: a margin over white's own code,
// so the codec's error can't take a clipped value under white: MLVRaw Lab's 96) and the CURV
// block's 4096 entries (capped at the bit depth's top)
struct Curve {
    std::vector<uint16_t> encode;   // 65536
    std::vector<uint16_t> decode;   // 4096 (CURV)
};
Curve makeCurve(int black, int white, int bits);

constexpr size_t kHeaderBytes = 36;
constexpr int kClipMargin = 96;

// One per thread (its buffers). The frame (width x height, even; `stride` values a row) to `out`
// (`capacity` bytes). Returns the bytes written, 0 if they don't fit or the encoder failed (`error`).
class Encoder {
public:
    Encoder();
    ~Encoder();
    size_t encode(const uint16_t* image, size_t stride, int width, int height, const Curve& curve, float step, uint8_t* out,
                  size_t capacity, std::string* error = nullptr);

private:
    std::vector<uint16_t> plane_;
    std::vector<uint8_t> coded_[4];
};

// A frame's data back to its codes (`codes`: width x height, 12-bit; through Curve::decode for the
// raw values)
bool decode(const uint8_t* data, size_t size, int width, int height, std::vector<uint16_t>& codes, std::string* error = nullptr);

}  // namespace mlvrec::htj2k
