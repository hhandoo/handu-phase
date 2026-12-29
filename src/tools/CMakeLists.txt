# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Command-line tools. hp-render uses only the OS-free core libraries; the device harness is
# Windows-only and uses the WASAPI back end.

add_executable(hp_render_cli render/main.cpp)
set_target_properties(hp_render_cli PROPERTIES OUTPUT_NAME "hp-render" FOLDER "tools")
target_link_libraries(hp_render_cli PRIVATE hp::render)
hp_target_defaults(hp_render_cli)
# Shipped (tools/release/deploy.py installs the "runtime" component into the package root).
install(TARGETS hp_render_cli RUNTIME DESTINATION "." COMPONENT runtime)

if(TARGET hp::platform_win)
    add_executable(hp_timing_harness timing_harness/main.cpp)
    set_target_properties(hp_timing_harness PROPERTIES OUTPUT_NAME "hp-timing-harness" FOLDER "tools")
    target_link_libraries(hp_timing_harness PRIVATE hp::platform_win hp::render)
    target_compile_definitions(hp_timing_harness PRIVATE UNICODE _UNICODE)
    hp_target_defaults(hp_timing_harness)
    # A measurement tool for the reference machine; not part of the package.
    install(TARGETS hp_timing_harness RUNTIME DESTINATION "." COMPONENT devtools EXCLUDE_FROM_ALL)
endif()
