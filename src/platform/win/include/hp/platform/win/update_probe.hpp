// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The Windows UpdateProbe (ADR 0012 item 6): one HTTPS GET of the fixed latest-release address
// through WinHTTP, which uses the operating system's TLS stack (Schannel) with its default
// certificate and host-name checks.
//
// The request is exactly the one of hp/update/endpoint.hpp:
//   * session opened with the agent string "handuPHASE" and no proxy (WINHTTP_ACCESS_TYPE_NO_PROXY:
//     no proxy discovery or proxy script download, no proxy credentials);
//   * WINHTTP_FLAG_SECURE, TLS 1.2 or later; no client certificate is offered;
//   * WINHTTP_DISABLE_COOKIES, WINHTTP_DISABLE_AUTHENTICATION and WINHTTP_DISABLE_REDIRECTS on
//     the request, and the automatic log-on policy at its strictest level, so no cookie,
//     credential or token is ever sent;
//   * one header added by the application, "Accept: application/vnd.github+json"; WinHTTP
//     itself adds only Host, User-Agent (the agent string) and Connection. No Accept-Language,
//     no Accept-Encoding, no query string.
//   * redirects are followed by this code, at most kMaxRedirects times, and only to the fixed
//     hosts (hp::update::resolve_redirect);
//   * connection and overall time limits (kConnectTimeoutMs, kTotalTimeoutMs).
// The security options of the TLS connection (certificate and host-name validation) are never
// changed.
//
// make_update_probe() is the only way to create a probe in a shipped program, and it always uses
// the production address. Tests compile the implementation a second time with
// HP_UPDATE_PROBE_TESTING to reach a loopback server (update_probe_internal.hpp).
//
// This header includes no Windows headers.

#pragma once

#include "hp/update/checker.hpp"

#include <memory>

namespace hp::platform::win {

/// A probe for the production endpoint. Call fetch_latest_release() on a background thread.
[[nodiscard]] std::unique_ptr<update::IUpdateProbe> make_update_probe();

} // namespace hp::platform::win
