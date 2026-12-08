// SPDX-License-Identifier: GPL-2.0-or-later
#include "mlv/frame_encoder.h"

#include <algorithm>
#include <cstring>

namespace mlvcam {

FrameEncoder::FrameEncoder(const Writer& writer, bool reuseTable)
    : writer_(writer),
      lj92_(lj92::Encoder::Options{writer.info().lj92Camera ? lj92::Layout::Camera : lj92::Layout::MlvApp, reuseTable}) {}

size_t FrameEncoder::encode(const lj92::Image& im, uint8_t* out, size_t capacity) {
    const RecordingInfo& r = writer_.info();
    if (im.width != r.width || im.height != r.height || im.bits != r.bitsPerPixel || !im.data || im.stride < size_t(im.width))
        return 0;
    if (r.htj2k) return htj2k_.encode(im.data, im.stride, im.width, im.height, writer_.curve(), r.htj2kStep, out,
                                      std::min(capacity, writer_.maxFrameBytes()));
    if (r.lj92) {
        // never more than MLV-App reads a frame into
        if (r.lj92Curve.empty()) return lj92_.encode(im, out, std::min(capacity, writer_.maxFrameBytes()));
        lj92::Image lossy = im;   // (lossy: through the recording's curve)
        lossy.curve = r.lj92Curve.encode.data();
        lossy.curveBits = r.lj92Curve.bits;
        return lj92_.encode(lossy, out, std::min(capacity, writer_.maxFrameBytes()));
    }
    const size_t pixels = size_t(im.width) * im.height, bytes = packedBytes(pixels, im.bits);
    if (capacity < bytes) return 0;
    if (im.stride == size_t(im.width)) {
        packBits(im.data, pixels, im.bits, out);
    } else if ((size_t(im.width) * im.bits) % 16 == 0) {
        // each row ends on a word: packed row by row
        const size_t rowBytes = size_t(im.width) * im.bits / 8;
        for (int y = 0; y < im.height; ++y) packBits(im.data + size_t(y) * im.stride, size_t(im.width), im.bits, out + y * rowBytes);
    } else {
        gather_.resize(pixels);
        for (int y = 0; y < im.height; ++y)
            std::memcpy(gather_.data() + size_t(y) * im.width, im.data + size_t(y) * im.stride, size_t(im.width) * 2);
        packBits(gather_.data(), pixels, im.bits, out);
    }
    return bytes;
}

}  // namespace mlvcam
