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
    case PathError::not_absolute: return "not_absolute";
    case PathError::network_path: return "network_path";
    case PathError::device_path: return "device_path";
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

bool is_separator(char c) noexcept {
    return c == '/' || c == '\\';
}

bool is_ascii_letter(char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

/// One component of an external path (see validate_external_path()).
PathError check_external_name(std::string_view name, bool windows) noexcept {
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
        if (windows) {
            switch (c) {
            case ':':
            case '<':
            case '>':
            case '"':
            case '|':
            case '?':
            case '*':
                return PathError::forbidden_character;
            default:
                break;
            }
        }
    }
    if (windows && (name.back() == '.' || name.back() == ' ')) {
        return PathError::trailing_dot_or_space;
    }
    if (is_reserved_stem(name)) {
        return PathError::reserved_name;
    }
    return PathError::none;
}

} // namespace

PathError validate_external_path(std::string_view path) noexcept {
    if (path.empty()) {
        return PathError::empty;
    }
    if (!is_valid_utf8(path)) {
        return PathError::invalid_utf8;
    }
    if (path.size() >= 2 && is_separator(path[0]) && is_separator(path[1])) {
        return PathError::network_path; // UNC, "\\?\", "\\.\", "//server"
    }
    bool windows = false;
    std::size_t start = 0;
    if (path.size() >= 3 && is_ascii_letter(path[0]) && path[1] == ':' && is_separator(path[2])) {
        windows = true;
        start = 3;
    } else if (path[0] == '/') {
        start = 1;
    } else {
        return PathError::not_absolute; // relative, "C:a", or "\a" (rooted on no fixed drive)
    }
    for (bool first = true;; first = false) {
        std::size_t end = start;
        while (end < path.size() && !is_separator(path[end])) {
            ++end;
        }
        const std::string_view name = path.substr(start, end - start);
        if (const PathError e = check_external_name(name, windows); e != PathError::none) {
            return e;
        }
        // Compared without regard to case: a case-insensitive volume resolves "/DEV" as "/dev".
        if (first && !windows) {
            if (iequals(name, "dev") || iequals(name, "proc") || iequals(name, "sys")) {
                return PathError::device_path;
            }
            if (iequals(name, "net") || iequals(name, "network")) {
                return PathError::network_path; // automounter folders
            }
        }
        if (end == path.size()) {
            return PathError::none;
        }
        start = end + 1;
    }
}

PathError validate_external_path_on(std::string_view path, ExternalPathStyle host) noexcept {
    if (const PathError e = validate_external_path(path); e != PathError::none) {
        return e;
    }
    const bool drive = is_ascii_letter(path[0]); // a valid path is a drive path or starts with '/'
    if (host == ExternalPathStyle::windows) {
        // "/a" is rooted on whatever drive is current there, as "\a" is.
        return drive ? PathError::none : PathError::not_absolute;
    }
    // "C:/a" is a relative path there. A POSIX-form path needs no further rules: POSIX has no
    // stream syntax and strips no trailing dots, and the portable checks already treated '\\'
    // as a separator.
    return drive ? PathError::not_absolute : PathError::none;
}

PathError validate_path_hint(std::string_view hint) noexcept {
    std::size_t start = 0;
    while (hint.substr(start, 3) == "../") {
        start += 3;
    }
    if (hint.empty()) {
        return PathError::none;
    }
    if (start == 0 && (hint.front() == '/' || hint.front() == '\\' || (hint.size() >= 2 && hint[1] == ':'))) {
        return PathError::absolute;
    }
    const std::string_view rest = hint.substr(start);
    if (rest.empty()) {
        return PathError::empty_component;
    }
    return validate_bundle_path(rest);
}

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
