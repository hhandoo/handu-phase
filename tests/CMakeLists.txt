# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Unit tests (Catch2 v3). Each core library has its own test file under tests/core/; platform
# layers have theirs under tests/platform/.

include(Catch)

add_executable(hp_core_tests
    core/support/fake_scanner.hpp
    core/support/temp_dir.hpp
    core/support/test_nodes.hpp
    core/test_engine.cpp
    core/test_fuzz_smoke.cpp
    core/test_plugin_api.cpp
    core/test_render_determinism.cpp
    core/test_rt.cpp
    core/test_rtcheck.cpp
    core/test_scan_cache.cpp
    core/test_scan_driver.cpp
    core/test_scan_protocol.cpp
    core/test_sha256.cpp
    core/test_skeleton.cpp
    core/test_timing.cpp
    fuzz/fuzz_targets.cpp
    fuzz/fuzz_targets.hpp)
target_include_directories(hp_core_tests PRIVATE core fuzz)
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
        platform/test_scanner_win.cpp)
    target_include_directories(hp_scanner_win_tests PRIVATE core)
    target_link_libraries(hp_scanner_win_tests PRIVATE hp::platform_win hp::plugin_clap hp::core shell32 Catch2::Catch2WithMain)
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
