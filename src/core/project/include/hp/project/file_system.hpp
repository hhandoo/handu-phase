// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The project file-system layer (ADR 0006, items 5 and 8).
//
// All access to a project folder goes through this interface. Platform back ends implement it
// (src/platform/<os>); core code and tests can use an in-memory implementation. Every path is a
// bundle path (see bundle_path.hpp) relative to the project folder the object was opened on.
// Implementations must:
//   * reject any path that fails validate_bundle_path() with FsError::invalid_path;
//   * never follow a symbolic link, junction or other reparse point, in any component, and
//     report FsError::link instead;
//   * keep every access inside the project folder, even if the folder is changed concurrently;
//   * never write into an existing file: new content always goes to a new file that is then
//     renamed into place, so a hard link to a file outside the folder is never written through;
//   * create new files exclusively (fail if the name exists), temporary files under random
//     names.
//
// write_atomic() is the AtomicFile operation: write a temporary file in the same folder, flush
// it to stable storage, then replace the target in one step and make the rename durable
// (Windows: MoveFileExW with MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH; POSIX:
// rename() followed by fsync() of the folder). After a crash at any point the target holds
// either its old content or the new content, never a mixture; a temporary file may be left
// behind and is cleaned up by the recovery code.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hp::project {

enum class FsError : std::uint8_t {
    none = 0,
    invalid_path,   ///< not a valid bundle path
    not_found,
    exists,         ///< exclusive creation found the name taken
    link,           ///< a component is a symbolic link, junction or other reparse point
    not_a_file,     ///< expected a regular file
    not_a_folder,   ///< expected a folder
    outside,        ///< resolved outside the project folder
    too_large,      ///< file larger than the caller's limit
    access_denied,
    no_space,
    io,             ///< any other operating-system failure
};

[[nodiscard]] std::string_view fs_error_name(FsError e) noexcept;

struct FsStatus {
    FsError error = FsError::none;
    std::uint32_t native = 0; ///< operating-system error code, if any
    std::string detail;

    [[nodiscard]] bool ok() const noexcept { return error == FsError::none; }
    static FsStatus success() { return {}; }
    static FsStatus failure(FsError e, std::uint32_t native_code = 0, std::string what = {}) {
        return FsStatus{e, native_code, std::move(what)};
    }
};

enum class EntryKind : std::uint8_t { file, folder, link, other };

struct DirEntry {
    std::string name;
    EntryKind kind = EntryKind::other;
    std::uint64_t size = 0;       ///< files only
    std::uint32_t link_count = 1; ///< files only: hard links to the same data
};

/// Temporary files that write_atomic() creates are named "<target name>.tmp-<16 hex digits>"
/// in the target's folder, so that recovery can recognise and remove them.
inline constexpr std::string_view kTempInfix = ".tmp-";

/// True if `name` is a temporary-file name for target name `target` (both plain names).
[[nodiscard]] bool is_temp_name_for(std::string_view name, std::string_view target) noexcept;

/// True if `name` is a temporary-file name for any target.
[[nodiscard]] bool is_temp_name(std::string_view name) noexcept;

/// "<target>.tmp-<hex>" for 64 random bits.
[[nodiscard]] std::string temp_name_for(std::string_view target, std::uint64_t random_bits);

class IBundleFileSystem {
public:
    virtual ~IBundleFileSystem() = default;
    IBundleFileSystem() = default;
    IBundleFileSystem(const IBundleFileSystem&) = delete;
    IBundleFileSystem& operator=(const IBundleFileSystem&) = delete;
    IBundleFileSystem(IBundleFileSystem&&) = delete;
    IBundleFileSystem& operator=(IBundleFileSystem&&) = delete;

    /// Reads a whole regular file. Fails with too_large if it is longer than `max_bytes`; the
    /// size is checked before any content is read.
    virtual FsStatus read_file(std::string_view path, std::uint64_t max_bytes, std::string& out) = 0;

    /// AtomicFile: replaces (or creates) `path` with `data` as described above. The target, if
    /// it exists, must be a regular file.
    virtual FsStatus write_atomic(std::string_view path, std::string_view data) = 0;

    /// Creates a new file with `data` and flushes it; fails with `exists` if the name is taken.
    virtual FsStatus create_exclusive(std::string_view path, std::string_view data) = 0;

    /// Creates a folder. Succeeds if a real folder (not a link) already has that name.
    virtual FsStatus create_folder(std::string_view path) = 0;

    /// Lists a folder (the project folder itself if `path` is empty). Links are reported as
    /// EntryKind::link and never followed.
    virtual FsStatus list(std::string_view path, std::vector<DirEntry>& out) = 0;

    /// Information about one entry, without following links.
    virtual FsStatus stat(std::string_view path, DirEntry& out) = 0;

    /// Removes a file (or a link, which is removed itself, not its target).
    virtual FsStatus remove_file(std::string_view path) = 0;

    /// Renames a file within the project folder, durably. With `replace`, an existing regular
    /// file at `to` is replaced in one step; otherwise an existing `to` is an error.
    virtual FsStatus rename(std::string_view from, std::string_view to, bool replace) = 0;
};

} // namespace hp::project
