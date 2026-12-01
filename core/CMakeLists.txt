cmake_minimum_required(VERSION 3.18)
project(poruch_core C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
include(FetchContent)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(opus
  URL https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz
  URL_HASH SHA256=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1)
FetchContent_Declare(rnnoise
  URL https://github.com/xiph/rnnoise/releases/download/v0.2/rnnoise-0.2.tar.gz
  URL_HASH SHA256=90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37)
FetchContent_MakeAvailable(opus rnnoise)   # rnnoise has no CMakeLists: only downloaded

set(R ${rnnoise_SOURCE_DIR})
add_library(rnnoise_static STATIC ${R}/src/denoise.c ${R}/src/rnn.c ${R}/src/pitch.c ${R}/src/kiss_fft.c
  ${R}/src/celt_lpc.c ${R}/src/nnet.c ${R}/src/nnet_default.c ${R}/src/parse_lpcnet_weights.c
  ${R}/src/rnnoise_data.c ${R}/src/rnnoise_tables.c)
target_include_directories(rnnoise_static PUBLIC ${R}/include PRIVATE ${R}/src third_party/shim)
target_compile_definitions(rnnoise_static PRIVATE RNNOISE_BUILD _USE_MATH_DEFINES)
target_compile_options(rnnoise_static PRIVATE -w -O3)

add_library(poruch_core STATIC src/engine.cpp third_party/monocypher/monocypher.c)
target_include_directories(poruch_core PUBLIC include PRIVATE third_party/monocypher)
target_compile_options(poruch_core PRIVATE -Wall -O3)
target_link_libraries(poruch_core PUBLIC opus rnnoise_static)

option(PORUCH_TESTS "host tests" OFF)
if(PORUCH_TESTS)
  add_library(poruch SHARED tests/export.cpp)
  target_link_libraries(poruch PRIVATE poruch_core)
endif()
