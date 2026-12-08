cmake_minimum_required(VERSION 3.20)
project(MLVCam VERSION 0.1.0 LANGUAGES C CXX)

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
  core/htj2k/htj2k.cpp
)
find_package(Threads REQUIRED)
target_link_libraries(mlvcam_core PUBLIC Threads::Threads)
target_include_directories(mlvcam_core PUBLIC core)
target_compile_options(mlvcam_core PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# OpenJPH (HTJ2K, BSD-2): MLV-App's HTJ2K frames. Optional (-DMLVCAM_HTJ2K=OFF). Its source:
# -DMLVCAM_OPENJPH_SOURCE=<folder>, else MLVRaw Lab's copy beside this repository, else fetched at
# the release MLVRaw Lab uses. Only the library (no programs, TIFF, tests); built in, static. (Its
# SIMD is x86's: on a phone its portable code.)
option(MLVCAM_HTJ2K "HTJ2K frames (OpenJPH)" ON)
set(MLVCAM_OPENJPH_SOURCE "" CACHE PATH "A local OpenJPH source (empty: MLVRaw Lab's beside the repository, else fetched)")
if(MLVCAM_HTJ2K)
  set(ojph_source "${MLVCAM_OPENJPH_SOURCE}")
  if(NOT ojph_source)
    foreach(candidate "${CMAKE_CURRENT_SOURCE_DIR}/../mlvrawlab/apps/mlvrawlab/build/_deps/openjph-src"
                      "${CMAKE_CURRENT_SOURCE_DIR}/../OpenJPH")
      if(NOT ojph_source AND EXISTS "${candidate}/src/core/openjph/ojph_codestream.h")
        get_filename_component(ojph_source "${candidate}" ABSOLUTE)
      endif()
    endforeach()
  endif()
  if(NOT ojph_source)
    include(FetchContent)
    FetchContent_Declare(openjph
      GIT_REPOSITORY https://github.com/aous72/OpenJPH.git
      GIT_TAG 0.33.0
      GIT_SHALLOW TRUE
      SOURCE_SUBDIR MLVCam-fetch-only)
    FetchContent_MakeAvailable(openjph)
    set(ojph_source "${openjph_SOURCE_DIR}")
  endif()
  message(STATUS "OpenJPH: ${ojph_source}")
  foreach(option BUILD_EXECUTABLES BUILD_TESTS ENABLE_TIFF_SUPPORT INSTALL BUILD_FUZZER BUILD_STREAM_EXPAND)
    set(OJPH_${option} OFF CACHE BOOL "" FORCE)
  endforeach()
  set(mlvcam_shared_libs "${BUILD_SHARED_LIBS}")
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)   # (its option(BUILD_SHARED_LIBS ON) leaves ours be)
  add_subdirectory("${ojph_source}" openjph EXCLUDE_FROM_ALL)
  set(BUILD_SHARED_LIBS "${mlvcam_shared_libs}")
  target_link_libraries(mlvcam_core PUBLIC openjph)
  target_compile_definitions(mlvcam_core PUBLIC MLVCAM_HTJ2K)
endif()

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

  add_executable(lj92bench tools/lj92bench.cpp)
  target_include_directories(lj92bench PRIVATE tools)
  target_link_libraries(lj92bench PRIVATE mlvcam_core liblj92)

  add_executable(stagebench tools/stagebench.cpp)
  target_include_directories(stagebench PRIVATE tools)
  target_link_libraries(stagebench PRIVATE mlvcam_core liblj92 Threads::Threads)
endif()
