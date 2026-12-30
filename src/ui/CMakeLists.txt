# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# The UI application "handuphase" (ADR 0001): a Qt Widgets shell with docking and one dense view
# on the Qt Quick scene graph. Built only with HP_BUILD_UI=ON (Windows, Qt 6 found through
# CMAKE_PREFIX_PATH). Qt is used under its LGPL-3.0 option and linked dynamically; only the
# modules in HP_QT_ALLOWED_MODULES (docs/third-party.md#qt-module-policy) may be requested.

# Qt itself is found by cmake/HpQt.cmake (included from the top-level CMakeLists.txt, so that the
# imported targets are visible to the tests too).

# Executables of the UI (the application and its tests) are written to one folder, next to the
# Qt libraries and plug-ins they need (copied there after each link, see hp_ui_deploy_runtime).
set(HP_UI_RUNTIME_DIR "${CMAKE_BINARY_DIR}/ui" CACHE INTERNAL "")

# Optional notices file embedded as the resource :/handuphase/NOTICES.txt (the installed
# share/handuphase/NOTICES.txt takes precedence at run time).
set(HP_NOTICES_FILE "" CACHE FILEPATH "Notices text to embed in the UI (optional)")

add_library(hp_ui STATIC
    src/accessibility.cpp
    src/accessibility.hpp
    src/block_pacer.hpp
    src/dense_view.cpp
    src/dense_view.hpp
    src/engine_runner.cpp
    src/engine_runner.hpp
    src/frame_recorder.cpp
    src/frame_recorder.hpp
    src/frame_stats.cpp
    src/frame_stats.hpp
    src/layout_store.cpp
    src/layout_store.hpp
    src/main_window.cpp
    src/main_window.hpp
    src/measure.cpp
    src/measure.hpp
    src/notices.cpp
    src/notices.hpp
    src/process_clock.hpp
    src/quick_items.cpp
    src/quick_items.hpp
    src/qt_inputs.cpp
    src/qt_inputs.hpp
    src/render_list.cpp
    src/render_list.hpp
    src/shell_widgets.cpp
    src/shell_widgets.hpp
    src/timeline_model.cpp
    src/timeline_model.hpp
    src/update_ui.cpp
    src/update_ui.hpp
    src/win_process.cpp)
target_include_directories(hp_ui PUBLIC src)
target_link_libraries(hp_ui PUBLIC
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Quick
    hp::engine hp::peaks hp::render hp::project hp::update hp::platform_fs hp::platform_win)
target_compile_definitions(hp_ui PUBLIC
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII QT_NO_URL_CAST_FROM_STRING
    HP_VERSION_STRING="${PROJECT_VERSION}")
set_target_properties(hp_ui PROPERTIES AUTOMOC ON FOLDER "ui")
hp_target_defaults(hp_ui)
if(HP_NOTICES_FILE)
    if(NOT EXISTS "${HP_NOTICES_FILE}")
        message(FATAL_ERROR "HP_NOTICES_FILE does not exist: ${HP_NOTICES_FILE}")
    endif()
    set_source_files_properties("${HP_NOTICES_FILE}" PROPERTIES QT_RESOURCE_ALIAS "NOTICES.txt")
    qt_add_resources(hp_ui "hp_notices" PREFIX "/handuphase" FILES "${HP_NOTICES_FILE}")
endif()

# hp_ui_deploy_runtime(<target>)
#   After each link, copies the Qt libraries the target loads at start-up and the platform and
#   style plug-ins into the target's folder, so that it runs from the build tree with the
#   restricted DLL search (application folder and system folder only). This is a development
#   convenience, not the release deployment (M2.6).
function(hp_ui_deploy_runtime target)
    set(dir "$<TARGET_FILE_DIR:${target}>")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different $<TARGET_RUNTIME_DLLS:${target}> "${dir}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}/platforms" "${dir}/styles"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>"
            "$<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>"
            "${dir}/platforms"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:Qt6::QModernWindowsStylePlugin>" "${dir}/styles"
        COMMAND_EXPAND_LISTS
        VERBATIM)
endfunction()

# The application. Console subsystem entry point (main) with a GUI subsystem, so that Qt's static
# entry-point library is not needed: no Qt library is linked statically (ADR 0001).
# Only the application links the WinHTTP update probe (ADR 0012): the UI library and its tests use
# a probe factory, so hp_ui_tests imports no network library.
add_executable(handuphase app/main.cpp)
target_link_libraries(handuphase PRIVATE hp_ui hp::update_probe_win)
target_link_options(handuphase PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
set_target_properties(handuphase PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${HP_UI_RUNTIME_DIR}"
    FOLDER "ui")
hp_target_defaults(handuphase)
hp_ui_deploy_runtime(handuphase)

# The curated package (tools/release/deploy.py) installs the application with the command-line
# programs; windeployqt then adds the Qt libraries and plug-ins it needs.
install(TARGETS handuphase RUNTIME DESTINATION "." COMPONENT runtime)
