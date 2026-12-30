# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Core libraries. Core code uses the C++20 standard library and compiler intrinsics only: no
# operating-system headers and no UI toolkit. Platform code lives outside src/core.

# hp_add_core_library(<short-name> SOURCES <files...> [DEPENDS <targets...>])
#   Creates the static library hp_<short-name> with the alias hp::<short-name>, the public
#   include directory <short-name>/include and the project's target defaults.
function(hp_add_core_library short_name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "SOURCES;DEPENDS")
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "hp_add_core_library(${short_name}): unexpected arguments ${ARG_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT ARG_SOURCES)
        message(FATAL_ERROR "hp_add_core_library(${short_name}): SOURCES is required")
    endif()

    set(target hp_${short_name})
    add_library(${target} STATIC ${ARG_SOURCES})
    add_library(hp::${short_name} ALIAS ${target})
    target_include_directories(${target} PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/${short_name}/include>")
    if(ARG_DEPENDS)
        target_link_libraries(${target} PUBLIC ${ARG_DEPENDS})
    endif()
    hp_target_defaults(${target})
    set_target_properties(${target} PROPERTIES FOLDER "core")
endfunction()

find_package(Threads REQUIRED)

hp_add_core_library(rt
    SOURCES
        rt/include/hp/rt/callback_gate.hpp
        rt/include/hp/rt/cpu.hpp
        rt/include/hp/rt/epoch.hpp
        rt/include/hp/rt/fixed_pool.hpp
        rt/include/hp/rt/fpenv.hpp
        rt/include/hp/rt/mpsc_queue.hpp
        rt/include/hp/rt/rt.hpp
        rt/include/hp/rt/spsc_ring.hpp
        rt/src/epoch.cpp
        rt/src/rt.cpp
    DEPENDS
        Threads::Threads)

hp_add_core_library(rtcheck
    SOURCES
        rtcheck/include/hp/rtcheck/rtcheck.hpp
        rtcheck/src/rtcheck.cpp)

# Replacement global operator new/delete that reports allocations made on real-time threads.
# It is an object library so that only executables that ask for it (by linking
# hp::rtcheck_newdelete) get the replacement; libraries never carry it. HP_RTCHECK tells the
# project's executables (currently the core tests) whether to link it. It is on by default in
# every build without sanitizers and cannot be combined with them, because sanitizers install
# their own allocator.
if(HP_SANITIZERS)
    set(_hp_rtcheck_default OFF)
else()
    set(_hp_rtcheck_default ON)
endif()
option(HP_RTCHECK "Link the real-time allocation checker into executables" ${_hp_rtcheck_default})
if(HP_RTCHECK AND HP_SANITIZERS)
    message(FATAL_ERROR "HP_RTCHECK cannot be combined with HP_SANITIZERS: the sanitizers replace operator new")
endif()

add_library(hp_rtcheck_newdelete OBJECT rtcheck/src/new_delete.cpp)
add_library(hp::rtcheck_newdelete ALIAS hp_rtcheck_newdelete)
target_link_libraries(hp_rtcheck_newdelete PUBLIC hp::rtcheck)
hp_target_defaults(hp_rtcheck_newdelete)
set_target_properties(hp_rtcheck_newdelete PROPERTIES FOLDER "core")

hp_add_core_library(timing
    SOURCES
        timing/include/hp/timing/timing.hpp
        timing/src/timing.cpp
    DEPENDS
        hp::rt)

hp_add_core_library(engine
    SOURCES
        engine/include/hp/engine/delay_line.hpp
        engine/include/hp/engine/engine.hpp
        engine/include/hp/engine/graph.hpp
        engine/include/hp/engine/graph_controller.hpp
        engine/include/hp/engine/latency.hpp
        engine/include/hp/engine/meter.hpp
        engine/include/hp/engine/node.hpp
        engine/include/hp/engine/parallel_gate.hpp
        engine/include/hp/engine/render_plan.hpp
        engine/include/hp/engine/worker_pool.hpp
        engine/include/hp/engine/xrun.hpp
        engine/src/delay_line.cpp
        engine/src/engine.cpp
        engine/src/graph.cpp
        engine/src/graph_controller.cpp
        engine/src/latency.cpp
        engine/src/meter.cpp
        engine/src/parallel_gate.cpp
        engine/src/render_plan.cpp
        engine/src/worker_pool.cpp
        engine/src/xrun.cpp
    DEPENDS
        hp::rt
        hp::rtcheck)

# Multi-resolution waveform peak cache for the timeline view.
hp_add_core_library(peaks
    SOURCES
        peaks/include/hp/peaks/peak_cache.hpp
        peaks/src/peak_cache.cpp)

# Format-neutral plugin interface, placeholder and the graph node that runs a plugin.
hp_add_core_library(plugin_api
    SOURCES
        plugin_api/include/hp/plugin_api/events.hpp
        plugin_api/include/hp/plugin_api/instance.hpp
        plugin_api/include/hp/plugin_api/placeholder.hpp
        plugin_api/include/hp/plugin_api/plugin_host.hpp
        plugin_api/include/hp/plugin_api/plugin_node.hpp
        plugin_api/include/hp/plugin_api/types.hpp
        plugin_api/src/placeholder.cpp
        plugin_api/src/plugin_host.cpp
        plugin_api/src/plugin_node.cpp
        plugin_api/src/types.cpp
    DEPENDS
        hp::engine
        hp::rt)

# Application side of plugin scanning: the scanner protocol, the scan cache and fingerprints,
# and the scan driver that talks to a scanner process through an abstract channel.
hp_add_core_library(scan
    SOURCES
        scan/include/hp/scan/cache.hpp
        scan/include/hp/scan/fingerprint.hpp
        scan/include/hp/scan/protocol.hpp
        scan/include/hp/scan/scanner.hpp
        scan/include/hp/scan/sha256.hpp
        scan/include/hp/scan/wire.hpp
        scan/src/cache.cpp
        scan/src/fingerprint.cpp
        scan/include/hp/scan/detail/info_codec.hpp
        scan/src/protocol.cpp
        scan/src/scanner.cpp
        scan/src/sha256.cpp
        scan/src/wire.cpp
    DEPENDS
        hp::plugin_api
        Threads::Threads)

# Audio device abstraction (back-end interface, device manager, sample formats, WAV encoding).
# The operating-system back ends live under src/platform and implement its interfaces.
hp_add_core_library(audio
    SOURCES
        audio/include/hp/audio/device.hpp
        audio/include/hp/audio/device_manager.hpp
        audio/include/hp/audio/engine_callback.hpp
        audio/include/hp/audio/sample_format.hpp
        audio/include/hp/audio/wav.hpp
        audio/src/device.cpp
        audio/src/device_manager.cpp
        audio/src/engine_callback.cpp
        audio/src/sample_format.cpp
        audio/src/wav.cpp
    DEPENDS
        hp::engine
        Threads::Threads)

# Built-in deterministic nodes, graph presets and the offline renderer behind hp-render.
hp_add_core_library(render
    SOURCES
        render/include/hp/render/nodes.hpp
        render/include/hp/render/offline.hpp
        render/src/nodes.cpp
        render/src/offline.cpp
    DEPENDS
        hp::engine
        hp::audio)

# Project format and persistence (ADR 0006): bounded JSON decoding, the canonical document, schema
# migrations, bundle paths, the save and recovery procedures and autosave. File access goes
# through hp::project::IBundleFileSystem, which the platform layers implement.
hp_require_dependency(nlohmann_json)

hp_add_core_library(project
    SOURCES
        project/include/hp/project/autosave.hpp
        project/include/hp/project/bundle.hpp
        project/include/hp/project/bundle_path.hpp
        project/include/hp/project/document.hpp
        project/include/hp/project/encoding.hpp
        project/include/hp/project/file_system.hpp
        project/include/hp/project/json.hpp
        project/include/hp/project/limits.hpp
        project/include/hp/project/migrations.hpp
        project/include/hp/project/model.hpp
        project/include/hp/project/sha256.hpp
        project/src/autosave.cpp
        project/src/bundle.cpp
        project/src/bundle_path.cpp
        project/src/document.cpp
        project/src/encoding.cpp
        project/src/file_system.cpp
        project/src/json.cpp
        project/src/migrations.cpp
        project/src/model.cpp
        project/src/sha256.cpp
    DEPENDS
        nlohmann_json::nlohmann_json
        Threads::Threads)
# Every conversion from a JSON value is explicit (get<T>()), never implicit.
target_compile_definitions(hp_project PUBLIC JSON_USE_IMPLICIT_CONVERSIONS=0)
target_compile_definitions(hp_project PRIVATE HP_VERSION_STRING="${PROJECT_VERSION}")

# Update check (ADR 0012): release-tag parsing, the strict latest-release decoder, the
# once-per-start and once-a-day policy, the two-value local state and the check itself. The
# network request goes through an IUpdateProbe that only the platform layer implements.
hp_add_core_library(update
    SOURCES
        update/include/hp/update/checker.hpp
        update/include/hp/update/endpoint.hpp
        update/include/hp/update/policy.hpp
        update/include/hp/update/response.hpp
        update/include/hp/update/state.hpp
        update/include/hp/update/version.hpp
        update/src/checker.cpp
        update/src/endpoint.cpp
        update/src/policy.cpp
        update/src/response.cpp
        update/src/state.cpp
        update/src/version.cpp
    DEPENDS
        hp::project
        Threads::Threads)
target_compile_definitions(hp_update PRIVATE HP_VERSION_STRING="${PROJECT_VERSION}")

# Convenience target that pulls in every core library.
add_library(hp_core INTERFACE)
add_library(hp::core ALIAS hp_core)
target_link_libraries(hp_core INTERFACE
    hp::rt hp::rtcheck hp::timing hp::engine hp::peaks hp::plugin_api hp::scan hp::audio hp::render
    hp::project hp::update)
