// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Test-only access to the Windows UpdateProbe. Everything below exists only when the probe is
// compiled with HP_UPDATE_PROBE_TESTING, which only the test executable does; the library that
// programs link has no way to change the endpoint.

#pragma once

#include "hp/update/checker.hpp"
#include "hp/update/endpoint.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#if defined(HP_UPDATE_PROBE_TESTING)

namespace hp::platform::win::testing {

struct ProbeEndpoint {
    update::Target target;                     ///< secure = false for a plain-HTTP loopback server
    std::vector<std::string> allowed_hosts;    ///< hosts a redirect may lead to
    std::uint32_t connect_timeout_ms = update::kConnectTimeoutMs;
    std::uint32_t total_timeout_ms = update::kTotalTimeoutMs;
};

[[nodiscard]] std::unique_ptr<update::IUpdateProbe> make_update_probe_for_endpoint(const ProbeEndpoint& endpoint);

} // namespace hp::platform::win::testing

#endif
