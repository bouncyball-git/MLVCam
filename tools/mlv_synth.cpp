// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// mlv_synth OUT.MLV [--frames N] [--size WxH] [--bpp 10|12|14|16] [--native] [--split BYTES]
//                   [--no-audio] [--direct] [--lj92 | --lj92-mlvapp] [--lossy STEP]
// Writes a synthetic recording (tools/synth.h): to open in MLV-App or MLVRaw Lab, and to time.
#include "synth.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "usage: %s OUT.MLV [--frames N] [--size WxH] [--bpp 10|12|14|16] [--native]"
                     " [--split BYTES] [--no-audio] [--direct] [--lj92 | --lj92-mlvapp]"
                     " [--lossy STEP (LJ92 through the noise curve: 0.5 fine, 1 small)]\n",
                     argv[0]);
        return 2;
    }
    mlvcam::SynthOptions o;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--frames" && more) o.frames = std::atoi(argv[++i]);
        else if (a == "--size" && more) std::sscanf(argv[++i], "%dx%d", &o.width, &o.height);
        else if (a == "--bpp" && more) o.bitsPerPixel = std::atoi(argv[++i]);
        else if (a == "--native") o.metaForm = mlvcam::MetaForm::Native;
        else if (a == "--split" && more) o.splitBytes = std::strtoull(argv[++i], nullptr, 0);
        else if (a == "--no-audio") o.audio = false;
        else if (a == "--direct") o.direct = true;
        else if (a == "--lj92") o.lj92 = true;
        else if (a == "--lj92-mlvapp") o.lj92 = true, o.lj92Camera = false;
        else if (a == "--lossy" && more) o.lj92Lossy = std::atof(argv[++i]);
        else {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    if (o.width <= 0 || o.height <= 0 || (o.width & 1) || (o.height & 1) || o.frames <= 0 ||
        (o.bitsPerPixel != 10 && o.bitsPerPixel != 12 && o.bitsPerPixel != 14 && o.bitsPerPixel != 16)) {
        std::fprintf(stderr, "bad size, frames or bit depth\n");
        return 2;
    }
    std::string error;
    double seconds = 0;
    if (!mlvcam::writeSynthetic(argv[1], o, &error, &seconds)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }
    std::printf("%d frames %dx%d at %d bits in %.2f s (%.1f fps)\n", o.frames, o.width, o.height, o.bitsPerPixel,
                seconds, o.frames / seconds);
    return 0;
}
