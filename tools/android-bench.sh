#!/bin/sh
# Copyright (C) 2026 bouncyball
# Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds lj92bench, stagebench and the tests for arm64 Android, then (if a phone is connected) runs
# them on it through adb: the tests passing there, and the encoders' speed on the phone's cores
# (lj92bench), or each stage's on each kind of core (--stagebench).
#
#   tools/android-bench.sh [lj92bench options...]     e.g. --size 4000x3000 --bits 10 --threads 4
#   tools/android-bench.sh --stagebench [stagebench options...]
#
# NDK: $ANDROID_NDK_HOME, else the newest under ~/Android/Sdk/ndk. Several devices: ANDROID_SERIAL.
set -eu
cd "$(dirname "$0")/.."
NDK=${ANDROID_NDK_HOME:-$(ls -d "$HOME"/Android/Sdk/ndk/* 2>/dev/null | sort -V | tail -1)}
[ -d "$NDK" ] || { echo "no NDK (set ANDROID_NDK_HOME)"; exit 1; }
cmake -S . -B build-android -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 >/dev/null
TOOL=lj92bench
[ "${1:-}" = --stagebench ] && { TOOL=stagebench; shift; }
cmake --build build-android --target lj92bench stagebench test_lj92 test_mlv test_dng test_recorder test_play
command -v adb >/dev/null && [ "$(adb get-state 2>/dev/null)" = device ] || {
    echo "built in build-android/ (no phone connected to run them on)"
    exit 0
}
D=/data/local/tmp/MLVCam
adb shell "mkdir -p $D"
adb push build-android/lj92bench build-android/stagebench build-android/test_lj92 build-android/test_mlv build-android/test_dng build-android/test_recorder build-android/test_play $D/ >/dev/null
echo "== $(adb shell getprop ro.product.manufacturer) $(adb shell getprop ro.product.model)," \
     "$(adb shell getprop ro.soc.model) (Android $(adb shell getprop ro.build.version.release))"
adb shell "cd $D && ./test_lj92 | tail -1 && ./test_mlv $D/test-out | tail -1 && ./test_dng $D/test-out | tail -1 && ./test_recorder $D/test-out | tail -1 && ./test_play | tail -1 && rm -rf $D/test-out"
adb shell "cd $D && ./$TOOL $*"
