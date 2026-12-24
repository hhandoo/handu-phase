// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_platform_win: safe library loading (ADR 0013 rule 1).
//
//   restrict_dll_search()      the first call of every executable: the process-wide DLL search
//                              becomes the system folder only, and the current directory is
//                              removed from the legacy search order
//   load_library_restricted()  loads a module by absolute path; its dependencies are searched
//                              in its own folder and the system folder only
//                              (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32),
//                              never in the current directory, the application folder or PATH
//
// This header includes no Windows headers.

#pragma once

#include <filesystem>
#include <memory>

namespace hp::platform::win {

/// Restricts the DLL search of the calling process. Returns false if the system refused; callers
/// that start untrusted code must then stop.
[[nodiscard]] bool restrict_dll_search() noexcept;

struct LoadedLibrary {
    std::shared_ptr<void> handle; ///< null on failure; the last copy frees the module
    unsigned long error = 0;      ///< Windows error code on failure
};

/// Loads `file`, which must be an absolute path to an existing regular file outside the device
/// namespace. Never searches for the file itself.
[[nodiscard]] LoadedLibrary load_library_restricted(const std::filesystem::path& file);

/// Exported symbol of a loaded library, or null.
[[nodiscard]] void* library_symbol(const std::shared_ptr<void>& library, const char* name) noexcept;

/// True if a module with this file name (for example "x.dll") is loaded in the calling process.
[[nodiscard]] bool is_module_loaded(const wchar_t* file_name) noexcept;

} // namespace hp::platform::win
