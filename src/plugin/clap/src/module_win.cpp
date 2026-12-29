// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Loading CLAP modules from disk on Windows, with the restricted DLL search.

#include "hp/plugin_clap/clap.hpp"

#include "hp/platform/win/library.hpp"
#include "hp/scan/fingerprint.hpp"

#include <utility>

namespace hp::plugin_clap {

std::shared_ptr<ClapModule> load_module(const std::filesystem::path& file, std::string& error) {
    platform::win::LoadedLibrary library = platform::win::load_library_restricted(file);
    if (library.handle == nullptr) {
        error = "the module could not be loaded (Windows error " + std::to_string(library.error) + ")";
        return nullptr;
    }
    const auto* entry = static_cast<const clap_plugin_entry*>(platform::win::library_symbol(library.handle, "clap_entry"));
    if (entry == nullptr) {
        error = "the module does not export clap_entry";
        return nullptr;
    }
    return ClapModule::open(entry, scan::path_to_utf8(file), std::move(library.handle), error);
}

} // namespace hp::plugin_clap
