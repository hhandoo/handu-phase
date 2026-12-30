# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# hp-timing-harness --events with the simulated device (no audio device is opened):
#   cmake -DHP_TIMING_HARNESS=<hp-timing-harness executable> -DWORK=<scratch folder>
#         "-DARGS=<harness arguments, a ;-list>" -P hp_timing_events_files.cmake
# A run whose device thread stalls once must fail, print its events, and write them to the
# events file (with the callback's wake-up tick and budget) and one row to the summary sidecar
# whose counts agree with the logged events.

foreach(var HP_TIMING_HARNESS WORK ARGS)
    if(NOT DEFINED ${var})
        message(FATAL_ERROR "${var} is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(events "${WORK}/events.csv")
set(summary "${WORK}/events.summary.csv")

execute_process(COMMAND "${HP_TIMING_HARNESS}" ${ARGS} --events "${events}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 1)
    message(FATAL_ERROR "hp-timing-harness: exit code ${rc}, expected 1 (a failed run)\n${out}${err}")
endif()
if(NOT out MATCHES "late_start [1-9][0-9]*,.*largest events.*events written to")
    message(FATAL_ERROR "hp-timing-harness: no event summary in the output\n${out}${err}")
endif()

foreach(f "${events}" "${summary}")
    if(NOT EXISTS "${f}")
        message(FATAL_ERROR "${f} was not written")
    endif()
endforeach()

file(STRINGS "${events}" event_lines)
list(LENGTH event_lines n)
if(n LESS 2)
    message(FATAL_ERROR "${events}: no event rows")
endif()
list(GET event_lines 0 header)
if(NOT header STREQUAL
   "run,kind,utc_iso8601,qpc_ticks,wake_qpc,budget_ms,seconds_since_run_start,sample_time,magnitude_ms,discontinuity_frames")
    message(FATAL_ERROR "${events}: unexpected header: ${header}")
endif()
# A late start of run 1: UTC time, report tick, wake-up tick, budget, offset, position, size.
set(num "-?[0-9]+")
set(late_row "^1,late_start,[0-9]+-[0-9]+-[0-9]+T[0-9]+:[0-9]+:[0-9]+\\.[0-9]+Z,[0-9]+,[0-9]+,[0-9]+\\.[0-9]+,")
string(APPEND late_row "${num}\\.[0-9]+,${num},[0-9]+\\.[0-9]+,$")
set(rows 0)
set(late_rows 0)
list(SUBLIST event_lines 1 -1 event_rows)
foreach(line IN LISTS event_rows)
    math(EXPR rows "${rows} + 1")
    if(line MATCHES "${late_row}")
        math(EXPR late_rows "${late_rows} + 1")
    elseif(NOT line MATCHES "^1,[a-z_]+,")
        message(FATAL_ERROR "${events}: malformed row: ${line}")
    endif()
endforeach()
if(late_rows EQUAL 0)
    message(FATAL_ERROR "${events}: no complete late_start row\n${event_lines}")
endif()

file(STRINGS "${summary}" summary_lines)
list(LENGTH summary_lines n)
if(NOT n EQUAL 2)
    message(FATAL_ERROR "${summary}: expected a header and one row, found ${n} lines")
endif()
list(GET summary_lines 0 summary_header)
list(GET summary_lines 1 summary_row)
string(REPLACE "," ";" names "${summary_header}")
string(REPLACE "," ";" values "${summary_row}")
list(LENGTH names columns)
list(LENGTH values value_count)
if(NOT columns EQUAL value_count)
    message(FATAL_ERROR "${summary}: ${columns} columns in the header, ${value_count} in the row")
endif()
if(NOT summary_row MATCHES "^1,FAIL,simulated,")
    message(FATAL_ERROR "${summary}: unexpected row: ${summary_row}")
endif()
# The counts and the event log cover the same events.
foreach(name late_starts deadline_misses timeline_discontinuities device_discontinuities events_logged
             events_dropped)
    list(FIND names ${name} i)
    if(i LESS 0)
        message(FATAL_ERROR "${summary}: no column ${name}")
    endif()
    list(GET values ${i} ${name})
endforeach()
math(EXPR counted "${late_starts} + ${deadline_misses} + ${timeline_discontinuities} + ${device_discontinuities}")
math(EXPR logged "${events_logged} + ${events_dropped}")
if(NOT counted EQUAL logged)
    message(FATAL_ERROR "${summary}: ${counted} events counted, ${logged} logged")
endif()
if(NOT rows EQUAL events_logged)
    message(FATAL_ERROR "${events}: ${rows} rows, the summary says ${events_logged} events were logged")
endif()
