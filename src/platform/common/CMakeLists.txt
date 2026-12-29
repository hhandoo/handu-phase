# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Declarations shared by every platform layer. The platform libraries implement them; code that
# needs the implementation for the platform being built links hp::platform_fs (defined in the
# top-level CMakeLists.txt).

add_library(hp_platform_api INTERFACE)
add_library(hp::platform_api ALIAS hp_platform_api)
target_include_directories(hp_platform_api INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(hp_platform_api INTERFACE hp::project)
