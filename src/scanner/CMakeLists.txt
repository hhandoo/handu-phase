# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# hp-scanner: the plugin scanner process. It has no UI toolkit and loads plugin modules only with
# the restricted DLL search. Windows only for now.

add_executable(hp_scanner main_win.cpp)
set_target_properties(hp_scanner PROPERTIES
    OUTPUT_NAME "hp-scanner"
    FOLDER "apps")
target_link_libraries(hp_scanner PRIVATE hp::plugin_clap hp::platform_win hp::scan)
target_compile_definitions(hp_scanner PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00)
if(MSVC)
    # wmain is the entry point of a console program; the scanner never shows a console window
    # because the launcher starts it with CREATE_NO_WINDOW.
    target_link_options(hp_scanner PRIVATE /SUBSYSTEM:CONSOLE)
endif()
hp_target_defaults(hp_scanner)
# Shipped next to the application (tools/release/deploy.py installs the "runtime" component).
install(TARGETS hp_scanner RUNTIME DESTINATION "." COMPONENT runtime)
