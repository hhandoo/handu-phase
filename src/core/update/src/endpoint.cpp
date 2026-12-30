// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/update/endpoint.hpp"

namespace hp::update {

namespace {

constexpr char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

constexpr bool is_hex(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

constexpr bool is_alnum(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// RFC 3986 pchar without the percent sign: unreserved, sub-delims, ':' and '@'.
constexpr bool is_path_char(char c) noexcept {
    if (is_alnum(c)) {
        return true;
    }
    switch (c) {
    case '-': case '.': case '_': case '~':
    case '!': case '$': case '&': case '\'': case '(': case ')': case '*': case '+': case ',':
    case ';': case '=': case ':': case '@': case '/':
        return true;
    default:
        return false;
    }
}

// Host names: letters, digits, '-' and '.', 1..253 bytes. IPv4 literals pass as well.
constexpr bool is_host_name(std::string_view host) noexcept {
    if (host.empty() || host.size() > 253) {
        return false;
    }
    for (const char c : host) {
        if (!is_alnum(c) && c != '-' && c != '.') {
            return false;
        }
    }
    return true;
}

bool equal_ascii_nocase(std::string_view a, std::string_view b) noexcept {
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

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = ascii_lower(c);
    }
    return out;
}

} // namespace

Target make_production_target() {
    Target t;
    t.secure = true;
    t.host = std::string(kApiHost);
    t.port = kApiPort;
    t.path = std::string(kLatestReleasePath);
    return t;
}

bool is_acceptable_redirect_path(std::string_view path) noexcept {
    if (path.empty() || path.size() > kMaxPathLength || path.front() != '/') {
        return false;
    }
    if (path.size() > 1 && path[1] == '/') {
        return false; // "//host" would name another authority
    }
    for (std::size_t i = 0; i < path.size(); ++i) {
        const char c = path[i];
        if (c == '%') {
            if (i + 2 >= path.size() || !is_hex(path[i + 1]) || !is_hex(path[i + 2])) {
                return false;
            }
            i += 2;
            continue;
        }
        if (!is_path_char(c)) {
            return false;
        }
    }
    return true;
}

bool is_allowed_host(std::string_view host, std::span<const std::string_view> allowed) noexcept {
    for (const std::string_view candidate : allowed) {
        if (equal_ascii_nocase(host, candidate)) {
            return true;
        }
    }
    return false;
}

std::optional<Target> resolve_redirect(std::string_view location, const Target& current,
                                       std::span<const std::string_view> allowed) {
    if (location.empty() || location.size() > kMaxPathLength + 300) {
        return std::nullopt;
    }
    for (const char c : location) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u >= 0x7F) {
            return std::nullopt; // white space, control or non-ASCII bytes
        }
    }
    if (location.front() == '/') {
        if (!is_acceptable_redirect_path(location)) {
            return std::nullopt;
        }
        Target next = current;
        next.path = std::string(location);
        return next;
    }

    const std::string_view scheme = current.secure ? "https://" : "http://";
    if (location.size() <= scheme.size() || !equal_ascii_nocase(location.substr(0, scheme.size()), scheme)) {
        return std::nullopt;
    }
    const std::string_view rest = location.substr(scheme.size());
    const std::size_t slash = rest.find('/');
    if (slash == std::string_view::npos) {
        return std::nullopt; // the path is required
    }
    const std::string_view authority = rest.substr(0, slash);
    const std::string_view path = rest.substr(slash);
    if (authority.find('@') != std::string_view::npos || authority.find('[') != std::string_view::npos) {
        return std::nullopt; // user information, IPv6 literal
    }
    std::string_view host = authority;
    std::uint16_t port = current.secure ? std::uint16_t{443} : std::uint16_t{80};
    const std::size_t colon = authority.find(':');
    if (colon != std::string_view::npos) {
        host = authority.substr(0, colon);
        const std::string_view digits = authority.substr(colon + 1);
        if (digits.empty() || digits.size() > 5 || digits.front() == '0') {
            return std::nullopt;
        }
        std::uint32_t value = 0;
        for (const char c : digits) {
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
            value = value * 10u + static_cast<std::uint32_t>(c - '0');
        }
        if (value == 0 || value > 65535u) {
            return std::nullopt;
        }
        port = static_cast<std::uint16_t>(value);
    }
    if (!is_host_name(host) || !is_allowed_host(host, allowed) || !is_acceptable_redirect_path(path)) {
        return std::nullopt;
    }
    Target next;
    next.secure = current.secure;
    next.host = to_lower(host);
    next.port = port;
    next.path = std::string(path);
    return next;
}

} // namespace hp::update
