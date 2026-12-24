// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_scan: module file fingerprints and UTF-8 path conversion.

#pragma once

#include "hp/scan/cache.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace hp::scan {

/// UTF-8 form of a path (the native form on POSIX, converted from UTF-16 on Windows).
[[nodiscard]] std::string path_to_utf8(const std::filesystem::path& path);
/// Path from UTF-8 text. The text must be valid UTF-8 (see plugin::is_valid_utf8).
[[nodiscard]] std::filesystem::path path_from_utf8(std::string_view text);

struct FileStat {
    std::uint64_t size = 0;
    std::int64_t mtime = 0;
};

/// Size and modification time of a regular file; nullopt if it is not one or cannot be read.
[[nodiscard]] std::optional<FileStat> stat_file(const std::filesystem::path& path) noexcept;

/// SHA-256 of a file's content, read in chunks. nullopt on a read error or if the file is
/// larger than `max_bytes`.
[[nodiscard]] std::optional<Digest> hash_file(const std::filesystem::path& path,
                                              std::uint64_t max_bytes = std::uint64_t{1} << 34);

/// Full fingerprint (stat, then hash). nullopt if either step fails or the size changed while the
/// file was hashed.
[[nodiscard]] std::optional<Fingerprint> fingerprint_file(const std::filesystem::path& path);

/// Re-checks a cached module right before it is loaded: true if the file still has the cached
/// fingerprint, content hash included (ADR 0004 item 5).
[[nodiscard]] bool verify_fingerprint(const std::filesystem::path& path, const Fingerprint& expected);

} // namespace hp::scan
