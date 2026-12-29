// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/update/version.hpp"

#include <charconv>
#include <cstdlib>

#ifndef HP_VERSION_STRING
#error "HP_VERSION_STRING must be defined by the build"
#endif

namespace hp::update {

namespace {

// Reads one component at `pos`: "0" or [1-9][0-9]{0,8}. Advances `pos` past it.
bool read_component(std::string_view text, std::size_t& pos, std::uint32_t& out) noexcept {
    const std::size_t start = pos;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
        ++pos;
        if (pos - start > kMaxVersionDigits) {
            return false;
        }
    }
    const std::size_t digits = pos - start;
    if (digits == 0) {
        return false;
    }
    if (digits > 1 && text[start] == '0') {
        return false; // leading zero
    }
    std::uint32_t value = 0;
    for (std::size_t i = start; i < pos; ++i) {
        // At most nine digits: value < 10^9 < 2^32, no overflow.
        value = value * 10u + static_cast<std::uint32_t>(text[i] - '0');
    }
    out = value;
    return true;
}

} // namespace

std::optional<Version> parse_version(std::string_view text) noexcept {
    if (text.empty() || text.size() > kMaxTagLength) {
        return std::nullopt;
    }
    Version v;
    std::size_t pos = 0;
    if (!read_component(text, pos, v.major) || pos >= text.size() || text[pos] != '.') {
        return std::nullopt;
    }
    ++pos;
    if (!read_component(text, pos, v.minor) || pos >= text.size() || text[pos] != '.') {
        return std::nullopt;
    }
    ++pos;
    if (!read_component(text, pos, v.patch) || pos != text.size()) {
        return std::nullopt;
    }
    return v;
}

std::optional<Version> parse_tag(std::string_view tag) noexcept {
    if (tag.size() < 2 || tag.size() > kMaxTagLength || tag.front() != 'v') {
        return std::nullopt;
    }
    return parse_version(tag.substr(1));
}

std::string format_version(const Version& v) {
    std::string out;
    out.reserve(3 * 10 + 2);
    char buffer[16];
    for (const std::uint32_t part : {v.major, v.minor, v.patch}) {
        if (!out.empty()) {
            out.push_back('.');
        }
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, part);
        out.append(buffer, result.ptr);
    }
    return out;
}

std::string format_tag(const Version& v) {
    return "v" + format_version(v);
}

Version current_version() noexcept {
    // The build passes CMake's PROJECT_VERSION, which configure-time checks keep in this form.
    const std::optional<Version> v = parse_version(HP_VERSION_STRING);
    if (!v) {
        std::abort(); // unreachable for a well-formed build
    }
    return *v;
}

} // namespace hp::update
