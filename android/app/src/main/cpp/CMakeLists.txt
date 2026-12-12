# Copyright (C) 2026 bouncyball
# Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
# SPDX-License-Identifier: GPL-2.0-or-later

# The app's native library: the camera (NDK Camera2), the recorder and the stills, on MLVCam's core.
cmake_minimum_required(VERSION 3.20)
project(mlvcam_app LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)   # (the encoder is slow unoptimized, even in a debug app)

set(MLVCAM_TOOLS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. MLVCam)

add_library(mlvcam_jni SHARED camera.cpp jni.cpp motion.cpp player.cpp player_audio.cpp sound_input.cpp)
# (the version, Gradle's: the software named in the files)
set(MLVCAM_VERSION "0.0.0" CACHE STRING "the app's version")
target_compile_definitions(mlvcam_jni PRIVATE MLVCAM_VERSION="${MLVCAM_VERSION}")
target_compile_options(mlvcam_jni PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(mlvcam_jni PRIVATE mlvcam_core camera2ndk mediandk aaudio android nativewindow jnigraphics log)
