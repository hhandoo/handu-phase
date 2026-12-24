// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Test helpers that create links and scratch folders. Links are only ever created inside a
// scratch folder made by make_scratch_folder(), never anywhere else.

#pragma once

#include <filesystem>
#include <string>

namespace hp::test {

enum class LinkKind {
    junction,     ///< Windows directory junction (no privilege needed); POSIX: directory symlink
    dir_symlink,  ///< directory symbolic link (Windows: needs developer mode or a privilege)
    file_symlink, ///< file symbolic link (Windows: needs developer mode or a privilege)
    hard_link,    ///< hard link to a file
};

/// A new, empty folder under the system's temporary folder.
[[nodiscard]] std::filesystem::path make_scratch_folder(const std::string& tag);

/// Removes a scratch folder, removing links first so that nothing outside it is touched.
void remove_scratch_folder(const std::filesystem::path& folder);

/// Creates `link` pointing at `target`. Both must be inside a scratch folder. Returns false
/// with a reason if this system does not allow it (the caller then skips).
[[nodiscard]] bool make_link(LinkKind kind, const std::filesystem::path& link,
                             const std::filesystem::path& target, std::string& why);

/// Writes a whole file (test setup only).
void write_text(const std::filesystem::path& p, const std::string& text);
/// Reads a whole file (test checks only); empty if it does not exist.
[[nodiscard]] std::string read_text(const std::filesystem::path& p);

} // namespace hp::test
