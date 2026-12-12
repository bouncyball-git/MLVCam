// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The colour wheels' grade: lift, gamma, gain and offset, each channel's own, on a picture's
// encoded values (0 .. 1, as the screen takes them): the black moved by lift, the white by gain
// (the line between them), the middle by gamma (a power), then all of it by offset; 0 .. 1 after.
// Each channel alone: the player folds it into its encoding's tables.
#pragma once

#include <algorithm>
#include <cmath>

namespace mlvcam::color {

struct Grade {
    float lift[3] = {0, 0, 0};    // the black's value (at 0; none at 1)
    float power[3] = {1, 1, 1};   // gamma: the line's value to this power (under 1: the middle brighter)
    float gain[3] = {1, 1, 1};    // the white's value (at 1; none at 0)
    float offset[3] = {0, 0, 0};  // added to every value

    bool neutral() const {
        for (int c = 0; c < 3; ++c)
            if (lift[c] != 0 || power[c] != 1 || gain[c] != 1 || offset[c] != 0) return false;
        return true;
    }
    bool operator==(const Grade& o) const {
        for (int c = 0; c < 3; ++c)
            if (lift[c] != o.lift[c] || power[c] != o.power[c] || gain[c] != o.gain[c] || offset[c] != o.offset[c]) return false;
        return true;
    }
    bool operator!=(const Grade& o) const { return !(*this == o); }

    // Channel `c`'s value `v` (0 .. 1) graded
    double apply(int c, double v) const {
        double x = gain[c] * v + lift[c] * (1 - v);
        x = x > 0 ? std::pow(x, double(power[c])) : 0;
        return std::clamp(x + offset[c], 0.0, 1.0);
    }
};

}  // namespace mlvcam::color
