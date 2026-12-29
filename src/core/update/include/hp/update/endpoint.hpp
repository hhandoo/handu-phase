// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The fixed endpoint and request of the update check (ADR 0012 items 4 and 5). These values are
// the whole request: one unauthenticated GET of kLatestReleasePath on kApiHost over HTTPS, with
// exactly the headers below written by the application. Nothing about the user, the
// installation, the version, the operating system or the locale is added. Changing any value
// here is a new decision and needs an update of docs/privacy.md.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "hp/update/version.hpp"

namespace hp::update {

inline constexpr std::string_view kApiHost = "api.github.com";
inline constexpr std::uint16_t kApiPort = 443;
inline constexpr std::string_view kLatestReleasePath = "/repos/hhandoo/handu-phase/releases/latest";
inline constexpr std::string_view kLatestReleaseUrl =
    "https://api.github.com/repos/hhandoo/handu-phase/releases/latest";

/// Hosts a redirect may lead to. Any other host ends the check.
inline constexpr std::array<std::string_view, 1> kAllowedHosts = {kApiHost};
/// Redirects followed before the check gives up.
inline constexpr unsigned kMaxRedirects = 3;
/// Longest path a redirect may name.
inline constexpr std::size_t kMaxPathLength = 512;

inline constexpr std::string_view kMethod = "GET";
inline constexpr std::string_view kUserAgent = "handuPHASE";
inline constexpr std::string_view kAccept = "application/vnd.github+json";

/// Connection and overall time limits in milliseconds.
inline constexpr std::uint32_t kConnectTimeoutMs = 10'000;
inline constexpr std::uint32_t kTotalTimeoutMs = 30'000;

/// The release page the "View release" button opens: built from the fixed repository address
/// and a validated version, never from text in the response (ADR 0012 item 8).
inline constexpr std::string_view kReleasePagePrefix = "https://github.com/hhandoo/handu-phase/releases/tag/";
/// The releases overview the "Open releases page" button opens without any request.
inline constexpr std::string_view kReleasesPageUrl = "https://github.com/hhandoo/handu-phase/releases";

[[nodiscard]] inline std::string release_page_url(const Version& v) {
    return std::string(kReleasePagePrefix) + format_tag(v);
}

/// Where a request goes. The production target is make_production_target(); tests of the
/// platform probe use a loopback target with plain HTTP.
struct Target {
    bool secure = true;     ///< HTTPS
    std::string host;       ///< lower-case host name or IPv4 literal
    std::uint16_t port = 0;
    std::string path;       ///< starts with '/'
};

[[nodiscard]] Target make_production_target();

/// Checks a path taken from a redirect: it must start with one '/', be at most kMaxPathLength
/// bytes, and contain only unreserved and sub-delimiter characters, '/', ':', '@' and
/// percent-escapes ("%" followed by two hex digits). A query ('?') or fragment ('#') is refused,
/// because the request never carries a query string.
[[nodiscard]] bool is_acceptable_redirect_path(std::string_view path) noexcept;

/// True if `host` equals one of `allowed` (ASCII case-insensitive comparison).
[[nodiscard]] bool is_allowed_host(std::string_view host, std::span<const std::string_view> allowed) noexcept;

/// Resolves the Location value of a redirect answered for `current`. Accepted forms:
///   "/path"                           same scheme, host and port as `current`
///   "<scheme>://<host>[:<port>]/path" where <scheme> is the scheme of `current` ("https", or
///                                     "http" for a plain-HTTP test target) and <host> is on
///                                     `allowed`
/// Everything else is refused (nullopt): another scheme, user information, an IPv6 literal, an
/// empty or unlisted host, a port outside 1..65535 or with leading zeros, a path that fails
/// is_acceptable_redirect_path(), white space or control characters anywhere, and values longer
/// than kMaxPathLength + 300 bytes.
[[nodiscard]] std::optional<Target> resolve_redirect(std::string_view location, const Target& current,
                                                     std::span<const std::string_view> allowed);

} // namespace hp::update
