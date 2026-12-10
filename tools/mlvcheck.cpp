// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// mlvcheck FILE.MLV [--native]
// Reads a recording as MLV-App would take it (strictly: --native lets MLVCam's own PCAM and PFRM
// blocks through; an MLV v2.1 is read so, said not yet MLV-App's) and says what's in it.
#include "mlv/mlv_reader.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s FILE.MLV [--native]\n", argv[0]);
        return 2;
    }
    const bool native = argc > 2 && std::strcmp(argv[2], "--native") == 0;
    auto reader = std::make_unique<mlvcam::Reader>();
    std::string error;
    bool v21 = false;
    if (!reader->open(argv[1], &error, !native)) {
        // (an MLV v2.1: its own blocks are its version's; read as with --native)
        v21 = error.find("(MLV v2.1)") != std::string::npos;
        reader = std::make_unique<mlvcam::Reader>();
        std::string again;
        if (!v21 || !reader->open(argv[1], &again, false)) {
            std::fprintf(stderr, "BAD: %s\n", (v21 ? again : error).c_str());
            return 1;
        }
    }
    const mlvcam::Reader& r = *reader;
    const auto& m = r.mlvi();
    const auto& ri = r.rawi().raw_info;
    std::printf("%.8s, %zu file(s), GUID %016llx, video class 0x%x, %.3f fps\n",
                reinterpret_cast<const char*>(m.versionString), r.fileCount(),
                static_cast<unsigned long long>(m.fileGuid), m.videoClass,
                m.sourceFpsDenom ? double(m.sourceFpsNom) / m.sourceFpsDenom : 0.0);
    std::printf("%ux%u, %d bits, black %d, white %d, CFA %08x\n", r.rawi().xRes, r.rawi().yRes, ri.bits_per_pixel,
                ri.black_level, ri.white_level, unsigned(ri.cfa_pattern));
    std::printf("camera \"%.32s\" (model 0x%x), VERS \"%s\"\n", reinterpret_cast<const char*>(r.idnt().cameraName),
                r.idnt().cameraModel, r.vers().c_str());
    std::printf("%zu video frames, %zu audio blocks", r.frames().size(), r.audio().size());
    if (!r.frames().empty()) {
        uint64_t bytes = 0;
        for (const auto& d : r.frames()) bytes += d.size;
        const double avg = double(bytes) / r.frames().size();
        std::printf(" (frames %.0f bytes on average, %.2f bits a pixel%s)", avg,
                    8 * avg / (double(r.rawi().xRes) * r.rawi().yRes), (m.videoClass & MLV_VIDEO_CLASS_FLAG_LJ92) ? ", LJ92" : "");
    }
    if (r.hasWavi()) std::printf(" (%u Hz, %u ch, %u bits)", r.wavi().samplingRate, r.wavi().channels, r.wavi().bitsPerSample);
    std::printf("\nblocks:");
    for (const auto& b : r.blockCounts()) std::printf(" %s %u", b.type.c_str(), b.count);
    std::printf("\nphone metadata: %d DEBG-wrapped, %d native", r.metaDebgBlocks(), r.metaNativeBlocks());
    if (v21) std::printf(" (MLV v2.1: PCAM and PFRM blocks, which MLV-App doesn't know yet)");
    if (r.hasCamera()) {
        const auto& c = r.camera();
        std::printf("; PCAM %s %s, camera %s, illuminants %u/%u", c.manufacturer.c_str(), c.model.c_str(),
                    c.cameraId.c_str(), c.illuminant1, c.illuminant2);
    }
    std::printf("\n");
    if (!r.frames().empty()) {
        if (const auto* f = r.frameMeta(r.frames()[0].number)) {
            std::printf("frame %u: ISO %d, %.3f ms, neutral %.3f %.3f %.3f, black %.2f, white %.0f, map %ux%u\n",
                        f->frameNumber, f->iso, f->exposureTime / 1e6, f->asShotNeutral[0].value(),
                        f->asShotNeutral[1].value(), f->asShotNeutral[2].value(), f->black[0], f->white, f->mapWidth,
                        f->mapHeight);
        }
        // focus over the recording: its range, the frames taken while the lens moved
        int withMeta = 0, moving = 0;
        float nearest = 0, farthest = 1e9f;
        for (const auto& fr : r.frames())
            if (const auto* f = r.frameMeta(fr.number)) {
                ++withMeta;
                moving += (f->flags & mlvcam::PhoneFrame::kLensMoving) != 0;
                nearest = std::max(nearest, f->focusDistance);
                farthest = std::min(farthest, f->focusDistance);
            }
        if (withMeta)
            std::printf("focus: %.2f to %.2f diopters (%s to %s), the lens moving in %d of %d frames\n", farthest, nearest,
                        farthest > 0 ? (std::to_string(int(1000 / farthest)) + " mm").c_str() : "infinity",
                        nearest > 0 ? (std::to_string(int(1000 / nearest)) + " mm").c_str() : "infinity", moving, withMeta);
        // frames without their own (a player takes the nearest frame's: its white balance, shading)
        if (withMeta && size_t(withMeta) < r.frames().size()) {
            std::string which;
            int listed = 0;
            for (const auto& fr : r.frames())
                if (!r.frameMeta(fr.number) && listed++ < 8) which += (which.empty() ? "" : ", ") + std::to_string(fr.number);
            std::printf("frames without their metadata: %zu of %zu (%s%s)\n", r.frames().size() - size_t(withMeta),
                        r.frames().size(), which.c_str(), listed > 8 ? ", ..." : "");
        }
    }
    std::printf("OK\n");
    return 0;
}
