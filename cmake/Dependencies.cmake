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
#     checkout, its HEAD is checked against the pin and its working tree must be clean (no
#     modified, staged or untracked files); a mismatch or a dirty tree stops the configure step
#     (set HP_ALLOW_UNPINNED_DEPENDENCIES=ON to downgrade that to a warning).
#   * Fetched dependencies are checked the same way after FetchContent has cloned them.
#   * HP_FETCH_ALL_DEPENDENCIES=ON makes every declared dependency available and verifies every
#     pin; an override that cannot be verified (not a git checkout) then stops the configure step.
#
# Dependency names and their override variables:
#   Catch2         FETCHCONTENT_SOURCE_DIR_CATCH2
#   nlohmann_json  FETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON
#   clap           FETCHCONTENT_SOURCE_DIR_CLAP

include_guard(GLOBAL)
include(FetchContent)
include(HpDependencyPins)

option(HP_ALLOW_UNPINNED_DEPENDENCIES
    "Warn instead of failing when a dependency tree is not at the pinned commit or not clean" OFF)
# Fetch every declared dependency even if no component uses it yet, and verify every pin; CI
# runs one configure with this ON so that all pins are resolved and checked.
option(HP_FETCH_ALL_DEPENDENCIES
    "Make every declared dependency available at configure time and verify its pin" OFF)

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
#   If FETCHCONTENT_SOURCE_DIR_<NAME> is set, checks the local override before anything uses it:
#   it must be the root of a git checkout at the expected commit with a clean working tree
#   (hp_verify_dependency_tree in HpDependencyPins.cmake). An override that is not a git checkout
#   gives a warning, or stops the configure step when HP_FETCH_ALL_DEPENDENCIES is ON, because
#   that option exists to prove every pin.
function(hp_check_dependency_pin name expected)
    string(TOUPPER "${name}" _upper)
    set(_dir "${FETCHCONTENT_SOURCE_DIR_${_upper}}")
    if(NOT _dir)
        return()
    endif()
    if(HP_FETCH_ALL_DEPENDENCIES)
        set(_unverifiable FATAL_ERROR)
    else()
        set(_unverifiable WARNING)
    endif()
    hp_verify_dependency_tree("${name}" "${expected}" "${_dir}" "local override" ${_unverifiable})
endfunction()

# hp_check_fetched_pin(<name> <expected-commit>)
#   After FetchContent_MakeAvailable(<name>): if the source was fetched (no local override),
#   checks that the clone FetchContent made is at the expected commit with a clean tree. A fetched
#   tree is always a git clone, so a tree that cannot be verified stops the configure step.
function(hp_check_fetched_pin name expected)
    string(TOUPPER "${name}" _upper)
    if(FETCHCONTENT_SOURCE_DIR_${_upper})
        return()  # checked by hp_check_dependency_pin before use
    endif()
    string(TOLOWER "${name}" _lower)
    hp_verify_dependency_tree("${name}" "${expected}" "${${_lower}_SOURCE_DIR}" "fetched source"
        FATAL_ERROR)
endfunction()

hp_check_dependency_pin(Catch2 "${HP_CATCH2_COMMIT}")
hp_check_dependency_pin(nlohmann_json "${HP_NLOHMANN_JSON_COMMIT}")
hp_check_dependency_pin(clap "${HP_CLAP_COMMIT}")

# Catch2 is needed only when tests are built (or when every dependency is requested).
# nlohmann_json and clap are declared here so that their pins live in one place; they are made
# available by the components that use them, through hp_require_dependency(<name>).
if(HP_BUILD_TESTS OR HP_FETCH_ALL_DEPENDENCIES)
    set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
    set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
    set(CATCH_DEVELOPMENT_BUILD OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(Catch2)
    hp_check_fetched_pin(Catch2 "${HP_CATCH2_COMMIT}")
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()

# hp_require_dependency(<name>)
#   Makes a declared dependency available (nlohmann_json or clap).
macro(hp_require_dependency name)
    if("${name}" STREQUAL "nlohmann_json")
        set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
        set(JSON_Install OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(nlohmann_json)
        hp_check_fetched_pin(nlohmann_json "${HP_NLOHMANN_JSON_COMMIT}")
    elseif("${name}" STREQUAL "clap")
        if(NOT TARGET clap)
            FetchContent_MakeAvailable(clap)
            hp_check_fetched_pin(clap "${HP_CLAP_COMMIT}")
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

if(HP_FETCH_ALL_DEPENDENCIES)
    hp_require_dependency(nlohmann_json)
    hp_require_dependency(clap)
    message(STATUS "handuPHASE: HP_FETCH_ALL_DEPENDENCIES: every declared dependency is available "
        "and its pin verified")
endif()
