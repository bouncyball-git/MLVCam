# Copyright (C) 2026 bouncyball
# Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.20)
project(MLVCam VERSION 1.0.2 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(MLVCAM_TOOLS "Build the desktop tools and tests" ON)

# The recorder's core: MLV writing (Android and the desktop alike)
add_library(mlvcam_core STATIC
  core/mlv/mlv_writer.cpp
  core/mlv/mlv_phone.cpp
  core/mlv/mlv_file.cpp
  core/mlv/mlv_reader.cpp
  core/play/render.cpp
  core/mlv/frame_encoder.cpp
  core/lj92/lj92_curve.cpp
  core/lj92/lj92_decoder.cpp
  core/lj92/lj92_encoder.cpp
  core/rec/recorder.cpp
  core/rec/bayer.cpp
  core/rec/sound.cpp
  core/dng/dng_writer.cpp
  core/dng/dng_reader.cpp
  core/color/white_balance.cpp
  core/scope/scopes.cpp
)
find_package(Threads REQUIRED)
target_link_libraries(mlvcam_core PUBLIC Threads::Threads)
target_include_directories(mlvcam_core PUBLIC core)
target_compile_options(mlvcam_core PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# liblj92 (MLV-App's, with MLVRaw Lab's fixes): the LJ92 decoder (the reader's, the tests')
add_library(liblj92 STATIC third_party/liblj92/lj92.c)
target_include_directories(liblj92 PUBLIC third_party/liblj92)
target_compile_options(liblj92 PRIVATE -w)
target_link_libraries(mlvcam_core PUBLIC liblj92)

if(MLVCAM_TOOLS)
  add_library(mlvcam_synth STATIC tools/synth.cpp)
  target_include_directories(mlvcam_synth PUBLIC tools)
  target_link_libraries(mlvcam_synth PUBLIC mlvcam_core)

  add_executable(mlv_synth tools/mlv_synth.cpp)
  target_link_libraries(mlv_synth PRIVATE mlvcam_synth)

  add_executable(mlvcheck tools/mlvcheck.cpp)
  target_link_libraries(mlvcheck PRIVATE mlvcam_core)

  enable_testing()
  add_executable(test_mlv tests/test_mlv.cpp)
  target_link_libraries(test_mlv PRIVATE mlvcam_synth)
  add_test(NAME mlv COMMAND test_mlv ${CMAKE_CURRENT_BINARY_DIR}/test-out)

  add_executable(test_lj92 tests/test_lj92.cpp)
  target_include_directories(test_lj92 PRIVATE tools)
  target_link_libraries(test_lj92 PRIVATE mlvcam_core liblj92)
  add_test(NAME lj92 COMMAND test_lj92)

  add_executable(test_dng tests/test_dng.cpp)
  target_link_libraries(test_dng PRIVATE mlvcam_synth liblj92)
  add_test(NAME dng COMMAND test_dng ${CMAKE_CURRENT_BINARY_DIR}/test-out)

  add_executable(test_recorder tests/test_recorder.cpp)
  target_link_libraries(test_recorder PRIVATE mlvcam_synth)
  add_test(NAME recorder COMMAND test_recorder ${CMAKE_CURRENT_BINARY_DIR}/test-out)

  add_executable(test_play tests/test_play.cpp)
  target_link_libraries(test_play PRIVATE mlvcam_core)
  add_test(NAME play COMMAND test_play)

  add_executable(test_scopes tests/test_scopes.cpp)
  target_link_libraries(test_scopes PRIVATE mlvcam_core)
  add_test(NAME scopes COMMAND test_scopes)

  add_executable(lj92bench tools/lj92bench.cpp)
  target_include_directories(lj92bench PRIVATE tools)
  target_link_libraries(lj92bench PRIVATE mlvcam_core liblj92)

  add_executable(stagebench tools/stagebench.cpp)
  target_include_directories(stagebench PRIVATE tools)
  target_link_libraries(stagebench PRIVATE mlvcam_core liblj92 Threads::Threads)
endif()
