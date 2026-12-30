# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# hp-render output handling on the real file system:
#   cmake -DHP_RENDER=<hp-render executable> -DWORK=<scratch folder> -P hp_render_output.cmake
# A leftover FILE.partial that is a hard link to another file must not be written through with
# --force (the tool creates a new temporary file instead of truncating the old one); without
# --force a new output is created, an existing one is refused, and no temporary file is left. A
# FILE.partial that --force cannot remove is reported as such.

foreach(var HP_RENDER WORK)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "${var} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(out "${WORK}/out.wav")
set(victim "${WORK}/victim.txt")
set(content "must stay unchanged")

function(render expected_rc)
    execute_process(COMMAND "${HP_RENDER}" --graph silence --frames 10 --quiet ${ARGN} --out "${out}"
        RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
    if(NOT rc EQUAL expected_rc)
        message(FATAL_ERROR "hp-render ${ARGN}: exit code ${rc}, expected ${expected_rc}")
    endif()
endfunction()

function(expect_victim_unchanged what)
    file(READ "${victim}" now)
    if(NOT now STREQUAL content)
        message(FATAL_ERROR "${what}: the hard-linked file was written through")
    endif()
endfunction()

function(expect_no_partial what)
    if(EXISTS "${out}.partial")
        message(FATAL_ERROR "${what}: FILE.partial was left behind")
    endif()
endfunction()

# 1. --force with a hard-linked leftover FILE.partial.
file(WRITE "${victim}" "${content}")
file(CREATE_LINK "${victim}" "${out}.partial" RESULT link_rc)
if(NOT link_rc EQUAL 0)
    message(FATAL_ERROR "cannot create a hard link in ${WORK}: ${link_rc}")
endif()
render(0 --force)
expect_victim_unchanged("--force over a linked FILE.partial")
expect_no_partial("--force")
if(NOT EXISTS "${out}")
    message(FATAL_ERROR "--force: no output file")
endif()

# 2. --force with an output that is a hard link: the name is replaced, the other file kept.
file(REMOVE "${out}")
file(CREATE_LINK "${victim}" "${out}")
render(0 --force)
expect_victim_unchanged("--force over a linked output")

# 3. Without --force: a new output is created ...
file(REMOVE "${out}")
render(0)
expect_no_partial("new output")
if(NOT EXISTS "${out}")
    message(FATAL_ERROR "new output: no output file")
endif()

# 4. ... and an existing one, here a hard link, is refused and left alone.
file(REMOVE "${out}")
file(CREATE_LINK "${victim}" "${out}")
render(3)
expect_victim_unchanged("refused output")
expect_no_partial("refused output")

# 5. --force with a FILE.partial that cannot be removed (here a folder that is not empty): the
#    error says so, rather than asking for the --force that was given.
file(REMOVE "${out}")
file(WRITE "${out}.partial/keep.txt" "${content}")
execute_process(COMMAND "${HP_RENDER}" --graph silence --frames 10 --quiet --force --out "${out}"
    RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
if(rc EQUAL 0)
    message(FATAL_ERROR "--force over an unremovable FILE.partial: succeeded")
endif()
if(err MATCHES "use --force")
    message(FATAL_ERROR "--force over an unremovable FILE.partial: asks for --force: ${err}")
endif()
if(NOT err MATCHES "cannot remove the temporary file")
    message(FATAL_ERROR "--force over an unremovable FILE.partial: unexpected error: ${err}")
endif()
if(EXISTS "${out}")
    message(FATAL_ERROR "--force over an unremovable FILE.partial: an output file was written")
endif()

file(REMOVE_RECURSE "${WORK}")
