// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

#include "motion.h"

#include <android/log.h>

#include <algorithm>
#include <cmath>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "MLVCam", __VA_ARGS__)

namespace mlvcam {
namespace {

constexpr int kPeriodUs = 20000;            // 50 Hz: plenty for a level
constexpr int64_t kKeepNs = 4'000'000'000;  // the samples kept (a frame waits for its result 0.5 s at most)
constexpr int64_t kNearNs = 500'000'000;

int64_t ClockNs(clockid_t c) {
    timespec ts;
    clock_gettime(c, &ts);
    return int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

}  // namespace

Motion::Motion(int sensorOrientation, bool front, clockid_t clock)
    : orientation_(((sensorOrientation % 360) + 360) % 360), front_(front) {
    // (sensor events are on CLOCK_BOOTTIME; a camera of unknown time base on CLOCK_MONOTONIC as
    // the app takes it: the two apart by the time the phone slept, the same through a recording)
    if (clock != CLOCK_BOOTTIME) toCamera_ = ClockNs(clock) - ClockNs(CLOCK_BOOTTIME);
}

Motion::~Motion() {
    stop_ = true;
    if (ALooper* l = looper_.load()) ALooper_wake(l);
    if (thread_.joinable()) thread_.join();
}

bool Motion::start() {
    manager_ = ASensorManager_getInstanceForPackage("org.mlvcam.app");
    if (!manager_) return false;
    sensor_ = ASensorManager_getDefaultSensor(manager_, ASENSOR_TYPE_GRAVITY);
    if (!sensor_) sensor_ = ASensorManager_getDefaultSensor(manager_, ASENSOR_TYPE_ACCELEROMETER);
    if (!sensor_) {
        LOGI("level: no gravity sensor nor accelerometer");
        return false;
    }
    LOGI("level: %s (%s)", ASensor_getName(sensor_), ASensor_getType(sensor_) == ASENSOR_TYPE_GRAVITY ? "gravity" : "accelerometer");
    thread_ = std::thread([this] { Loop(); });
    return true;
}

void Motion::Loop() {
    ALooper* looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    ALooper_acquire(looper);
    looper_ = looper;
    ASensorEventQueue* queue = ASensorManager_createEventQueue(manager_, looper, 1, nullptr, nullptr);
    if (queue && ASensorEventQueue_registerSensor(queue, sensor_, kPeriodUs, 0) == 0) {
        ASensorEvent ev[16];
        while (!stop_) {
            ALooper_pollOnce(200, nullptr, nullptr, nullptr);
            ssize_t n;
            while ((n = ASensorEventQueue_getEvents(queue, ev, 16)) > 0) {
                std::lock_guard<std::mutex> lk(mutex_);
                for (ssize_t i = 0; i < n; ++i) {
                    const ASensorEvent& e = ev[i];
                    if (e.type != ASENSOR_TYPE_GRAVITY && e.type != ASENSOR_TYPE_ACCELEROMETER) continue;
                    samples_.push_back({e.timestamp + toCamera_, e.vector.x, e.vector.y, e.vector.z});
                }
                while (!samples_.empty() && samples_.back().t - samples_.front().t > kKeepNs) samples_.pop_front();
            }
        }
        ASensorEventQueue_disableSensor(queue, sensor_);
    } else {
        LOGI("level: the sensor wouldn't start");
    }
    if (queue) ASensorManager_destroyEventQueue(manager_, queue);
    looper_ = nullptr;
    ALooper_release(looper);
}

bool Motion::levelAt(int64_t t, int32_t& roll, int32_t& pitch) const {
    Sample s;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        if (samples_.empty()) return false;
        auto it = std::lower_bound(samples_.begin(), samples_.end(), t, [](const Sample& a, int64_t v) { return a.t < v; });
        if (it == samples_.end() || (it != samples_.begin() && t - std::prev(it)->t < it->t - t)) --it;
        if (std::llabs(it->t - t) > kNearNs) return false;
        s = *it;
    }
    const float n = std::sqrt(s.x * s.x + s.y * s.y + s.z * s.z);
    if (n < 1) return false;   // (falling, or nothing measured)
    const float ux = s.x / n, uy = s.y / n, uz = s.z / n;

    // The stored frame's axes in the phone's: turned by the sensor orientation clockwise it is
    // upright on the screen in the phone's own orientation, where its right is the phone's +x (a
    // front camera's, unmirrored: -x) and its down -y. The lens looks along -z (front: +z).
    const double a = orientation_ * M_PI / 180;
    const float r = front_ ? -1.f : 1.f;
    const float c = float(std::cos(a)), sn = float(std::sin(a));
    const float right = ux * r * c - uy * sn;    // up . the stored right
    const float down = -ux * r * sn - uy * c;    // up . the stored down
    const float look = front_ ? uz : -uz;        // up . the lens's axis
    // turned clockwise (from behind) by `roll`, up is seen that much anticlockwise: toward the left
    const double rollDeg = std::atan2(-right, -down) * 180 / M_PI;
    const double pitchDeg = std::asin(std::clamp(look, -1.f, 1.f)) * 180 / M_PI;
    roll = int32_t(std::lround(rollDeg * 100));
    pitch = int32_t(std::lround(pitchDeg * 100));
    return true;
}

}  // namespace mlvcam
