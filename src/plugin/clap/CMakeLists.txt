# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# CLAP adapter: implements hp::plugin::PluginInstance for CLAP plugins and describes CLAP modules
# for the scanner. Portable C++ on top of the pinned CLAP headers; on Windows it also loads modules
# from disk through the platform layer's restricted loader.

hp_require_dependency(clap)

add_library(hp_plugin_clap STATIC
    include/hp/plugin_clap/clap.hpp
    src/clap_adapter.cpp)
add_library(hp::plugin_clap ALIAS hp_plugin_clap)
target_include_directories(hp_plugin_clap PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(hp_plugin_clap
    PUBLIC
        hp::plugin_api
        hp::scan
        hp::engine
    PRIVATE
        clap)
if(WIN32)
    target_sources(hp_plugin_clap PRIVATE src/module_win.cpp)
    target_link_libraries(hp_plugin_clap PRIVATE hp::platform_win)
endif()
hp_target_defaults(hp_plugin_clap)
set_target_properties(hp_plugin_clap PROPERTIES FOLDER "plugin")
