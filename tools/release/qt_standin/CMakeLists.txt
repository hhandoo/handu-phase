# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# A small Qt Widgets program that stands in for the handuPHASE UI in the release dry run while the
# UI is not part of the build: it lets tools/release/deploy.py exercise windeployqt, the Qt
# allow-list and the Qt licence policy, and tools/release/netcheck.py check a Qt process for
# sockets. It is a separate CMake project (not part of the main build, which stays free of Qt),
# uses only LGPL-3.0 Qt modules (Core, Gui, Widgets), opens no audio device and makes no network
# request. It is never shipped.

cmake_minimum_required(VERSION 3.28...4.5)
project(hp_qt_standin LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(HP_HARDENING ON)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../../cmake")
include(HpHardening)
hp_apply_hardening()

find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Widgets)

add_executable(hp_qt_standin WIN32 main.cpp)
set_target_properties(hp_qt_standin PROPERTIES OUTPUT_NAME "hp-qt-standin")
target_link_libraries(hp_qt_standin PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
target_compile_definitions(hp_qt_standin PRIVATE UNICODE _UNICODE)
if(MSVC)
    target_compile_options(hp_qt_standin PRIVATE /W4 /WX /permissive- /utf-8 /Zc:__cplusplus /EHsc)
    # A console entry point, so that the dry run can read its exit code without a window.
    set_target_properties(hp_qt_standin PROPERTIES WIN32_EXECUTABLE OFF)
endif()

install(TARGETS hp_qt_standin RUNTIME DESTINATION "." COMPONENT runtime)
