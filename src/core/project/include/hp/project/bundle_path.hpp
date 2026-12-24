// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Paths inside a project bundle (ADR 0006, items 7 and 8).
//
// A bundle path is relative to the project folder, uses '/' as the only separator and names
// something inside the folder on every supported operating system. The rules are deliberately
// stricter than any one file system needs, so that a project stays valid when it moves between
// systems and so that no spelling can reach outside the folder:
//   * 1 to 1024 bytes of valid UTF-8; each component 1 to 255 bytes;
//   * no empty component (no leading, trailing or doubled '/'), no "." or "..";
//   * no '\\', ':' (drive letters, alternate data streams), '<', '>', '"', '|', '?', '*';
//   * no control characters (U+0000 to U+001F, U+007F);
//   * no component that ends in '.' or ' ' (Windows strips them) or starts with ' ';
//   * no Windows device name as a component stem (CON, PRN, AUX, NUL, COM0-9, LPT0-9 and their
//     superscript-digit forms), with or without an extension, in any letter case;
//   * no component that looks like a Windows short (8.3) alias ("NAME~1"), which can resolve
//     to a different file.
// Unicode normalisation is not applied yet: names are compared byte for byte, apart from the
// ASCII case folding used to detect names that differ only by case.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace hp::project {

enum class PathError : std::uint8_t {
    none = 0,
    empty,
    too_long,
    component_too_long,
    invalid_utf8,
    absolute,          ///< leading '/', drive letter or UNC prefix
    empty_component,   ///< "a//b" or a trailing '/'
    dot_component,     ///< "." or ".."
    forbidden_character,
    control_character,
    trailing_dot_or_space,
    leading_space,
    reserved_name,
    short_name_alias,
};

[[nodiscard]] std::string_view path_error_name(PathError e) noexcept;

/// Checks a bundle path. Linear in its length; never allocates.
[[nodiscard]] PathError validate_bundle_path(std::string_view path) noexcept;

/// Checks one path component (a file or folder name) with the same rules.
[[nodiscard]] PathError validate_bundle_name(std::string_view name) noexcept;

/// Splits a valid bundle path into its components. The path must have passed
/// validate_bundle_path().
[[nodiscard]] std::vector<std::string_view> split_bundle_path(std::string_view path);

/// ASCII-case-folded form of a name, used to detect names that differ only by case.
[[nodiscard]] std::string fold_case(std::string_view name);

/// Names already used in one folder, compared without regard to ASCII case. Used when new
/// files are named, so that two names never differ only by case.
class NameSet {
public:
    /// True if `name` (or a name that differs only by case) is already present.
    [[nodiscard]] bool contains(std::string_view name) const;
    /// Adds a name. Returns false if it was already present.
    bool insert(std::string_view name);
    /// A free variant of `name`: the name itself, or "<stem> (2)<ext>", "<stem> (3)<ext>", ...
    /// The result is valid if `name` is valid and short enough to take the suffix.
    [[nodiscard]] std::string unique(std::string_view name) const;

private:
    std::unordered_set<std::string> folded_;
};

} // namespace hp::project
