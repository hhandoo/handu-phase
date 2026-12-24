# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Unit tests (Catch2 v3). Each core library has its own test file under tests/core/; platform
# layers have theirs under tests/platform/.

include(Catch)

add_executable(hp_core_tests
    core/support/test_nodes.hpp
    core/test_engine.cpp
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
        platform/test_platform_win.cpp)
    target_include_directories(hp_platform_win_tests PRIVATE core)
    target_link_libraries(hp_platform_win_tests PRIVATE hp::platform_win Catch2::Catch2WithMain)
    hp_target_defaults(hp_platform_win_tests)
    set_target_properties(hp_platform_win_tests PROPERTIES FOLDER "tests")
    catch_discover_tests(hp_platform_win_tests
        DISCOVERY_MODE PRE_TEST
        TEST_PREFIX "platform.win.")
endif()
