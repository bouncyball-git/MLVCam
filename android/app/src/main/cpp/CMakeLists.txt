# The app's native library: the camera (NDK Camera2), the recorder and the stills, on mlvrec's core.
# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.20)
project(mlvrec_app LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)   # (the encoder is slow unoptimized, even in a debug app)

set(MLVREC_TOOLS OFF CACHE BOOL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../../.. mlvrec)

add_library(mlvrec_jni SHARED camera.cpp jni.cpp player.cpp sound_input.cpp)
target_compile_options(mlvrec_jni PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(mlvrec_jni PRIVATE mlvrec_core camera2ndk mediandk aaudio android log)
