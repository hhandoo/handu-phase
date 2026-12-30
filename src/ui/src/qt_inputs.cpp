// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "qt_inputs.hpp"

#include <QtGlobal>

#include <string_view>

namespace hp::ui {

namespace {

constexpr std::string_view kPluginPathOption = "-platformpluginpath";

/// The option name without one extra leading dash, as Qt reads it ("--x" is the same as "-x").
std::string_view option_name(std::string_view arg) {
    if (arg.size() > 2 && arg.substr(0, 2) == "--") {
        arg.remove_prefix(1);
    }
    return arg;
}

} // namespace

std::vector<char*> ignore_external_plugin_paths(int argc, char** argv) {
    for (const char* name : kIgnoredPluginPathVariables) {
        (void)qunsetenv(name);
    }
    std::vector<char*> kept;
    kept.reserve(static_cast<std::size_t>(argc > 0 ? argc : 0) + 1);
    for (int i = 0; i < argc; ++i) {
        const std::string_view arg = argv[i] != nullptr ? std::string_view(argv[i]) : std::string_view();
        const std::string_view name = i > 0 ? option_name(arg) : std::string_view();
        if (name == kPluginPathOption) {
            ++i; // its value, if there is one
            continue;
        }
        if (name.size() > kPluginPathOption.size() && name.substr(0, kPluginPathOption.size()) == kPluginPathOption &&
            name[kPluginPathOption.size()] == '=') {
            continue;
        }
        kept.push_back(argv[i]);
    }
    kept.push_back(nullptr); // argv[argc] is a null pointer, as for main
    return kept;
}

} // namespace hp::ui
