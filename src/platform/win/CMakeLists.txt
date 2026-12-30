# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Windows platform layer: performance-counter clock, MMCSS thread registration, a worker pool
# for the render-plan scheduler, the WASAPI audio back end, the project file-system layer with
# AtomicFile (MoveFileExW with MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH), restricted
# library loading and the scanner process launcher. Core libraries never include this code; the
# dependency only goes from the platform layer to core.

add_library(hp_platform_win STATIC
    include/hp/platform/win/library.hpp
    include/hp/platform/win/process.hpp
    include/hp/platform/win/wasapi.hpp
    include/hp/platform/win/win.hpp
    src/bundle_fs.cpp
    src/library.cpp
    src/process.cpp
    src/wasapi_backend.cpp
    src/wasapi_internal.hpp
    src/wasapi_stream.cpp
    src/win.cpp)
add_library(hp::platform_win ALIAS hp_platform_win)
target_include_directories(hp_platform_win PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(hp_platform_win
    PUBLIC
        hp::engine
        hp::scan
        hp::timing
        hp::audio
        hp::platform_api
    PRIVATE
        avrt
        bcrypt
        ole32)
target_compile_definitions(hp_platform_win PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00)
hp_target_defaults(hp_platform_win)
set_target_properties(hp_platform_win PROPERTIES FOLDER "platform")

# The update check's network probe (ADR 0012) is a library of its own so that only the program
# that offers the check links WinHTTP: the scanner, the plugin host, the renderer and the
# command-line tools never do. Tests compile src/update_probe.cpp again with
# HP_UPDATE_PROBE_TESTING to reach a loopback server (tests/CMakeLists.txt).
add_library(hp_update_probe_win STATIC
    include/hp/platform/win/update_probe.hpp
    src/update_probe.cpp
    src/update_probe_internal.hpp)
add_library(hp::update_probe_win ALIAS hp_update_probe_win)
target_include_directories(hp_update_probe_win PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(hp_update_probe_win
    PUBLIC
        hp::update
    PRIVATE
        winhttp)
target_compile_definitions(hp_update_probe_win PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00)
hp_target_defaults(hp_update_probe_win)
set_target_properties(hp_update_probe_win PROPERTIES FOLDER "platform")
