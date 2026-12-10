#!/bin/sh
# Copyright (C) 2026 bouncyball
# Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds MLVCam: the desktop tools and tests (build/) and the Android app (its debug APK); with
# --pkg also the release APK, as build/MLVCam-<version>.apk.
#
#   ./build.sh                the tools and tests, and the app's debug APK
#   ./build.sh --pkg          the tools and tests, and the release APK: build/MLVCam-<version>.apk
#   ./build.sh --test         ... and run the tests (ctest)
#   ./build.sh --install      ... and install the APK built (the release one with --pkg) with adb
#   ./build.sh --no-tools     the app alone
#   ./build.sh --no-app       the tools and tests alone
#
# Needs CMake (Ninja if there), a C++ compiler; for the app a JDK 17+ (JAVA_HOME, else Android
# Studio's own) and the Android SDK (android/local.properties or ANDROID_HOME). The version is the
# one in android/app/build.gradle.kts (mlvcamVersion). Several phones: ANDROID_SERIAL.
set -eu
cd "$(dirname "$0")"

pkg=0 test=0 install=0 tools=1 app=1
for a in "$@"; do
    case "$a" in
        --pkg) pkg=1 ;;
        --test) test=1 ;;
        --install) install=1 ;;
        --no-tools) tools=0 ;;
        --no-app) app=0 ;;
        -h|--help) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown option: $a (see --help)" >&2; exit 2 ;;
    esac
done
[ $app = 0 ] && [ $pkg = 1 ] && { echo "--pkg needs the app (not --no-app)" >&2; exit 2; }

version=$(sed -n 's/^val mlvcamVersion = "\(.*\)".*/\1/p' android/app/build.gradle.kts)
[ -n "$version" ] || { echo "no mlvcamVersion in android/app/build.gradle.kts" >&2; exit 1; }
echo "== MLVCam $version"

# the desktop tools and tests
if [ $tools = 1 ]; then
    # (first configured: Ninja if there, Release; configured before: kept as it is)
    first=
    if [ ! -f build/CMakeCache.txt ]; then
        first="-DCMAKE_BUILD_TYPE=Release"
        command -v ninja >/dev/null && first="-G Ninja $first"
    fi
    echo "== the tools and tests (build/)"
    # shellcheck disable=SC2086
    cmake -S . -B build $first >/dev/null
    cmake --build build
    if [ $test = 1 ]; then
        echo "== the tests"
        ctest --test-dir build --output-on-failure
    fi
fi

# the app
if [ $app = 1 ]; then
    if [ -z "${JAVA_HOME:-}" ]; then   # (Android Studio's JDK, where it usually is)
        for j in /opt/android-studio/jbr "$HOME/android-studio/jbr" /usr/local/android-studio/jbr \
                 "/Applications/Android Studio.app/Contents/jbr/Contents/Home"; do
            [ -x "$j/bin/java" ] && { JAVA_HOME=$j; export JAVA_HOME; break; }
        done
    fi
    task=assembleDebug apk=android/app/build/outputs/apk/debug/app-debug.apk
    [ $pkg = 1 ] && task=assembleRelease
    echo "== the app ($task)"
    # shellcheck disable=SC2086
    (cd android && ./gradlew -q $task)
    if [ $pkg = 1 ]; then
        apk=build/MLVCam-$version.apk
        mkdir -p build
        cp android/app/build/outputs/apk/release/app-release.apk "$apk"
    fi
    echo "== $apk"
    if [ $install = 1 ]; then
        echo "== installing it"
        adb install -r -g "$apk"
    fi
fi
