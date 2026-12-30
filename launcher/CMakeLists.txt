# The launcher: a program of its own, for the console (ps5/toolchain.cmake) and, for tests, for a computer.
# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.24)
project(racrs_launcher LANGUAGES C CXX)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(PS5_SDL_DIR "$ENV{PS5_SDL_DIR}" CACHE PATH "SDL 3.4.18 with patches/sdl.patch")

# The games' toolchain turns SDL's 2D drawing off, which they do not use; here it is what draws. Set after project(), so
# the toolchain's word does not come back, and before SDL reads it.
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_RENDER ON CACHE BOOL "" FORCE)
set(SDL_RENDER_VULKAN ON CACHE BOOL "" FORCE)
foreach(off GPU CAMERA AUDIO)
  set(SDL_${off} OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("${PS5_SDL_DIR}" sdl EXCLUDE_FROM_ALL)
if(PS5)
  # SDL's CMake asks for its Vulkan drawing on the systems it knows only.
  target_compile_definitions(SDL3-static PRIVATE SDL_VIDEO_RENDER_VULKAN=1)
endif()

# The secure connection of the updates: the version OpenRAC uses.
include(FetchContent)
FetchContent_Declare(mbedtls
  URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2
  URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b)
foreach(off ENABLE_PROGRAMS ENABLE_TESTING MBEDTLS_FATAL_WARNINGS USE_SHARED_MBEDTLS_LIBRARY)
  set(${off} OFF CACHE BOOL "" FORCE)
endforeach()
set(MBEDTLS_USER_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/src/tls_config.h" CACHE FILEPATH "" FORCE)
FetchContent_MakeAvailable(mbedtls)

# 7-Zip's own small reader (public domain), for texture packs.
add_library(racrs_lzma STATIC third_party/lzma/7zAlloc.c third_party/lzma/7zArcIn.c third_party/lzma/7zBuf.c third_party/lzma/7zCrc.c third_party/lzma/7zCrcOpt.c
  third_party/lzma/7zStream.c third_party/lzma/CpuArch.c third_party/lzma/LzmaDec.c third_party/lzma/Lzma2Dec.c third_party/lzma/7zDec.c third_party/lzma/Bcj2.c
  third_party/lzma/Bra.c third_party/lzma/Bra86.c third_party/lzma/Delta.c)
add_library(racrs_launcher_core STATIC src/net.cpp src/update.cpp src/json.cpp src/digest.cpp src/files.cpp src/library.cpp src/jobs.cpp src/install.cpp src/packs.cpp)
target_include_directories(racrs_launcher_core PUBLIC src)
target_compile_options(racrs_launcher_core PRIVATE -Wall -Wextra)
target_link_libraries(racrs_launcher_core PRIVATE mbedtls racrs_lzma)
add_library(racrs_launcher_ui STATIC src/draw.cpp src/art.cpp src/app.cpp)
target_link_libraries(racrs_launcher_ui PUBLIC racrs_launcher_core SDL3::SDL3-static)
target_compile_options(racrs_launcher_ui PRIVATE -Wall -Wextra)
add_executable(racrs-launcher src/main.cpp)
target_link_libraries(racrs-launcher PRIVATE racrs_launcher_ui)
if(NOT PS5)
  target_sources(racrs-launcher PRIVATE src/host_mock.cpp)
  find_package(Threads REQUIRED)
  target_link_libraries(racrs_launcher_core PUBLIC Threads::Threads)
  add_executable(racrs-launcher-test tests/core.cpp src/host_mock.cpp)
  target_link_libraries(racrs-launcher-test PRIVATE racrs_launcher_core)
endif()
