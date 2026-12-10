// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A synthetic recording, as the phone will make one: frames of a known pattern (synthValue) with
// their PFRM records (a lens shading map changing every 10 frames), a phone's PCAM, and sound (a
// sine), written slot by slot through Writer and FileSink. For the tests and mlv_synth.
#pragma once

#include "mlv/frame_encoder.h"
#include "mlv/mlv_file.h"
#include "mlv/mlv_writer.h"

#include <string>

namespace mlvcam {

struct SynthOptions {
    int width = 1920, height = 1080, bitsPerPixel = 10;
    int frames = 30;
    MetaForm metaForm = MetaForm::Debg;
    uint64_t splitBytes = 0;
    bool audio = true;
    bool direct = false;
    int framesPerWrite = 4;  // slots given to one writev
    bool lj92 = false;       // LJ92 frames (else bit-packed)
    bool lj92Camera = true;  // in Canon's layout (else MLV-App's)
    double lj92Lossy = 0;    // LJ92 lossy at this step of the noise (0.5 fine, 1 small; 0: lossless)
};

// The value of pixel (x, y) of frame `frame`, within the synthetic recording's black and white
uint16_t synthValue(int frame, int x, int y, int bitsPerPixel);
// Frame `frame`'s PFRM (`withMap`: its shading map, else "the previous one's")
PhoneFrame synthFrameMeta(int frame, bool withMap);
PhoneCamera synthCamera();
RecordingInfo synthInfo(const SynthOptions& o);

bool writeSynthetic(const std::string& path, const SynthOptions& o, std::string* error, double* seconds = nullptr);

}  // namespace mlvcam
