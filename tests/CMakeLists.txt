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
    core/support/test_nodes.hpp
    core/test_audio_format.cpp
    core/test_device_manager.cpp
    core/test_engine.cpp
    core/test_project_autosave.cpp
    core/test_project_bundle.cpp
    core/test_project_bundle_path.cpp
    core/test_project_corpus.cpp
    core/test_project_document.cpp
    core/test_project_encoding.cpp
    core/test_project_json.cpp
    core/test_project_migrations.cpp

    core/test_latency.cpp
    core/test_offline_render.cpp
    core/test_render_determinism.cpp
    core/test_rt.cpp
    core/test_rtcheck.cpp
    core/test_skeleton.cpp
    core/test_timing.cpp)
target_include_directories(hp_core_tests PRIVATE core)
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
    target_include_directories(hp_platform_win_tests PRIVATE core)
    target_link_libraries(hp_platform_win_tests PRIVATE hp::platform_win hp::render Catch2::Catch2WithMain)
    target_compile_definitions(hp_platform_win_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    hp_target_defaults(hp_platform_win_tests)
    set_target_properties(hp_platform_win_tests PROPERTIES FOLDER "tests")
    catch_discover_tests(hp_platform_win_tests
        DISCOVERY_MODE PRE_TEST
        TEST_PREFIX "platform.win.")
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
set(HP_FUZZ_TARGETS document json bundle_path)
set(HP_FUZZ_CORPUS_document document)
set(HP_FUZZ_CORPUS_json document)
set(HP_FUZZ_CORPUS_bundle_path bundle_path)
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
    target_link_libraries(hp_fuzz_${target} PRIVATE hp::project)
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
add_test(NAME tools.hp-render.usage-error COMMAND hp_render_cli --graph mix)
set_tests_properties(tools.hp-render.usage-error PROPERTIES WILL_FAIL TRUE)
