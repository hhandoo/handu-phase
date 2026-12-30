# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Unit tests (Catch2 v3). Each core library has its own test file under tests/core/; platform
# layers have theirs under tests/platform/.

include(Catch)

# Shared test support for the project format: fixture projects and an in-memory file system
# with simulated crashes.
add_library(hp_test_project_support STATIC
    support/hp/test/memory_fs.hpp
    support/hp/test/project_fixtures.hpp
    support/memory_fs.cpp
    support/project_fixtures.cpp)
target_include_directories(hp_test_project_support PUBLIC support)
target_link_libraries(hp_test_project_support PUBLIC hp::project)
hp_target_defaults(hp_test_project_support)
set_target_properties(hp_test_project_support PROPERTIES FOLDER "tests")

add_executable(hp_core_tests
    core/support/fake_backend.hpp
    core/support/fake_scanner.hpp
    core/support/temp_dir.hpp
    core/support/test_nodes.hpp
    core/test_audio_format.cpp
    core/test_device_manager.cpp
    core/test_engine.cpp
    core/test_fuzz_smoke.cpp
    core/test_graph_controller.cpp
    core/test_latency.cpp
    core/test_meter.cpp
    core/test_peaks.cpp
    core/test_offline_render.cpp
    core/test_parallel_gate.cpp
    core/test_plugin_api.cpp
    core/test_project_autosave.cpp
    core/test_project_bundle.cpp
    core/test_project_bundle_path.cpp
    core/test_project_corpus.cpp
    core/test_project_document.cpp
    core/test_project_encoding.cpp
    core/test_project_json.cpp
    core/test_project_migrations.cpp
    core/test_render_determinism.cpp
    core/test_rt.cpp
    core/test_rtcheck.cpp
    core/test_scan_cache.cpp
    core/test_scan_driver.cpp
    core/test_scan_protocol.cpp
    core/test_sha256.cpp
    core/test_skeleton.cpp
    core/test_timing.cpp
    core/test_update.cpp
    fuzz/fuzz_targets.cpp
    fuzz/fuzz_targets.hpp)
target_include_directories(hp_core_tests PRIVATE core fuzz)
target_link_libraries(hp_core_tests PRIVATE hp::core hp_test_project_support Catch2::Catch2WithMain)
target_compile_definitions(hp_core_tests PRIVATE
    HP_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus")
# The tests exercise the operator-new interception layer when HP_RTCHECK is on (the default
# without sanitizers). Sanitizer builds use their own allocator, so the layer is left out there
# and those tests are skipped.
if(HP_RTCHECK)
    target_link_libraries(hp_core_tests PRIVATE hp::rtcheck_newdelete)
endif()
hp_target_defaults(hp_core_tests)
set_target_properties(hp_core_tests PROPERTIES FOLDER "tests")

# Test discovery runs the executable at test time (not at build time), so cross-compiled and
# sanitizer builds behave the same way.
catch_discover_tests(hp_core_tests
    DISCOVERY_MODE PRE_TEST
    TEST_PREFIX "core.")

if(TARGET hp::platform_win)
    add_executable(hp_platform_win_tests
        platform/test_platform_win.cpp
        platform/test_wasapi.cpp)
    # The WASAPI tests reach the stream's session-notification sink through the internal header.
    target_include_directories(hp_platform_win_tests PRIVATE core "${PROJECT_SOURCE_DIR}/src/platform/win/src")
    target_link_libraries(hp_platform_win_tests PRIVATE hp::platform_win hp::render Catch2::Catch2WithMain)
    target_compile_definitions(hp_platform_win_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    hp_target_defaults(hp_platform_win_tests)
    set_target_properties(hp_platform_win_tests PROPERTIES FOLDER "tests")
    catch_discover_tests(hp_platform_win_tests
        DISCOVERY_MODE PRE_TEST
        TEST_PREFIX "platform.win.")
endif()

# SEC-001 (a): the Windows UpdateProbe against a loopback server. The probe source is compiled
# here again with HP_UPDATE_PROBE_TESTING, which adds the loopback endpoint; the library that
# programs link (hp::update_probe_win) has no such entry point.
if(TARGET hp::update_probe_win)
    add_executable(hp_update_probe_tests
        "${PROJECT_SOURCE_DIR}/src/platform/win/src/update_probe.cpp"
        "${PROJECT_SOURCE_DIR}/src/platform/win/src/update_probe_internal.hpp"
        core/support/temp_dir.hpp
        platform/test_update_probe_win.cpp)
    target_include_directories(hp_update_probe_tests PRIVATE
        core
        "${PROJECT_SOURCE_DIR}/src/platform/win/include"
        "${PROJECT_SOURCE_DIR}/src/platform/win/src")
    target_link_libraries(hp_update_probe_tests PRIVATE
        hp::update hp::platform_fs winhttp ws2_32 Catch2::Catch2WithMain)
    target_compile_definitions(hp_update_probe_tests PRIVATE
        HP_UPDATE_PROBE_TESTING UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    hp_target_defaults(hp_update_probe_tests)
    set_target_properties(hp_update_probe_tests PROPERTIES FOLDER "tests")
    catch_discover_tests(hp_update_probe_tests
        DISCOVERY_MODE PRE_TEST
        TEST_PREFIX "platform.win.update."
        PROPERTIES TIMEOUT 120)
endif()

# hp-timing-harness event log and device-session helpers (the OS-free part of the harness, every
# platform).
add_executable(hp_timing_events_tests harness/test_timing_events.cpp harness/test_device_session.cpp)
target_link_libraries(hp_timing_events_tests PRIVATE hp_timing_events Catch2::Catch2WithMain)
hp_target_defaults(hp_timing_events_tests)
set_target_properties(hp_timing_events_tests PROPERTIES FOLDER "tests")
catch_discover_tests(hp_timing_events_tests
    DISCOVERY_MODE PRE_TEST
    TEST_PREFIX "tools.timing_events.")

# ---- test plugins -------------------------------------------------------------------------------
# Built from tests/plugins/test_plugins.cpp in several variants (see that file). They stand in for
# third-party plugins, so they do not get the /DEPENDENTLOADFLAG link option (HpHardening.cmake).

set(HP_TEST_PLUGIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/test_plugins")

function(hp_add_test_plugin name variant)
    add_library(${name} MODULE plugins/test_plugins.cpp)
    target_compile_definitions(${name} PRIVATE HP_TEST_VARIANT=${variant})
    target_link_libraries(${name} PRIVATE clap)
    set_target_properties(${name} PROPERTIES
        PREFIX ""
        SUFFIX ".clap"
        LIBRARY_OUTPUT_DIRECTORY "${HP_TEST_PLUGIN_DIR}"
        HP_NO_DEPENDENT_LOAD_FLAG ON
        FOLDER "tests/plugins")
    hp_target_defaults(${name})
endfunction()

# Static copies of some variants, linked straight into the adapter tests (no module loading).
function(hp_add_static_test_plugin name variant entry)
    add_library(${name} STATIC plugins/test_plugins.cpp)
    target_compile_definitions(${name} PRIVATE HP_TEST_VARIANT=${variant} HP_TEST_STATIC HP_TEST_ENTRY_NAME=${entry})
    target_link_libraries(${name} PRIVATE clap)
    set_target_properties(${name} PROPERTIES FOLDER "tests/plugins")
    hp_target_defaults(${name})
endfunction()

hp_add_test_plugin(hp_test_good 1)
hp_add_test_plugin(hp_test_crash 2)
hp_add_test_plugin(hp_test_hang 3)
hp_add_test_plugin(hp_test_slow 4)
hp_add_test_plugin(hp_test_badversion 5)
hp_add_test_plugin(hp_test_initfail 6)

hp_add_static_test_plugin(hp_test_good_static 1 hp_test_good_entry)
hp_add_static_test_plugin(hp_test_badversion_static 5 hp_test_badversion_entry)
hp_add_static_test_plugin(hp_test_initfail_static 6 hp_test_initfail_entry)
hp_add_static_test_plugin(hp_test_requests_static 8 hp_test_requests_entry)

# ---- CLAP adapter tests (every platform) ---------------------------------------------------------

add_executable(hp_plugin_clap_tests
    core/support/test_nodes.hpp
    plugin/test_clap_adapter.cpp)
target_include_directories(hp_plugin_clap_tests PRIVATE core)
target_link_libraries(hp_plugin_clap_tests PRIVATE
    hp::plugin_clap
    hp::core
    clap
    hp_test_good_static
    hp_test_badversion_static
    hp_test_initfail_static
    hp_test_requests_static
    Catch2::Catch2WithMain)
if(HP_RTCHECK)
    target_link_libraries(hp_plugin_clap_tests PRIVATE hp::rtcheck_newdelete)
    target_compile_definitions(hp_plugin_clap_tests PRIVATE HP_TEST_RTCHECK=1)
endif()
hp_target_defaults(hp_plugin_clap_tests)
set_target_properties(hp_plugin_clap_tests PROPERTIES FOLDER "tests")
catch_discover_tests(hp_plugin_clap_tests
    DISCOVERY_MODE PRE_TEST
    TEST_PREFIX "plugin.clap.")

# ---- scanner process tests (Windows) ------------------------------------------------------------

if(TARGET hp_scanner)
    # Planted-library fixtures: a dependency DLL built twice under one file name.
    add_library(hp_test_dep SHARED plugins/dep.cpp)
    target_compile_definitions(hp_test_dep PRIVATE "HP_TEST_DEP_MARKER=\"genuine\"")
    set_target_properties(hp_test_dep PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${HP_TEST_PLUGIN_DIR}/genuine"
        ARCHIVE_OUTPUT_DIRECTORY "${HP_TEST_PLUGIN_DIR}/genuine-lib"
        HP_NO_DEPENDENT_LOAD_FLAG ON
        FOLDER "tests/plugins")
    hp_target_defaults(hp_test_dep)

    add_library(hp_test_dep_planted SHARED plugins/dep.cpp)
    target_compile_definitions(hp_test_dep_planted PRIVATE "HP_TEST_DEP_MARKER=\"planted\"")
    set_target_properties(hp_test_dep_planted PROPERTIES
        OUTPUT_NAME "hp_test_dep"
        RUNTIME_OUTPUT_DIRECTORY "${HP_TEST_PLUGIN_DIR}/planted"
        ARCHIVE_OUTPUT_DIRECTORY "${HP_TEST_PLUGIN_DIR}/planted-lib"
        HP_NO_DEPENDENT_LOAD_FLAG ON
        FOLDER "tests/plugins")
    hp_target_defaults(hp_test_dep_planted)

    hp_add_test_plugin(hp_test_needsdep 7)
    target_link_libraries(hp_test_needsdep PRIVATE hp_test_dep)

    add_executable(hp_scanner_win_tests
        core/support/temp_dir.hpp
        platform/test_external_clap_win.cpp
        platform/test_scanner_win.cpp)
    target_include_directories(hp_scanner_win_tests PRIVATE core)
    target_link_libraries(hp_scanner_win_tests PRIVATE hp::platform_win hp::plugin_clap hp::core advapi32 shell32 Catch2::Catch2WithMain)
    target_compile_definitions(hp_scanner_win_tests PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        "HP_TEST_SCANNER_EXE=L\"$<TARGET_FILE:hp_scanner>\""
        "HP_TEST_PLUGIN_GOOD=L\"$<TARGET_FILE:hp_test_good>\""
        "HP_TEST_PLUGIN_CRASH=L\"$<TARGET_FILE:hp_test_crash>\""
        "HP_TEST_PLUGIN_HANG=L\"$<TARGET_FILE:hp_test_hang>\""
        "HP_TEST_PLUGIN_SLOW=L\"$<TARGET_FILE:hp_test_slow>\""
        "HP_TEST_PLUGIN_BADVERSION=L\"$<TARGET_FILE:hp_test_badversion>\""
        "HP_TEST_PLUGIN_INITFAIL=L\"$<TARGET_FILE:hp_test_initfail>\""
        "HP_TEST_PLUGIN_NEEDSDEP=L\"$<TARGET_FILE:hp_test_needsdep>\""
        "HP_TEST_DEP_GENUINE=L\"$<TARGET_FILE:hp_test_dep>\""
        "HP_TEST_DEP_PLANTED=L\"$<TARGET_FILE:hp_test_dep_planted>\"")
    add_dependencies(hp_scanner_win_tests
        hp_scanner hp_test_good hp_test_crash hp_test_hang hp_test_slow hp_test_badversion hp_test_initfail
        hp_test_needsdep hp_test_dep hp_test_dep_planted)
    hp_target_defaults(hp_scanner_win_tests)
    set_target_properties(hp_scanner_win_tests PROPERTIES FOLDER "tests")
    catch_discover_tests(hp_scanner_win_tests
        DISCOVERY_MODE PRE_TEST
        TEST_PREFIX "platform.win.scanner."
        PROPERTIES TIMEOUT 120)
endif()

# ---- fuzz targets ---------------------------------------------------------------------------------
# The decoders for scanner output and the scan cache have fuzz entry points in fuzz/fuzz_targets.cpp
# (ADR 0013 rule 2). hp_core_tests replays a fixed, seeded mutation run through them on every
# build. With HP_BUILD_FUZZERS=ON and a Clang-based compiler, coverage-guided libFuzzer
# executables are built as well. They compile the sources of hp_scan and hp_plugin_api again
# with coverage instrumentation, so the libraries themselves stay uninstrumented. Combine with
# HP_SANITIZERS=address,undefined on Linux.

option(HP_BUILD_FUZZERS "Build libFuzzer executables for the decoders (Clang or clang-cl)" OFF)
if(HP_BUILD_FUZZERS)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "HP_BUILD_FUZZERS needs Clang or clang-cl")
    endif()
    # The decoders and what they use: all of hp_scan and the UTF-8 helpers of hp_plugin_api.
    get_target_property(_hp_scan_dir hp_scan SOURCE_DIR)
    get_target_property(_hp_scan_files hp_scan SOURCES)
    set(_hp_fuzz_sources "${_hp_scan_dir}/plugin_api/src/types.cpp")
    foreach(file IN LISTS _hp_scan_files)
        if(file MATCHES "\\.cpp$")
            list(APPEND _hp_fuzz_sources "${_hp_scan_dir}/${file}")
        endif()
    endforeach()
    foreach(target_name scan_protocol scan_cache)
        add_executable(hp_fuzz_${target_name}
            fuzz/fuzz_targets.cpp
            fuzz/fuzz_targets.hpp
            fuzz/libfuzzer_${target_name}.cpp
            ${_hp_fuzz_sources})
        target_include_directories(hp_fuzz_${target_name} PRIVATE
            fuzz
            $<TARGET_PROPERTY:hp_scan,INTERFACE_INCLUDE_DIRECTORIES>
            $<TARGET_PROPERTY:hp_plugin_api,INTERFACE_INCLUDE_DIRECTORIES>)
        find_package(Threads REQUIRED)
        target_link_libraries(hp_fuzz_${target_name} PRIVATE Threads::Threads)
        target_compile_options(hp_fuzz_${target_name} PRIVATE -fsanitize=fuzzer)
        if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            # clang-cl links through lld-link, which does not take the driver flag. The libFuzzer
            # run-time is built for the static C run-time, so the executable uses it too (it
            # links no project library, only the sources above).
            target_link_libraries(hp_fuzz_${target_name} PRIVATE clang_rt.fuzzer-x86_64.lib)
            set_target_properties(hp_fuzz_${target_name} PROPERTIES
                MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
            execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:-print-resource-dir
                OUTPUT_VARIABLE _hp_clang_resource OUTPUT_STRIP_TRAILING_WHITESPACE)
            target_link_directories(hp_fuzz_${target_name} PRIVATE "${_hp_clang_resource}/lib/windows")
        else()
            target_link_options(hp_fuzz_${target_name} PRIVATE -fsanitize=fuzzer)
        endif()
        hp_target_defaults(hp_fuzz_${target_name})
        set_target_properties(hp_fuzz_${target_name} PROPERTIES FOLDER "tests/fuzz")
    endforeach()
endif()

# Project file-system layer of the platform being built, on the real file system (junction,
# symbolic link, hard link and path traversal matrix).
add_executable(hp_platform_fs_tests
    platform/support/links.cpp
    platform/support/links.hpp
    platform/test_bundle_fs.cpp)
target_include_directories(hp_platform_fs_tests PRIVATE platform)
target_link_libraries(hp_platform_fs_tests PRIVATE hp::platform_fs hp_test_project_support Catch2::Catch2WithMain)
if(WIN32)
    target_compile_definitions(hp_platform_fs_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
hp_target_defaults(hp_platform_fs_tests)
set_target_properties(hp_platform_fs_tests PROPERTIES FOLDER "tests")
catch_discover_tests(hp_platform_fs_tests
    DISCOVERY_MODE PRE_TEST
    TEST_PREFIX "platform.fs.")

# Kill test: a child process saves in a loop and is killed at random moments; the document must
# always be the old or the new one, never damaged. HP_KILL_TEST_ITERATIONS sets the number of
# kills (CI runs 1000).
add_executable(hp_kill_child kill/kill_child.cpp)
target_link_libraries(hp_kill_child PRIVATE hp::platform_fs hp_test_project_support)
hp_target_defaults(hp_kill_child)
set_target_properties(hp_kill_child PROPERTIES FOLDER "tests")
find_package(Python3 3.10 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME kill.project_save
        COMMAND Python3::Interpreter -I "${CMAKE_CURRENT_SOURCE_DIR}/kill/kill_test.py"
                "$<TARGET_FILE:hp_kill_child>" --iterations "${HP_KILL_TEST_ITERATIONS}")
    set_tests_properties(kill.project_save PROPERTIES TIMEOUT 3600 LABELS "kill")
else()
    message(STATUS "Python 3 not found: the kill test is built but not registered with ctest")
endif()

# Fuzz targets. With HP_FUZZ (clang) they link libFuzzer; otherwise they link a driver that
# replays the seed corpus plus a fixed number of random mutations, and run as ctest tests.
set(HP_FUZZ_TARGETS document json bundle_path update_response)
set(HP_FUZZ_CORPUS_document document)
set(HP_FUZZ_CORPUS_json document)
set(HP_FUZZ_CORPUS_bundle_path bundle_path)
set(HP_FUZZ_CORPUS_update_response update_response)
set(HP_FUZZ_LIBRARY_update_response hp::update)
if(HP_FUZZ AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "HP_FUZZ needs clang (libFuzzer)")
endif()
foreach(target IN LISTS HP_FUZZ_TARGETS)
    if(HP_FUZZ)
        add_executable(hp_fuzz_${target} fuzz/fuzz_${target}.cpp)
        target_compile_options(hp_fuzz_${target} PRIVATE -fsanitize=fuzzer)
        target_link_options(hp_fuzz_${target} PRIVATE -fsanitize=fuzzer)
    else()
        add_executable(hp_fuzz_${target} fuzz/fuzz_${target}.cpp fuzz/replay_main.cpp)
    endif()
    if(DEFINED HP_FUZZ_LIBRARY_${target})
        target_link_libraries(hp_fuzz_${target} PRIVATE ${HP_FUZZ_LIBRARY_${target}})
    else()
        target_link_libraries(hp_fuzz_${target} PRIVATE hp::project)
    endif()
    hp_target_defaults(hp_fuzz_${target})
    set_target_properties(hp_fuzz_${target} PROPERTIES FOLDER "tests/fuzz")
    set(corpus "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/${HP_FUZZ_CORPUS_${target}}")
    if(HP_FUZZ)
        add_test(NAME fuzz.${target} COMMAND hp_fuzz_${target} -runs=0 "${corpus}")
    else()
        add_test(NAME fuzz.${target} COMMAND hp_fuzz_${target} --mutate=20000 --seed=1 "${corpus}")
    endif()
    set_tests_properties(fuzz.${target} PROPERTIES TIMEOUT 600 LABELS "fuzz")
endforeach()

# hp-render command-line checks: a render must reproduce the recorded hash (tier 1), and the tool
# must refuse to replace an existing file without --force. The hashes are the ones recorded in
# core/test_offline_render.cpp for the same parameters.
set(HP_RENDER_CLI_IMPULSE_HASH "93a8e2172ed146fe")
set(HP_RENDER_CLI_MIX_HASH "8d49198daae069a6")
add_test(NAME tools.hp-render.impulse-hash
    COMMAND hp_render_cli --graph impulse --frames 4096 --format int16 --force --quiet
            --out "${CMAKE_CURRENT_BINARY_DIR}/hp_render_impulse.wav"
            --expect-hash ${HP_RENDER_CLI_IMPULSE_HASH})
add_test(NAME tools.hp-render.mix-workers-hash
    COMMAND hp_render_cli --graph mix --frames 48000 --workers 3 --block 1000 --force --quiet
            --out "${CMAKE_CURRENT_BINARY_DIR}/hp_render_mix.wav"
            --expect-hash ${HP_RENDER_CLI_MIX_HASH})
add_test(NAME tools.hp-render.refuses-overwrite
    COMMAND hp_render_cli --graph silence --frames 10 --quiet
            --out "${CMAKE_CURRENT_BINARY_DIR}/hp_render_impulse.wav")
set_tests_properties(tools.hp-render.refuses-overwrite PROPERTIES
    DEPENDS tools.hp-render.impulse-hash
    WILL_FAIL TRUE)
# A leftover FILE.partial belongs to someone: without --force it is not replaced either.
set(HP_RENDER_CLI_PARTIAL_OUT "${CMAKE_CURRENT_BINARY_DIR}/hp_render_partial.wav")
add_test(NAME tools.hp-render.partial-setup
    COMMAND ${CMAKE_COMMAND} -E rm -f "${HP_RENDER_CLI_PARTIAL_OUT}")
add_test(NAME tools.hp-render.partial-setup-touch
    COMMAND ${CMAKE_COMMAND} -E touch "${HP_RENDER_CLI_PARTIAL_OUT}.partial")
set_tests_properties(tools.hp-render.partial-setup tools.hp-render.partial-setup-touch PROPERTIES
    FIXTURES_SETUP hp_render_partial)
add_test(NAME tools.hp-render.refuses-partial-overwrite
    COMMAND hp_render_cli --graph silence --frames 10 --quiet --out "${HP_RENDER_CLI_PARTIAL_OUT}")
set_tests_properties(tools.hp-render.refuses-partial-overwrite PROPERTIES
    FIXTURES_REQUIRED hp_render_partial
    WILL_FAIL TRUE)
add_test(NAME tools.hp-render.output-files
    COMMAND ${CMAKE_COMMAND} "-DHP_RENDER=$<TARGET_FILE:hp_render_cli>"
            "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/hp_render_output"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cli/hp_render_output.cmake")
add_test(NAME tools.hp-render.usage-error COMMAND hp_render_cli --graph mix)
set_tests_properties(tools.hp-render.usage-error PROPERTIES WILL_FAIL TRUE)

# hp-timing-harness smoke checks with the simulated device (no audio device is opened): a run on
# an idle machine passes, and a run whose device thread stalls once fails with a late start, which
# the event log records. The period is long enough (21 ms) for a loaded test machine to keep up.
if(TARGET hp_timing_harness)
    set(HP_HARNESS_SIMULATE --simulate --runs 1 --seconds 2 --edits 4 --period 1024 --workers 1)
    add_test(NAME tools.hp-timing-harness.simulate COMMAND hp_timing_harness ${HP_HARNESS_SIMULATE})
    add_test(NAME tools.hp-timing-harness.simulate-stall
        COMMAND hp_timing_harness ${HP_HARNESS_SIMULATE} --simulate-stall 200)
    set_tests_properties(tools.hp-timing-harness.simulate-stall PROPERTIES
        PASS_REGULAR_EXPRESSION "late starts [1-9][0-9]*,.* -> FAIL")
    # The stalled run's late start appears in the event log, its summary and the CSV files.
    add_test(NAME tools.hp-timing-harness.events
        COMMAND ${CMAKE_COMMAND} "-DHP_TIMING_HARNESS=$<TARGET_FILE:hp_timing_harness>"
                "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/hp_timing_events"
                "-DARGS=${HP_HARNESS_SIMULATE};--simulate-stall;200"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/harness/hp_timing_events_files.cmake")
    # The device session on the simulated device: "mark x" and "quit" on standard input give a
    # CSV file with the header and the marker row; it needs --out and refuses timing-run options.
    add_test(NAME tools.hp-timing-harness.device-session
        COMMAND ${CMAKE_COMMAND} "-DHP_TIMING_HARNESS=$<TARGET_FILE:hp_timing_harness>"
                "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/hp_device_session"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/harness/hp_device_session.cmake")
    add_test(NAME tools.hp-timing-harness.device-session-usage
        COMMAND hp_timing_harness --device-session --simulate)
    add_test(NAME tools.hp-timing-harness.device-session-timing-option
        COMMAND hp_timing_harness --device-session --simulate --out unused.csv --runs 2)
    set_tests_properties(tools.hp-timing-harness.device-session-usage
                         tools.hp-timing-harness.device-session-timing-option PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(tools.hp-timing-harness.simulate tools.hp-timing-harness.simulate-stall
                         tools.hp-timing-harness.events tools.hp-timing-harness.device-session PROPERTIES
        TIMEOUT 60
        RUN_SERIAL TRUE)
endif()

# ---- UI tests (HP_BUILD_UI) ---------------------------------------------------------------------
# Qt Test, run on the offscreen platform with the software scene-graph back end so that no window
# appears and no GPU is needed. The executable sits next to handuphase.exe and the Qt libraries.

if(TARGET hp_ui)
    add_executable(hp_ui_tests ui/test_ui.cpp)
    target_link_libraries(hp_ui_tests PRIVATE hp_ui Qt6::Test)
    set_target_properties(hp_ui_tests PROPERTIES
        AUTOMOC ON
        RUNTIME_OUTPUT_DIRECTORY "${HP_UI_RUNTIME_DIR}"
        FOLDER "tests")
    hp_target_defaults(hp_ui_tests)
    hp_ui_deploy_runtime(hp_ui_tests)
    set(_hp_ui_test_functions
        renderListTimeline renderListCullsLanes renderListMeters frameStatistics
        placeholderSignalIsDeterministic engineFeedsMeters blockPacerCatchesUp muteAndSoloSilenceTracks
        accessibilityTree faderValueInterface layoutRoundTrip layoutCorruptFallsBack
        layoutUnknownVersionFallsBack layoutRejectedStateFallsBack layoutKeepsOtherScreens
        noticesPlaceholderAndFile openProjectShowsTracks denseViewScrollAndZoom denseViewFillsWindow
        frameRecorderKeepsNoSamplesOutsideRecording measureWritesReport
        updateSettingsFile updateQuestionIsNeutral updateTurnOnRunsOneCheck updateCheckNowWhileOff
        updateSwitchOffHidesResult aboutBoxNamesPackagedNotices pluginPathInputsAreIgnored)
    foreach(fn IN LISTS _hp_ui_test_functions)
        add_test(NAME ui.${fn} COMMAND hp_ui_tests ${fn})
        set_tests_properties(ui.${fn} PROPERTIES
            LABELS ui
            TIMEOUT 120
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
    endforeach()
endif()
