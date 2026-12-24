// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/bundle_path.hpp"

#include "hp/project/encoding.hpp"

#include <array>

namespace hp::project {

std::string_view path_error_name(PathError e) noexcept {
    switch (e) {
    case PathError::none: return "none";
    case PathError::empty: return "empty";
    case PathError::too_long: return "too_long";
    case PathError::component_too_long: return "component_too_long";
    case PathError::invalid_utf8: return "invalid_utf8";
    case PathError::absolute: return "absolute";
    case PathError::empty_component: return "empty_component";
    case PathError::dot_component: return "dot_component";
    case PathError::forbidden_character: return "forbidden_character";
    case PathError::control_character: return "control_character";
    case PathError::trailing_dot_or_space: return "trailing_dot_or_space";
    case PathError::leading_space: return "leading_space";
    case PathError::reserved_name: return "reserved_name";
    case PathError::short_name_alias: return "short_name_alias";
    }
    return "unknown";
}

namespace {

constexpr std::size_t kMaxPathBytes = 1024;
constexpr std::size_t kMaxNameBytes = 255;

char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool iequals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) {
            return false;
        }
    }
    return true;
}

/// Windows treats "CON", "con.txt", "CON .txt" and "COM\u00B9" as devices. The stem is the part
/// before the first '.', with trailing spaces removed.
bool is_reserved_stem(std::string_view name) noexcept {
    std::string_view stem = name.substr(0, name.find('.'));
    while (!stem.empty() && stem.back() == ' ') {
        stem.remove_suffix(1);
    }
    static constexpr std::array<std::string_view, 6> kFixed = {"con", "prn", "aux", "nul",
                                                               "conin$", "conout$"};
    for (const std::string_view r : kFixed) {
        if (iequals(stem, r)) {
            return true;
        }
    }
    if (stem.size() < 4) {
        return false;
    }
    const std::string_view prefix = stem.substr(0, 3);
    if (!iequals(prefix, "com") && !iequals(prefix, "lpt")) {
        return false;
    }
    const std::string_view digit = stem.substr(3);
    if (digit.size() == 1 && digit[0] >= '0' && digit[0] <= '9') {
        return true;
    }
    // Superscript one, two and three (U+00B9, U+00B2, U+00B3) in UTF-8.
    return digit == "\xC2\xB9" || digit == "\xC2\xB2" || digit == "\xC2\xB3";
}

/// "PROGRA~1", "ABCDEF~12.TXT": a '~' followed by one or more digits, then the end or a '.'.
bool looks_like_short_name(std::string_view name) noexcept {
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (name[i] != '~') {
            continue;
        }
        std::size_t j = i + 1;
        while (j < name.size() && name[j] >= '0' && name[j] <= '9') {
            ++j;
        }
        if (j > i + 1 && (j == name.size() || name[j] == '.')) {
            return true;
        }
    }
    return false;
}

PathError check_name(std::string_view name) noexcept {
    if (name.empty()) {
        return PathError::empty_component;
    }
    if (name.size() > kMaxNameBytes) {
        return PathError::component_too_long;
    }
    if (name == "." || name == "..") {
        return PathError::dot_component;
    }
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20u || u == 0x7Fu) {
            return PathError::control_character;
        }
        switch (c) {
        case '\\':
        case ':':
        case '<':
        case '>':
        case '"':
        case '|':
        case '?':
        case '*':
        case '/':
            return PathError::forbidden_character;
        default:
            break;
        }
    }
    if (name.back() == '.' || name.back() == ' ') {
        return PathError::trailing_dot_or_space;
    }
    if (name.front() == ' ') {
        return PathError::leading_space;
    }
    if (is_reserved_stem(name)) {
        return PathError::reserved_name;
    }
    if (looks_like_short_name(name)) {
        return PathError::short_name_alias;
    }
    return PathError::none;
}

} // namespace

PathError validate_bundle_name(std::string_view name) noexcept {
    if (name.empty()) {
        return PathError::empty;
    }
    if (!is_valid_utf8(name)) {
        return PathError::invalid_utf8;
    }
    return check_name(name);
}

PathError validate_bundle_path(std::string_view path) noexcept {
    if (path.empty()) {
        return PathError::empty;
    }
    if (path.size() > kMaxPathBytes) {
        return PathError::too_long;
    }
    if (!is_valid_utf8(path)) {
        return PathError::invalid_utf8;
    }
    if (path.front() == '/' || path.front() == '\\') {
        return PathError::absolute;
    }
    if (path.size() >= 2 && path[1] == ':') {
        return PathError::absolute;
    }
    std::size_t start = 0;
    while (true) {
        const std::size_t slash = path.find('/', start);
        const std::string_view name =
            path.substr(start, slash == std::string_view::npos ? std::string_view::npos : slash - start);
        if (const PathError e = check_name(name); e != PathError::none) {
            return e;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        start = slash + 1;
    }
    return PathError::none;
}

std::vector<std::string_view> split_bundle_path(std::string_view path) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        if (slash == std::string_view::npos) {
            parts.push_back(path.substr(start));
            break;
        }
        parts.push_back(path.substr(start, slash - start));
        start = slash + 1;
    }
    return parts;
}

std::string fold_case(std::string_view name) {
    std::string out(name);
    for (char& c : out) {
        c = ascii_lower(c);
    }
    return out;
}

bool NameSet::contains(std::string_view name) const {
    return folded_.find(fold_case(name)) != folded_.end();
}

bool NameSet::insert(std::string_view name) {
    return folded_.insert(fold_case(name)).second;
}

std::string NameSet::unique(std::string_view name) const {
    if (!contains(name)) {
        return std::string(name);
    }
    const std::size_t dot = name.rfind('.');
    const std::string_view stem = dot == std::string_view::npos || dot == 0 ? name : name.substr(0, dot);
    const std::string_view ext = stem.size() == name.size() ? std::string_view{} : name.substr(dot);
    for (unsigned n = 2;; ++n) {
        std::string candidate(stem);
        candidate += " (" + std::to_string(n) + ")";
        candidate += ext;
        if (!contains(candidate)) {
            return candidate;
        }
    }
}

} // namespace hp::project
