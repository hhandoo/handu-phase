// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Platform entry points for the project file-system layer. Each platform library (Windows:
// hp_platform_win, POSIX: hp_platform_posix) implements these functions; link hp::platform_fs
// to get the one for the build's platform.
//
// The returned object implements hp::project::IBundleFileSystem on one project folder and keeps
// the folder open for its lifetime. Its methods may be called from several threads at once.

#pragma once

#include "hp/project/file_system.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>

namespace hp::platform {

struct BundleFolderOptions {
    bool create = false; ///< create the folder (not its parents) if it does not exist
};

/// Opens a project folder. Fails (null result) if the folder does not exist (and `create` is
/// off), is not a folder, or is itself a symbolic link, junction or other reparse point. Links
/// in the path above the folder are the user's choice and are accepted.
[[nodiscard]] std::unique_ptr<project::IBundleFileSystem>
open_bundle_folder(const std::filesystem::path& folder, const BundleFolderOptions& options,
                   project::FsStatus& status);

/// 64 bits from the operating system's random number generator (for temporary file names).
[[nodiscard]] std::uint64_t random_u64();

} // namespace hp::platform
