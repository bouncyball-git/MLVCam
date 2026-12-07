cmake_minimum_required(VERSION 3.20)
project(mlvrec VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(MLVREC_TOOLS "Build the desktop tools and tests" ON)

# The recorder's core: MLV writing (Android and the desktop alike)
add_library(mlvrec_core STATIC
  core/mlv/mlv_writer.cpp
  core/mlv/mlv_phone.cpp
  core/mlv/mlv_file.cpp
  core/mlv/mlv_reader.cpp
  core/mlv/frame_encoder.cpp
  core/lj92/lj92_encoder.cpp
  core/rec/recorder.cpp
  core/rec/bayer.cpp
  core/rec/sound.cpp
  core/dng/dng_writer.cpp
)
find_package(Threads REQUIRED)
target_link_libraries(mlvrec_core PUBLIC Threads::Threads)
target_include_directories(mlvrec_core PUBLIC core)
target_compile_options(mlvrec_core PRIVATE -Wall -Wextra -Wno-missing-field-initializers)

# liblj92 (MLV-App's, with MLVRaw Lab's fixes): the LJ92 decoder (the reader's, the tests')
add_library(liblj92 STATIC third_party/liblj92/lj92.c)
target_include_directories(liblj92 PUBLIC third_party/liblj92)
target_compile_options(liblj92 PRIVATE -w)
target_link_libraries(mlvrec_core PUBLIC liblj92)

if(MLVREC_TOOLS)
  add_library(mlvrec_synth STATIC tools/synth.cpp)
  target_include_directories(mlvrec_synth PUBLIC tools)
  target_link_libraries(mlvrec_synth PUBLIC mlvrec_core)

  add_executable(mlv_synth tools/mlv_synth.cpp)
  target_link_libraries(mlv_synth PRIVATE mlvrec_synth)

  add_executable(mlvcheck tools/mlvcheck.cpp)
  target_link_libraries(mlvcheck PRIVATE mlvrec_core)

  enable_testing()
  add_executable(test_mlv tests/test_mlv.cpp)
  target_link_libraries(test_mlv PRIVATE mlvrec_synth)
  add_test(NAME mlv COMMAND test_mlv ${CMAKE_CURRENT_BINARY_DIR}/test-out)

  add_executable(test_lj92 tests/test_lj92.cpp)
  target_include_directories(test_lj92 PRIVATE tools)
  target_link_libraries(test_lj92 PRIVATE mlvrec_core liblj92)
  add_test(NAME lj92 COMMAND test_lj92)

  add_executable(test_dng tests/test_dng.cpp)
  target_link_libraries(test_dng PRIVATE mlvrec_synth liblj92)
  add_test(NAME dng COMMAND test_dng ${CMAKE_CURRENT_BINARY_DIR}/test-out)

  add_executable(test_recorder tests/test_recorder.cpp)
  target_link_libraries(test_recorder PRIVATE mlvrec_synth)
  add_test(NAME recorder COMMAND test_recorder ${CMAKE_CURRENT_BINARY_DIR}/test-out)

  add_executable(lj92bench tools/lj92bench.cpp)
  target_include_directories(lj92bench PRIVATE tools)
  target_link_libraries(lj92bench PRIVATE mlvrec_core liblj92)
endif()
