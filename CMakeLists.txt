cmake_minimum_required(VERSION 3.15)
project(NicAudio VERSION 3.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

# Folder containing avisynth.h (AviSynthPlus/avs_core/include)
set(AVISYNTH_INCLUDE_DIR "" CACHE PATH "Directory containing avisynth.h from AviSynthPlus (avs_core/include)")
if(NOT AVISYNTH_INCLUDE_DIR)
  find_path(AVISYNTH_INCLUDE_DIR avisynth.h
    HINTS $ENV{AVISYNTH_INCLUDE_DIR}
          "${CMAKE_SOURCE_DIR}/../AviSynthPlus/avs_core/include"
          "D:/media-autobuild_suite/build/AviSynthPlus-git/avs_core/include"
    PATH_SUFFIXES avisynth)
endif()
if(NOT AVISYNTH_INCLUDE_DIR)
  message(FATAL_ERROR "avisynth.h not found: pass -DAVISYNTH_INCLUDE_DIR=<AviSynthPlus>/avs_core/include")
endif()

option(NICAUDIO_BUILD_TESTS "Build the functional test (needs the AviSynth+ core library)" OFF)

set(NIC_CODEC_SOURCES
  src/liba52/bit_allocate.c src/liba52/bitstream2.c src/liba52/downmix2.c src/liba52/imdct.c src/liba52/parse2.c
  src/libdts/bitstream.c src/libdts/downmix.c src/libdts/parse.c
  src/libeac3/eac3dec.c
  src/libmlp/mlpdec.c
  src/libjoc/emdf.c src/libjoc/joc.c src/libjoc/oamd.c src/libjoc/ts_103420_tables.c
  src/mpg123/common.c src/mpg123/dct64_i386.c src/mpg123/decode_i386.c src/mpg123/interface.c
  src/mpg123/layer1.c src/mpg123/layer2.c src/mpg123/layer3.c src/mpg123/tabinit.c)
set(NIC_FILTER_SOURCES
  src/audio_detect.cpp src/m2audio_ac3.cpp src/m2audio_eac3.cpp src/m2audio_mlp.cpp src/m2audio_dts.cpp src/m2audio_lpcm.cpp src/m2audio_rawav.cpp src/mpasource.cpp
  src/AudioHeader.h src/audio_detect.h src/nic_compat.h src/nic_fopen.h)

add_library(NicAudio MODULE ${NIC_CODEC_SOURCES} ${NIC_FILTER_SOURCES} $<$<BOOL:${WIN32}>:src/Script.rc>)
target_include_directories(NicAudio PRIVATE "${AVISYNTH_INCLUDE_DIR}" src src/liba52 src/libdts src/libeac3 src/libmlp src/libjoc src/mpg123)
target_compile_definitions(NicAudio PRIVATE HAVE_CONFIG_H FPM_DEFAULT ASO_ZEROCHECK)
set_target_properties(NicAudio PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)

if(MSVC)
  target_compile_options(NicAudio PRIVATE /W3 /permissive- /utf-8
    /wd4244 /wd4305 /wd4311 /wd4018 /wd4267 /wd4996)   # legacy codec code: harmless narrowing warnings
  target_compile_definitions(NicAudio PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
  set_property(TARGET NicAudio PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # static CRT
else()
  target_compile_options(NicAudio PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-parentheses -Wno-misleading-indentation -Wno-unknown-pragmas -Wno-implicit-fallthrough -Wno-shift-negative-value)
  target_link_libraries(NicAudio PRIVATE m)
  if(MINGW)
    target_link_options(NicAudio PRIVATE -static -static-libgcc -static-libstdc++)
  endif()
endif()

# Command line tools (no AviSynth needed): nicdetect file...  /  jocdump [--dump|--calibrate] file.eac3
option(NICAUDIO_BUILD_TOOLS "Build the nicdetect and jocdump command line tools" OFF)
if(NICAUDIO_BUILD_TOOLS)
  set(NIC_TOOL_CODEC_SOURCES
    src/liba52/bit_allocate.c src/liba52/bitstream2.c src/liba52/downmix2.c src/liba52/imdct.c src/liba52/parse2.c
    src/libeac3/eac3dec.c
    src/libjoc/emdf.c src/libjoc/joc.c src/libjoc/oamd.c src/libjoc/ts_103420_tables.c)
  add_executable(nicdetect tests/nicdetect.cpp src/audio_detect.cpp ${NIC_TOOL_CODEC_SOURCES})
  add_executable(jocdump tests/jocdump.c ${NIC_TOOL_CODEC_SOURCES})
  foreach(t nicdetect jocdump)
    target_include_directories(${t} PRIVATE src src/liba52 src/libeac3 src/libjoc)
    target_compile_definitions(${t} PRIVATE HAVE_CONFIG_H)
    if(MSVC)
      target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
      target_link_libraries(${t} PRIVATE m)
    endif()
  endforeach()
endif()

if(NICAUDIO_BUILD_TESTS)
  find_library(AVISYNTH_LIBRARY NAMES avisynth AviSynth REQUIRED)
  add_executable(test_nicaudio tests/test_nicaudio.cpp)
  target_include_directories(test_nicaudio PRIVATE "${AVISYNTH_INCLUDE_DIR}")
  target_link_libraries(test_nicaudio PRIVATE "${AVISYNTH_LIBRARY}")
endif()
