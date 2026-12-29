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
// ASCII case folding used to detect names that differ only by case. It is deferred until code
// creates names from user text, and will then use one implementation on every system (see
// docs/project-format.md, "Paths").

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
    not_absolute,      ///< external path: not "/..." or "<drive>:\..." (or "<drive>:/...")
    network_path,      ///< external path: UNC or other "\\..." or "//..." prefix, or "/net"
    device_path,       ///< external path: a device namespace or a POSIX device folder
};

[[nodiscard]] std::string_view path_error_name(PathError e) noexcept;

/// Checks a bundle path. Linear in its length; never allocates.
[[nodiscard]] PathError validate_bundle_path(std::string_view path) noexcept;

/// Checks one path component (a file or folder name) with the same rules.
[[nodiscard]] PathError validate_bundle_name(std::string_view name) noexcept;

// ---- paths outside the bundle -------------------------------------------------------------------
//
// External media (MediaReference with MediaLocation::external) are referenced by an absolute
// path on the machine that saved the project, plus a hint relative to the project folder. Both
// come from an untrusted document, so they are restricted to forms that name a local file,
// not the network or a device, as far as the text of the path can show:
//   * an external path is absolute, either POSIX ("/srv/audio/b.wav") or a Windows drive path
//     (C:\a\b.wav or C:/a/b.wav); '/' and backslash both separate components;
//   * no UNC or namespace prefix (\\server\share, //server, \\?\..., \\.\...),
//     no drive-relative form ("C:a"), no path rooted without a drive (\a);
//   * no POSIX device or kernel folder as the first component ("/dev", "/proc", "/sys"), and
//     no automounter folder ("/net", "/Network"), compared without regard to ASCII case;
//   * no empty, "." or ".." component, no control character, no Windows device name as a
//     component stem, each component at most 255 bytes, valid UTF-8;
//   * in a Windows drive path, components also have no ':' (alternate data streams),
//     '<', '>', '"', '|', '?', '*', and no trailing '.' or ' '.
// A path hint is empty or relative: zero or more leading ".." components followed by a valid
// bundle path, with '/' separators ("../samples/kick.wav").
// These rules are the same on every system, so a document loads (or not) everywhere alike.
// Which of the two forms names a file depends on the system that resolves it: before resolving,
// check the path with validate_external_path_on() for that system, which refuses the form that
// means something else there (on Windows "/a" is rooted on the current drive, and ':' or a
// trailing '.' in it would name a stream or another file; on POSIX "C:/a" is relative).
// Passing these checks does not make a file safe to read, and text cannot show every network
// or device mount: whoever resolves an external reference must still open it as a regular
// file, without following links where possible, and check its size and content against the
// reference.

/// Checks an external media path. Linear in its length; never allocates.
[[nodiscard]] PathError validate_external_path(std::string_view path) noexcept;

/// The path form a system resolves: POSIX ("/a/b") or Windows drive paths ("C:\a\b").
enum class ExternalPathStyle : std::uint8_t { posix, windows };

#if defined(_WIN32)
inline constexpr ExternalPathStyle kNativeExternalPathStyle = ExternalPathStyle::windows;
#else
inline constexpr ExternalPathStyle kNativeExternalPathStyle = ExternalPathStyle::posix;
#endif

/// validate_external_path(), and the path has the form `host` resolves (otherwise
/// PathError::not_absolute). Linear in its length; never allocates.
[[nodiscard]] PathError validate_external_path_on(std::string_view path, ExternalPathStyle host) noexcept;

/// Checks an external media path hint (empty is valid). Linear; never allocates.
[[nodiscard]] PathError validate_path_hint(std::string_view hint) noexcept;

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
