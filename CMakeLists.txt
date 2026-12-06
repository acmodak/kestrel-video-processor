cmake_minimum_required(VERSION 3.22)
project(kestrel VERSION 0.1.0 LANGUAGES C CXX)

# Kestrel: a real-time HDR video processor for Linux x86 with an Nvidia GPU.
# SPDX-License-Identifier: GPL-3.0-or-later

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(KESTREL_WITH_FFMPEG   "File player source (FFmpeg decode)"          ON)
option(KESTREL_WITH_ALSA     "Audio output for the file player (ALSA)"     ON)
option(KESTREL_WITH_X11      "Fullscreen X11 window output (with Kodi)"    ON)
option(KESTREL_WITH_DECKLINK "Blackmagic DeckLink capture (needs the SDK)" OFF)
option(KESTREL_WITH_TENSORRT "RIFE flow estimation with TensorRT"          OFF)
option(KESTREL_BUILD_TESTS   "Unit tests"                                  ON)

set(DECKLINK_SDK_DIR "" CACHE PATH "Path to the DeckLink SDK's Linux/include directory")

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(nlohmann_json 3.10 REQUIRED)

add_compile_options(-Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter)

# ---- core library: everything that needs no GPU or device --------------------
add_library(kestrel_core STATIC
  src/core/log.cpp
  src/core/settings.cpp
  src/core/color.cpp
  src/analysis/frame_stats.cpp
  src/analysis/peak_tracker.cpp
  src/analysis/bars.cpp
  src/geometry/placement.cpp
  src/geometry/warp_map.cpp
  src/interp/cadence.cpp
  src/interp/clock_sync.cpp
  src/interp/flow_cpu.cpp
  src/interp/flow.cpp
  src/io/cube_lut.cpp
  src/subs/tracks.cpp
  src/subs/subtitles.cpp
  src/control/projector.cpp
  src/control/pattern_gen.cpp
  src/osd/menu.cpp
  src/osd/osd_render.cpp
)
target_include_directories(kestrel_core PUBLIC src)
target_link_libraries(kestrel_core PUBLIC nlohmann_json::nlohmann_json Threads::Threads)

# Text subtitles (SRT, ASS, WebVTT) are drawn by libass. Without it, only image
# subtitles (PGS, DVD, DVB) are shown.
option(KESTREL_WITH_LIBASS "Text subtitles with libass" ON)
if(KESTREL_WITH_LIBASS)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBASS REQUIRED IMPORTED_TARGET libass>=0.15)
  target_link_libraries(kestrel_core PUBLIC PkgConfig::LIBASS)
  target_compile_definitions(kestrel_core PUBLIC KESTREL_WITH_LIBASS=1)
endif()

set(KESTREL_APP_SOURCES
  src/app/kestreld.cpp
  src/app/engine.cpp
  src/io/testpattern_source.cpp
  src/io/y4m_sink.cpp
  src/control/control_socket.cpp
)
set(KESTREL_APP_LIBS kestrel_core)
set(KESTREL_APP_DEFS)

# The engine needs the GPU pipeline (libplacebo on Vulkan).
if(TRUE)
  pkg_check_modules(PLACEBO REQUIRED IMPORTED_TARGET libplacebo>=6.338)
  pkg_check_modules(VULKAN  REQUIRED IMPORTED_TARGET vulkan)
  list(APPEND KESTREL_APP_SOURCES
    src/gpu/gpu_context.cpp
    src/gpu/analyzer.cpp
    src/gpu/synth.cpp
    src/gpu/warp_pass.cpp
    src/gpu/pipeline.cpp
    src/io/display_vk.cpp
  )
  list(APPEND KESTREL_APP_LIBS PkgConfig::PLACEBO PkgConfig::VULKAN)
  list(APPEND KESTREL_APP_DEFS KESTREL_WITH_GPU=1)
endif()

if(KESTREL_WITH_X11)
  pkg_check_modules(X11 REQUIRED IMPORTED_TARGET x11 xrandr)
  list(APPEND KESTREL_APP_SOURCES src/io/window_x11.cpp)
  list(APPEND KESTREL_APP_LIBS PkgConfig::X11)
  list(APPEND KESTREL_APP_DEFS KESTREL_WITH_X11=1)
endif()

if(KESTREL_WITH_FFMPEG)
  pkg_check_modules(LIBAV REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswresample)
  list(APPEND KESTREL_APP_SOURCES src/io/ffmpeg_source.cpp src/io/pl_libav_impl.c src/io/spdif.cpp)
  list(APPEND KESTREL_APP_LIBS PkgConfig::LIBAV)
  list(APPEND KESTREL_APP_DEFS KESTREL_WITH_FFMPEG=1)
  if(KESTREL_WITH_ALSA)
    pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
    list(APPEND KESTREL_APP_SOURCES src/io/audio_alsa.cpp)
    list(APPEND KESTREL_APP_LIBS PkgConfig::ALSA)
    list(APPEND KESTREL_APP_DEFS KESTREL_WITH_ALSA=1)
  endif()
endif()

if(KESTREL_WITH_DECKLINK)
  if(NOT EXISTS "${DECKLINK_SDK_DIR}/DeckLinkAPI.h")
    message(FATAL_ERROR "Set DECKLINK_SDK_DIR to the SDK's Linux/include directory")
  endif()
  list(APPEND KESTREL_APP_SOURCES src/io/decklink_source.cpp ${DECKLINK_SDK_DIR}/DeckLinkAPIDispatch.cpp)
  list(APPEND KESTREL_APP_DEFS KESTREL_WITH_DECKLINK=1)
  list(APPEND KESTREL_APP_LIBS ${CMAKE_DL_LIBS})
endif()

if(KESTREL_WITH_TENSORRT)
  find_package(CUDAToolkit REQUIRED)
  set(TENSORRT_DIR "" CACHE PATH "TensorRT install prefix (with include/ and lib/), if not in a system path")
  find_path(TENSORRT_INCLUDE NvInfer.h HINTS ${TENSORRT_DIR}/include REQUIRED)
  find_library(NVINFER nvinfer HINTS ${TENSORRT_DIR}/lib REQUIRED)
  list(APPEND KESTREL_APP_SOURCES src/interp/flow_tensorrt.cpp)
  list(APPEND KESTREL_APP_LIBS ${NVINFER} CUDA::cudart)
  list(APPEND KESTREL_APP_DEFS KESTREL_WITH_TENSORRT=1)
endif()

add_executable(kestreld ${KESTREL_APP_SOURCES})
target_link_libraries(kestreld PRIVATE ${KESTREL_APP_LIBS})
target_compile_definitions(kestreld PRIVATE ${KESTREL_APP_DEFS})
if(KESTREL_WITH_DECKLINK)
  target_include_directories(kestreld PRIVATE ${DECKLINK_SDK_DIR})
endif()
if(KESTREL_WITH_TENSORRT)
  target_include_directories(kestreld SYSTEM PRIVATE ${TENSORRT_INCLUDE})
endif()

install(TARGETS kestreld RUNTIME DESTINATION bin)
install(FILES config/kestrel.json DESTINATION /etc/kestrel)
install(FILES packaging/kestreld.service DESTINATION lib/systemd/system)

if(KESTREL_BUILD_TESTS)
  enable_testing()
  add_executable(kestrel_tests
    tests/test_main.cpp
    tests/test_color.cpp
    tests/test_peak_tracker.cpp
    tests/test_bars.cpp
    tests/test_cadence.cpp
    tests/test_placement.cpp
    tests/test_geometry.cpp
    tests/test_subtitles.cpp
    tests/test_projector.cpp
    tests/test_menu.cpp
    tests/test_calibration.cpp
    tests/test_flow.cpp
    tests/test_cube.cpp
    tests/test_settings.cpp
    tests/test_clock.cpp
  )
  target_link_libraries(kestrel_tests PRIVATE kestrel_core)
  add_test(NAME kestrel_tests COMMAND kestrel_tests)
endif()
