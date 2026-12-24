# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Windows platform layer: performance-counter clock, MMCSS thread registration, a worker pool
# for the render-plan scheduler, restricted library loading and the scanner process launcher.
# Core libraries never include this code; the dependency only goes from the platform layer to
# core.

add_library(hp_platform_win STATIC
    include/hp/platform/win/library.hpp
    include/hp/platform/win/process.hpp
    include/hp/platform/win/win.hpp
    src/library.cpp
    src/process.cpp
    src/win.cpp)
add_library(hp::platform_win ALIAS hp_platform_win)
target_include_directories(hp_platform_win PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(hp_platform_win
    PUBLIC
        hp::engine
        hp::scan
        hp::timing
    PRIVATE
        avrt)
target_compile_definitions(hp_platform_win PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00)
hp_target_defaults(hp_platform_win)
set_target_properties(hp_platform_win PROPERTIES FOLDER "platform")
