# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Verification of dependency source trees against their pinned commits. Used by
# cmake/Dependencies.cmake; kept separate (no FetchContent) so that the tests in tests/tools can
# run it in CMake script mode (cmake -P).
#
# hp_verify_dependency_tree(<name> <expected-commit> <dir> <what> <unverifiable>)
#   Checks that <dir> is a git checkout whose HEAD is <expected-commit> and whose working tree is
#   clean: no modified or staged tracked files and no untracked files (ignored files are allowed,
#   for example build output a tool left behind). <what> describes the tree in messages ("local
#   override", "fetched source").
#   A wrong commit or a dirty tree stops the configure step with FATAL_ERROR, or gives a WARNING
#   when HP_ALLOW_UNPINNED_DEPENDENCIES is ON.
#   A tree that cannot be verified (git missing, or not a git checkout) gives a WARNING when
#   <unverifiable> is WARNING, and is treated like a mismatch when it is FATAL_ERROR.
#   Only read-only git commands are run: rev-parse, and status with --no-optional-locks so that
#   git does not refresh the index file of the checked tree, and with core.fsmonitor cleared so
#   that a file-system monitor hook configured in the checked tree's own git configuration is not
#   run by the configure step.

include_guard(GLOBAL)

function(_hp_pin_problem name message_text)
    if(HP_ALLOW_UNPINNED_DEPENDENCIES)
        message(WARNING "${name}: ${message_text} (allowed by HP_ALLOW_UNPINNED_DEPENDENCIES)")
    else()
        message(FATAL_ERROR "${name}: ${message_text}. "
            "Restore the pinned commit and a clean tree, or set HP_ALLOW_UNPINNED_DEPENDENCIES=ON.")
    endif()
endfunction()

function(hp_verify_dependency_tree name expected dir what unverifiable)
    if(NOT IS_DIRECTORY "${dir}")
        message(FATAL_ERROR "${name}: the ${what} is not a directory: ${dir}")
    endif()

    if(NOT GIT_EXECUTABLE)
        find_package(Git QUIET)
    endif()
    if(NOT GIT_EXECUTABLE)
        set(_reason "git not found; cannot verify that the ${what} is at ${expected}")
        if(unverifiable STREQUAL "FATAL_ERROR")
            _hp_pin_problem("${name}" "${_reason}")
        else()
            message(WARNING "${name}: ${_reason}")
        endif()
        return()
    endif()

    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${dir}" rev-parse --show-toplevel
        OUTPUT_VARIABLE _toplevel
        RESULT_VARIABLE _result
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(_result EQUAL 0)
        # The directory must be the root of its own checkout, not a folder inside some other
        # repository (whose HEAD would say nothing about this tree).
        file(REAL_PATH "${dir}" _dir_real)
        file(REAL_PATH "${_toplevel}" _top_real)
        if(NOT _dir_real STREQUAL _top_real)
            set(_result 1)
        endif()
    endif()
    if(NOT _result EQUAL 0)
        set(_reason "the ${what} is not the root of a git checkout; cannot verify the pin ${expected}")
        if(unverifiable STREQUAL "FATAL_ERROR")
            _hp_pin_problem("${name}" "${_reason}")
        else()
            message(WARNING "${name}: ${_reason}")
        endif()
        return()
    endif()

    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${dir}" rev-parse --verify HEAD
        OUTPUT_VARIABLE _head
        RESULT_VARIABLE _result
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _result EQUAL 0)
        _hp_pin_problem("${name}" "the ${what} has no commit checked out; expected ${expected}")
        return()
    endif()
    if(NOT _head STREQUAL expected)
        _hp_pin_problem("${name}" "the ${what} is at ${_head}, expected the pinned commit ${expected}")
        return()
    endif()

    execute_process(
        COMMAND "${GIT_EXECUTABLE}" --no-optional-locks -c core.fsmonitor= -C "${dir}" status --porcelain
                --untracked-files=normal --ignore-submodules=none
        OUTPUT_VARIABLE _status
        RESULT_VARIABLE _result
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _result EQUAL 0)
        _hp_pin_problem("${name}" "cannot read the working-tree status of the ${what}")
        return()
    endif()
    if(NOT _status STREQUAL "")
        string(REGEX MATCHALL "[^\n]+" _entries "${_status}")
        list(LENGTH _entries _count)
        _hp_pin_problem("${name}"
            "the ${what} at ${expected} has ${_count} modified, staged or untracked path(s)")
        return()
    endif()

    message(STATUS "${name}: ${what} verified at pinned commit ${expected} (clean tree)")
endfunction()
