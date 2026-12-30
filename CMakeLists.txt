# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors

cmake_minimum_required(VERSION 3.28...4.5)

project(handuPHASE
    VERSION 0.0.0
    DESCRIPTION "Cross-platform, open-source music production application"
    LANGUAGES CXX)

if(PROJECT_SOURCE_DIR STREQUAL PROJECT_BINARY_DIR)
    message(FATAL_ERROR "In-source builds are not supported. Use a preset, for example: cmake --preset win-msvc-debug")
endif()

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

# ---------------------------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------------------------
option(HP_BUILD_TESTS "Build the unit tests" ${PROJECT_IS_TOP_LEVEL})
option(HP_WARNINGS_AS_ERRORS "Treat compiler warnings in handuPHASE targets as errors" ON)
option(HP_HARDENING "Enable compiler and linker hardening flags" ON)
set(HP_SANITIZERS "" CACHE STRING
    "Semicolon-separated sanitizers to enable: address, undefined, thread (empty for none)")
option(HP_FUZZ "Build the fuzz targets as libFuzzer binaries (clang only); otherwise they are built as corpus-replay tests" OFF)
option(HP_BUILD_UI "Build the Qt user interface (Windows; needs Qt 6 through CMAKE_PREFIX_PATH)" OFF)
set(HP_KILL_TEST_ITERATIONS "100" CACHE STRING
    "Number of kills in the project-saving kill test run by ctest")

# ---------------------------------------------------------------------------------------------
# Global language settings
# ---------------------------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# The code base does not use C++20 modules; skip dependency scanning for them.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(HpSanitizers)
include(HpHardening)
include(HpWarnings)

# Hardening and sanitizer flags are applied to everything in the build, third-party code
# included, so that every object linked into a binary is built the same way. Warning flags are
# applied only to handuPHASE targets (see hp_target_defaults in cmake/HpWarnings.cmake).
hp_apply_sanitizers()
hp_apply_hardening()

# Fuzz builds instrument every target for coverage; the fuzz executables add the libFuzzer
# run-time (tests/CMakeLists.txt).
if(HP_FUZZ)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR MSVC)
        message(FATAL_ERROR "HP_FUZZ needs clang with libFuzzer (not clang-cl or another compiler)")
    endif()
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

include(Dependencies)
if(HP_BUILD_UI)
    include(HpQt)
endif()

if(HP_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(src/core)
add_subdirectory(src/platform/common)

# hp::platform_fs is the project file-system layer of the platform being built.
add_library(hp_platform_fs INTERFACE)
add_library(hp::platform_fs ALIAS hp_platform_fs)
if(WIN32)
    add_subdirectory(src/platform/win)
    target_link_libraries(hp_platform_fs INTERFACE hp::platform_win)
elseif(UNIX)
    add_subdirectory(src/platform/posix)
    target_link_libraries(hp_platform_fs INTERFACE hp::platform_posix)
endif()

add_subdirectory(src/plugin/clap)

if(WIN32)
    add_subdirectory(src/scanner)
endif()

add_subdirectory(src/tools)

if(HP_BUILD_UI)
    add_subdirectory(src/ui)
endif()

if(HP_BUILD_TESTS)
    add_subdirectory(tests)
endif()
