// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The look's grade on a picture's encoded values (0 .. 1, as the screen takes them), each channel
// alone (the player folds it into its encoding's tables). First the tones, all channels alike:
// blacks and whites move the ends, shadows and highlights the lower and the upper middle (the ends
// kept). Then the colour wheels, each channel its own: the black moved by lift, the white by gain
// (the line between them), the middle by gamma (a power), then all of it by offset; 0 .. 1 after.
#pragma once

#include <algorithm>
#include <cmath>

namespace mlvcam::color {

struct Grade {
    float lift[3] = {0, 0, 0};    // the black's value (at 0; none at 1)
    float power[3] = {1, 1, 1};   // gamma: the line's value to this power (under 1: the middle brighter)
    float gain[3] = {1, 1, 1};    // the white's value (at 1; none at 0)
    float offset[3] = {0, 0, 0};  // added to every value
    // the tones: -1 .. 1 each (0: none)
    float blacks = 0, shadows = 0, highlights = 0, whites = 0;

    bool tonal() const { return blacks != 0 || shadows != 0 || highlights != 0 || whites != 0; }
    bool neutral() const {
        if (tonal()) return false;
        for (int c = 0; c < 3; ++c)
            if (lift[c] != 0 || power[c] != 1 || gain[c] != 1 || offset[c] != 0) return false;
        return true;
    }
    bool operator==(const Grade& o) const {
        if (blacks != o.blacks || shadows != o.shadows || highlights != o.highlights || whites != o.whites) return false;
        for (int c = 0; c < 3; ++c)
            if (lift[c] != o.lift[c] || power[c] != o.power[c] || gain[c] != o.gain[c] || offset[c] != o.offset[c]) return false;
        return true;
    }
    bool operator!=(const Grade& o) const { return !(*this == o); }

    // The tones' curve: `v` (0 .. 1) moved by each where it falls: blacks most at 0 (to ±0.15),
    // whites at 1 (±0.15), shadows about a third (±0.12), highlights about two thirds (±0.12);
    // each alone steady (rising throughout); 0 .. 1 after
    double tone(double v) const {
        if (!tonal()) return v;
        const double u = 1 - v;
        const double x = v + 0.15 * blacks * u * u * u + 0.12 * shadows * 6.75 * v * u * u +
                         0.12 * highlights * 6.75 * v * v * u + 0.15 * whites * v * v * v;
        return std::clamp(x, 0.0, 1.0);
    }

    // Channel `c`'s value `v` (0 .. 1) graded: the tones, then the wheels
    double apply(int c, double v) const {
        v = tone(v);
        double x = gain[c] * v + lift[c] * (1 - v);
        x = x > 0 ? std::pow(x, double(power[c])) : 0;
        return std::clamp(x + offset[c], 0.0, 1.0);
    }
};

}  // namespace mlvcam::color
