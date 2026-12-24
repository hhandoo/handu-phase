# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Unit tests (Catch2 v3). Each core library has its own test file under tests/core/; platform
# layers have theirs under tests/platform/.

include(Catch)

add_executable(hp_core_tests
    core/support/fake_backend.hpp
    core/support/test_nodes.hpp
    core/test_audio_format.cpp
    core/test_device_manager.cpp
    core/test_engine.cpp
    core/test_latency.cpp
    core/test_offline_render.cpp
    core/test_render_determinism.cpp
    core/test_rt.cpp
    core/test_rtcheck.cpp
    core/test_skeleton.cpp
    core/test_timing.cpp)
target_include_directories(hp_core_tests PRIVATE core)
target_link_libraries(hp_core_tests PRIVATE hp::core Catch2::Catch2WithMain)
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
