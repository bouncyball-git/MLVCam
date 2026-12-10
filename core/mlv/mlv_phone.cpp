// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "mlv/mlv_phone.h"

#include "mlv/mlv_blocks.h"

#include <cstring>

namespace mlvcam {
namespace {

struct Out {
    std::vector<uint8_t>& v;
    void raw(const void* p, size_t n) {
        const uint8_t* b = static_cast<const uint8_t*>(p);
        v.insert(v.end(), b, b + n);
    }
    // (little-endian hosts only: mlv_blocks.h checks)
    template <typename T>
    void put(T x) { raw(&x, sizeof x); }
    void rationals(const Rational* r, int n) {
        for (int i = 0; i < n; ++i) {
            put<int32_t>(r[i].num);
            put<int32_t>(r[i].den);
        }
    }
    void string(const std::string& s) {
        const size_t n = s.size() > 0xFFFF ? 0xFFFF : s.size();
        put<uint16_t>(uint16_t(n));
        raw(s.data(), n);
    }
};

struct In {
    const uint8_t* p;
    size_t left;
    bool ok = true;
    void raw(void* dst, size_t n) {
        if (!ok || left < n) {
            ok = false;
            std::memset(dst, 0, n);
            return;
        }
        std::memcpy(dst, p, n);
        p += n;
        left -= n;
    }
    template <typename T>
    T get() {
        T x;
        raw(&x, sizeof x);
        return x;
    }
    void rationals(Rational* r, int n) {
        for (int i = 0; i < n; ++i) {
            r[i].num = get<int32_t>();
            r[i].den = get<int32_t>();
        }
    }
    std::string string() {
        const uint16_t n = get<uint16_t>();
        if (!ok || left < n) {
            ok = false;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(p), n);
        p += n;
        left -= n;
        return s;
    }
};

size_t PadTo8(size_t n) { return (n + 7) & ~size_t(7); }

}  // namespace

PhoneCamera::PhoneCamera() {
    for (int i = 0; i < 9; ++i) {
        calibration1[i] = calibration2[i] = Rational{i % 4 == 0 ? 1 : 0, 1};
        colorMatrix1[i] = colorMatrix2[i] = forward1[i] = forward2[i] = Rational{0, 1};
    }
}

void encodeBody(const PhoneCamera& c, std::vector<uint8_t>& v) {
    Out o{v};
    o.put<uint32_t>(c.flags);
    o.put<uint16_t>(c.illuminant1);
    o.put<uint16_t>(c.illuminant2);
    o.rationals(c.colorMatrix1, 9);
    o.rationals(c.colorMatrix2, 9);
    o.rationals(c.calibration1, 9);
    o.rationals(c.calibration2, 9);
    o.rationals(c.forward1, 9);
    o.rationals(c.forward2, 9);
    o.put<uint32_t>(c.sensorCfa);
    o.put<uint32_t>(c.storedCfa);
    for (int32_t x : c.activeArray) o.put<int32_t>(x);
    for (int32_t x : c.recordedArea) o.put<int32_t>(x);
    o.put<uint8_t>(c.binX);
    o.put<uint8_t>(c.binY);
    o.put<uint16_t>(c.sensorOrientation);
    o.put<uint8_t>(c.lensFacing);
    o.put<uint8_t>(0);
    o.put<uint16_t>(c.whiteLevel);
    o.put<float>(c.focalLength);
    o.put<float>(c.aperture);
    o.put<float>(c.sensorSize[0]);
    o.put<float>(c.sensorSize[1]);
    o.string(c.manufacturer);
    o.string(c.model);
    o.string(c.cameraId);
    o.string(c.software);
}

void encodeBody(const PhoneFrame& f, std::vector<uint8_t>& v) {
    Out o{v};
    uint32_t flags = f.flags;
    const bool shading = (flags & PhoneFrame::kShading) && !(flags & PhoneFrame::kShadingSameAsPrevious) &&
                         f.mapWidth && f.mapHeight && f.shading.size() == size_t(f.mapWidth) * f.mapHeight * 4;
    if (!shading) flags &= ~uint32_t(PhoneFrame::kShading);
    o.put<uint32_t>(f.frameNumber);
    o.put<uint32_t>(flags);
    o.put<int64_t>(f.sensorTimestamp);
    o.put<int64_t>(f.exposureTime);
    o.put<int64_t>(f.frameDuration);
    o.put<int32_t>(f.iso);
    o.put<float>(f.focusDistance);
    o.put<float>(f.focalLength);
    o.put<float>(f.aperture);
    o.rationals(f.asShotNeutral, 3);
    for (float b : f.black) o.put<float>(b);
    o.put<float>(f.white);
    o.put<uint16_t>(f.orientation);
    o.put<uint16_t>(0);
    if (flags & PhoneFrame::kNoise) {
        for (double n : f.noise) o.put<double>(n);
    }
    if (shading) {
        o.put<uint16_t>(f.mapWidth);
        o.put<uint16_t>(f.mapHeight);
        o.raw(f.shading.data(), f.shading.size() * sizeof(float));
    }
}

void appendRecordBlock(MetaForm form, const char tag[4], uint16_t version, const std::vector<uint8_t>& body,
                       uint64_t timestampUs, std::vector<uint8_t>& out) {
    const size_t record = 4 + body.size();  // version, 0, body (the tag apart)
    const size_t start = out.size();
    if (form == MetaForm::Debg) {
        const size_t size = PadTo8(sizeof(mlv_debg_hdr_t) + 4 + record);
        out.resize(start + size, 0);
        mlv_debg_hdr_t h{};
        std::memcpy(h.blockType, "DEBG", 4);
        h.blockSize = uint32_t(size);
        h.timestamp = timestampUs;
        h.type = kDebgTypePhone;
        h.length = uint32_t(4 + record);
        uint8_t* p = out.data() + start;
        std::memcpy(p, &h, sizeof h);
        p += sizeof h;
        std::memcpy(p, tag, 4);
        p += 4;
        std::memcpy(p, &version, 2);
        std::memcpy(p + 4, body.data(), body.size());
    } else {
        const size_t size = PadTo8(sizeof(mlv_hdr_t) + record);
        out.resize(start + size, 0);
        mlv_hdr_t h{};
        std::memcpy(h.blockType, tag, 4);
        h.blockSize = uint32_t(size);
        h.timestamp = timestampUs;
        uint8_t* p = out.data() + start;
        std::memcpy(p, &h, sizeof h);
        p += sizeof h;
        std::memcpy(p, &version, 2);
        std::memcpy(p + 4, body.data(), body.size());
    }
}

bool recordInBlock(const uint8_t* block, size_t blockSize, RecordView* out) {
    if (blockSize < sizeof(mlv_hdr_t)) return false;
    const bool pcam = std::memcmp(block, "PCAM", 4) == 0, pfrm = std::memcmp(block, "PFRM", 4) == 0;
    if (pcam || pfrm) {
        if (blockSize < sizeof(mlv_hdr_t) + 4) return false;
        std::memcpy(out->tag, block, 4);
        std::memcpy(&out->version, block + sizeof(mlv_hdr_t), 2);
        out->body = block + sizeof(mlv_hdr_t) + 4;
        out->bodySize = blockSize - sizeof(mlv_hdr_t) - 4;
        return true;
    }
    if (std::memcmp(block, "DEBG", 4) != 0 || blockSize < sizeof(mlv_debg_hdr_t)) return false;
    mlv_debg_hdr_t h;
    std::memcpy(&h, block, sizeof h);
    if (h.type != kDebgTypePhone || h.length < 8 || h.length > blockSize - sizeof h) return false;
    const uint8_t* p = block + sizeof h;
    if (std::memcmp(p, "PCAM", 4) != 0 && std::memcmp(p, "PFRM", 4) != 0) return false;
    std::memcpy(out->tag, p, 4);
    std::memcpy(&out->version, p + 4, 2);
    out->body = p + 8;
    out->bodySize = h.length - 8;
    return true;
}

bool decodeBody(const uint8_t* body, size_t size, PhoneCamera* c) {
    In in{body, size};
    c->flags = in.get<uint32_t>();
    c->illuminant1 = in.get<uint16_t>();
    c->illuminant2 = in.get<uint16_t>();
    in.rationals(c->colorMatrix1, 9);
    in.rationals(c->colorMatrix2, 9);
    in.rationals(c->calibration1, 9);
    in.rationals(c->calibration2, 9);
    in.rationals(c->forward1, 9);
    in.rationals(c->forward2, 9);
    c->sensorCfa = in.get<uint32_t>();
    c->storedCfa = in.get<uint32_t>();
    for (int32_t& x : c->activeArray) x = in.get<int32_t>();
    for (int32_t& x : c->recordedArea) x = in.get<int32_t>();
    c->binX = in.get<uint8_t>();
    c->binY = in.get<uint8_t>();
    c->sensorOrientation = in.get<uint16_t>();
    c->lensFacing = in.get<uint8_t>();
    in.get<uint8_t>();
    c->whiteLevel = in.get<uint16_t>();
    c->focalLength = in.get<float>();
    c->aperture = in.get<float>();
    c->sensorSize[0] = in.get<float>();
    c->sensorSize[1] = in.get<float>();
    c->manufacturer = in.string();
    c->model = in.string();
    c->cameraId = in.string();
    c->software = in.string();
    return in.ok;
}

bool decodeBody(const uint8_t* body, size_t size, PhoneFrame* f) {
    In in{body, size};
    f->frameNumber = in.get<uint32_t>();
    f->flags = in.get<uint32_t>();
    f->sensorTimestamp = in.get<int64_t>();
    f->exposureTime = in.get<int64_t>();
    f->frameDuration = in.get<int64_t>();
    f->iso = in.get<int32_t>();
    f->focusDistance = in.get<float>();
    f->focalLength = in.get<float>();
    f->aperture = in.get<float>();
    in.rationals(f->asShotNeutral, 3);
    for (float& b : f->black) b = in.get<float>();
    f->white = in.get<float>();
    f->orientation = in.get<uint16_t>();
    in.get<uint16_t>();
    if (f->flags & PhoneFrame::kNoise) {
        for (double& n : f->noise) n = in.get<double>();
    }
    f->mapWidth = f->mapHeight = 0;
    f->shading.clear();
    if (f->flags & PhoneFrame::kShading) {
        f->mapWidth = in.get<uint16_t>();
        f->mapHeight = in.get<uint16_t>();
        const size_t n = size_t(f->mapWidth) * f->mapHeight * 4;
        if (!in.ok || in.left < n * sizeof(float)) return false;
        f->shading.resize(n);
        in.raw(f->shading.data(), n * sizeof(float));
    }
    return in.ok;
}

}  // namespace mlvcam
