# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Third-party dependencies.
#
# Rules:
#   * Third-party source code is never committed to this repository. It is fetched at configure
#     time with FetchContent from the upstream repository.
#   * Every dependency is pinned to a full 40-hex commit. Tags are recorded in comments only.
#   * Every dependency is listed with its SPDX licence expression in docs/third-party.md.
#   * Offline builds: point FETCHCONTENT_SOURCE_DIR_<NAME> at a local checkout of the pinned
#     commit, typically from a git-ignored CMakeUserPresets.json. When the override is a git
#     checkout, its HEAD is checked against the pin and a mismatch stops the configure step
#     (set HP_ALLOW_UNPINNED_DEPENDENCIES=ON to downgrade that to a warning).
#
# Dependency names and their override variables:
#   Catch2         FETCHCONTENT_SOURCE_DIR_CATCH2
#   nlohmann_json  FETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON
#   clap           FETCHCONTENT_SOURCE_DIR_CLAP

include_guard(GLOBAL)
include(FetchContent)

option(HP_ALLOW_UNPINNED_DEPENDENCIES
    "Warn instead of failing when a local dependency override is not at the pinned commit" OFF)

set(FETCHCONTENT_QUIET ON)

# Catch2 v3.16.1 (BSL-1.0): unit-test framework.
set(HP_CATCH2_REPOSITORY "https://github.com/catchorg/Catch2.git")
set(HP_CATCH2_COMMIT "08092139210881f01a34e60c5f2fd6afa0ea4024")

# nlohmann/json v3.12.0 (MIT): JSON library.
set(HP_NLOHMANN_JSON_REPOSITORY "https://github.com/nlohmann/json.git")
set(HP_NLOHMANN_JSON_COMMIT "55f93686c01528224f448c19128836e7df245f72")

# CLAP 1.2.11 (MIT): plugin interface headers.
set(HP_CLAP_REPOSITORY "https://github.com/free-audio/clap.git")
set(HP_CLAP_COMMIT "e0657772aac32bb40ab383d9bc2e342ee77aab6a")

FetchContent_Declare(Catch2
    GIT_REPOSITORY "${HP_CATCH2_REPOSITORY}"
    GIT_TAG        "${HP_CATCH2_COMMIT}"
    SYSTEM
    EXCLUDE_FROM_ALL)

FetchContent_Declare(nlohmann_json
    GIT_REPOSITORY "${HP_NLOHMANN_JSON_REPOSITORY}"
    GIT_TAG        "${HP_NLOHMANN_JSON_COMMIT}"
    SYSTEM
    EXCLUDE_FROM_ALL)

# Only the CLAP headers are used. SOURCE_SUBDIR names a folder that does not exist, so that the
# upstream CMakeLists.txt (which enables C and adds install rules) is never run;
# hp_require_dependency(clap) defines the interface target itself.
FetchContent_Declare(clap
    GIT_REPOSITORY "${HP_CLAP_REPOSITORY}"
    GIT_TAG        "${HP_CLAP_COMMIT}"
    SOURCE_SUBDIR  "hp-headers-only"
    SYSTEM
    EXCLUDE_FROM_ALL)

# hp_check_dependency_pin(<name> <expected-commit>)
#   If FETCHCONTENT_SOURCE_DIR_<NAME> is set and points at a git checkout, checks that its HEAD is
#   the expected commit. Uses read-only git commands only.
function(hp_check_dependency_pin name expected)
    string(TOUPPER "${name}" _upper)
    set(_dir "${FETCHCONTENT_SOURCE_DIR_${_upper}}")
    if(NOT _dir)
        return()
    endif()
    if(NOT IS_DIRECTORY "${_dir}")
        message(FATAL_ERROR "FETCHCONTENT_SOURCE_DIR_${_upper} is not a directory: ${_dir}")
    endif()

    find_package(Git QUIET)
    if(NOT Git_FOUND)
        message(WARNING "${name}: git not found; cannot verify that the local override is at ${expected}")
        return()
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${_dir}" rev-parse --verify HEAD
        OUTPUT_VARIABLE _head
        RESULT_VARIABLE _result
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _result EQUAL 0)
        message(WARNING "${name}: local override is not a git checkout; cannot verify the pin ${expected}")
        return()
    endif()
    if(NOT _head STREQUAL expected)
        if(HP_ALLOW_UNPINNED_DEPENDENCIES)
            message(WARNING "${name}: local override is at ${_head}, expected ${expected}")
        else()
            message(FATAL_ERROR
                "${name}: local override is at ${_head}, expected the pinned commit ${expected}. "
                "Check out the pinned commit or set HP_ALLOW_UNPINNED_DEPENDENCIES=ON.")
        endif()
    else()
        message(STATUS "${name}: local override verified at pinned commit ${expected}")
    endif()
endfunction()

hp_check_dependency_pin(Catch2 "${HP_CATCH2_COMMIT}")
hp_check_dependency_pin(nlohmann_json "${HP_NLOHMANN_JSON_COMMIT}")
hp_check_dependency_pin(clap "${HP_CLAP_COMMIT}")

# Catch2 is needed only when tests are built. nlohmann_json and clap are declared here so that
# their pins live in one place; they are made available by the components that use them, through
# hp_require_dependency(<name>).
if(HP_BUILD_TESTS)
    set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
    set(CATCH_DEVELOPMENT_BUILD OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()

# hp_require_dependency(<name>)
#   Makes a declared dependency available (nlohmann_json or clap).
macro(hp_require_dependency name)
    if("${name}" STREQUAL "nlohmann_json")
        set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
        set(JSON_Install OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(nlohmann_json)
    elseif("${name}" STREQUAL "clap")
        if(NOT TARGET clap)
            FetchContent_MakeAvailable(clap)
            if(NOT EXISTS "${clap_SOURCE_DIR}/include/clap/clap.h")
                message(FATAL_ERROR "clap: include/clap/clap.h not found in ${clap_SOURCE_DIR}")
            endif()
            add_library(clap INTERFACE)
            target_include_directories(clap SYSTEM INTERFACE "${clap_SOURCE_DIR}/include")
        endif()
    else()
        message(FATAL_ERROR "hp_require_dependency: unknown dependency '${name}'")
    endif()
endmacro()

# Fetch every declared dependency even if no component uses it yet; lets CI check that all pins
# resolve.
option(HP_FETCH_ALL_DEPENDENCIES "Make every declared dependency available at configure time" OFF)
if(HP_FETCH_ALL_DEPENDENCIES)
    hp_require_dependency(nlohmann_json)
    hp_require_dependency(clap)
endif()
