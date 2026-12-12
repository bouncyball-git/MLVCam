// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The phone's tilt for a recording's ELVL blocks: the gravity sensor (else the accelerometer) at
// 50 Hz on a thread of its own, its last seconds kept with their times; levelAt() gives the
// camera's roll and pitch at a frame's sensor timestamp (the nearest sample), as the stored frame
// is turned: roll 0 when the stored picture's horizon is level, the angle it is to be turned
// clockwise by to be; pitch, the lens's angle above the horizon. Reads from start() until it is
// destroyed.
#pragma once

#include <android/looper.h>
#include <android/sensor.h>

#include <atomic>
#include <cstdint>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>

namespace mlvcam {

class Motion {
public:
    // `sensorOrientation`, `front`: the camera's (ACAMERA_SENSOR_ORIENTATION, LENS_FACING);
    // `clock`: its timestamps' (CLOCK_BOOTTIME for REALTIME ones, else CLOCK_MONOTONIC)
    Motion(int sensorOrientation, bool front, clockid_t clock);
    ~Motion();
    Motion(const Motion&) = delete;
    Motion& operator=(const Motion&) = delete;

    // False if the phone has neither sensor
    bool start();

    // Hundredths of a degree (mlv_elvl_hdr_t's, before taking them to 0..35999); false: no sample
    // yet (or none near: more than half a second away)
    bool levelAt(int64_t sensorTimestampNs, int32_t& roll, int32_t& pitch) const;

private:
    struct Sample {
        int64_t t;      // on the camera's clock
        float x, y, z;  // up, in the phone's axes (as Android gives gravity: x right, y up, z out of the screen)
    };
    void Loop();

    const int orientation_;
    const bool front_;
    int64_t toCamera_ = 0;   // added to a sensor event's time (CLOCK_BOOTTIME): the camera clock's
    const ASensor* sensor_ = nullptr;
    ASensorManager* manager_ = nullptr;
    std::atomic<bool> stop_{false};
    std::atomic<ALooper*> looper_{nullptr};
    std::thread thread_;
    mutable std::mutex mutex_;
    std::deque<Sample> samples_;   // oldest first, a few seconds
};

}  // namespace mlvcam
