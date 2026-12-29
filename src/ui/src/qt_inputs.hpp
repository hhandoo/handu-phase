// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Inputs that would let Qt load plug-ins from outside the application folder (ADR 0001, ADR 0013
// rule 1). The application removes them before the application object is created, so that its
// plug-ins come only from the folder set with QCoreApplication::setLibraryPaths. The platform
// name (-platform, QT_QPA_PLATFORM) still chooses among the plug-ins in that folder.

#pragma once

#include <vector>

namespace hp::ui {

/// Environment variables that add plug-in or QML import folders. They are removed from the
/// process environment by ignore_external_plugin_paths.
inline constexpr const char* kIgnoredPluginPathVariables[] = {
    "QT_PLUGIN_PATH",
    "QT_QPA_PLATFORM_PLUGIN_PATH",
    "QML_IMPORT_PATH",
    "QML2_IMPORT_PATH",
};

/// Removes the variables above from the process environment and returns the arguments without
/// -platformpluginpath (also written --platformpluginpath, or with "=value") and its value. The
/// returned pointers point into argv; argv itself is not changed. If an argument was removed, Qt
/// takes the arguments from the returned list rather than from the process command line.
[[nodiscard]] std::vector<char*> ignore_external_plugin_paths(int argc, char** argv);

} // namespace hp::ui
