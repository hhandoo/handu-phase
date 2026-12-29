// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Release versions for the update check (ADR 0012).
//
// A release tag is the letter "v" followed by MAJOR.MINOR.PATCH, three decimal numbers without
// leading zeros (a lone "0" is allowed), each at most nine digits, so every value fits in 32 bits
// and the comparison cannot overflow. Nothing else is accepted: no pre-release or build suffix,
// no white space, no sign, no other prefix. The whole tag is at most kMaxTagLength bytes.

#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hp::update {

inline constexpr std::size_t kMaxTagLength = 32;
inline constexpr std::size_t kMaxVersionDigits = 9;

struct Version {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t patch = 0;

    friend constexpr auto operator<=>(const Version&, const Version&) noexcept = default;
};

/// Parses "MAJOR.MINOR.PATCH" (the form CMake's PROJECT_VERSION uses). Strict, see above.
[[nodiscard]] std::optional<Version> parse_version(std::string_view text) noexcept;

/// Parses a release tag "vMAJOR.MINOR.PATCH". Strict, see above.
[[nodiscard]] std::optional<Version> parse_tag(std::string_view tag) noexcept;

/// "MAJOR.MINOR.PATCH".
[[nodiscard]] std::string format_version(const Version& v);

/// "vMAJOR.MINOR.PATCH"; parse_tag(format_tag(v)) == v for every v with components below 10^9.
[[nodiscard]] std::string format_tag(const Version& v);

/// True if `candidate` is a later release than `current`.
[[nodiscard]] constexpr bool is_newer(const Version& candidate, const Version& current) noexcept {
    return candidate > current;
}

/// The version of this build (CMake PROJECT_VERSION).
[[nodiscard]] Version current_version() noexcept;

} // namespace hp::update
