# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# hp-timing-harness --device-session with the simulated device (no audio device is opened):
#   cmake -DHP_TIMING_HARNESS=<hp-timing-harness executable> -DWORK=<scratch folder>
#         -P hp_device_session.cmake
# Standard input "mark x", "quit" must end the session with exit code 0, a summary, and a CSV
# file with the header, a "session-start" row, the stream's "started" row, the marker row and a
# "session-end" row saying "quit". Input that ends without "quit" ends the session too.

foreach(var HP_TIMING_HARNESS WORK)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "${var} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

set(header "utc_iso8601,qpc_ticks,kind,detail,stream_state,rate,period,recoveries,losses,underruns")
set(utc "[0-9]+-[0-9]+-[0-9]+T[0-9]+:[0-9]+:[0-9]+\\.[0-9]+Z")
set(counters "[0-9]+,[0-9]+,[0-9]+")

# Runs a session on `input_text`; sets `lines` to the rows of its CSV file (header first).
function(run_session name input_text)
    set(input "${WORK}/${name}.in")
    set(csv "${WORK}/${name}.csv")
    file(WRITE "${input}" "${input_text}")
    execute_process(COMMAND "${HP_TIMING_HARNESS}" --device-session --simulate --out "${csv}" --workers 1
        INPUT_FILE "${input}" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 30)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "${name}: exit code ${rc}, expected 0\n${out}${err}")
    endif()
    if(NOT out MATCHES "device session summary.*rows [0-9]+:.*losses 0, recoveries 0")
        message(FATAL_ERROR "${name}: no summary in the output\n${out}${err}")
    endif()
    if(NOT EXISTS "${csv}")
        message(FATAL_ERROR "${name}: ${csv} was not written")
    endif()
    file(STRINGS "${csv}" rows)
    list(LENGTH rows n)
    if(n LESS 4)
        message(FATAL_ERROR "${name}: too few rows in ${csv}\n${rows}")
    endif()
    list(GET rows 0 first)
    if(NOT first STREQUAL header)
        message(FATAL_ERROR "${name}: unexpected header: ${first}")
    endif()
    list(GET rows 1 start_row)
    if(NOT start_row MATCHES "^${utc},[0-9]+,session-start,\"device \\(default\\), mode shared,.*simulated\",stopped,,,0,0,0$")
        message(FATAL_ERROR "${name}: unexpected first row: ${start_row}")
    endif()
    list(GET rows -1 end_row)
    set(lines "${rows}" PARENT_SCOPE)
    set(end_row "${end_row}" PARENT_SCOPE)
endfunction()

run_session(quit "mark x\nquit\n")
set(marks 0)
set(started 0)
foreach(line IN LISTS lines)
    if(line MATCHES "^${utc},[0-9]+,mark,x,[a-z]+,[0-9]*,[0-9]*,${counters}$")
        math(EXPR marks "${marks} + 1")
    elseif(line MATCHES "^${utc},[0-9]+,started,.*,running,48000,480,${counters}$")
        math(EXPR started "${started} + 1")
    endif()
endforeach()
if(NOT marks EQUAL 1)
    message(FATAL_ERROR "quit: expected one marker row \"x\", found ${marks}\n${lines}")
endif()
if(NOT started EQUAL 1)
    message(FATAL_ERROR "quit: expected one \"started\" row at 48000 Hz and 480 frames, found ${started}\n${lines}")
endif()
if(NOT end_row MATCHES "^${utc},[0-9]+,session-end,quit,stopped,,,0,0,0$")
    message(FATAL_ERROR "quit: unexpected last row: ${end_row}")
endif()

# Input that ends without "quit" ends the session too.
run_session(eof "mark y\n")
if(NOT end_row MATCHES ",session-end,end of input,stopped,")
    message(FATAL_ERROR "eof: unexpected last row: ${end_row}")
endif()
