// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Internal to hp_scan (not part of its interface): PluginInfo encoding shared by the protocol
// and the cache.

#pragma once

#include "hp/scan/protocol.hpp"
#include "hp/scan/wire.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hp::scan::detail {

[[nodiscard]] bool string_ok(const std::string& text, std::size_t max_bytes) noexcept;
[[nodiscard]] bool ports_ok(const std::vector<std::uint32_t>& ports) noexcept;
[[nodiscard]] bool info_ok(const PluginInfo& info) noexcept;
void write_ports(WireWriter& w, const std::vector<std::uint32_t>& ports);
void write_info(WireWriter& w, const PluginInfo& info);
bool read_ports(WireReader& r, std::vector<std::uint32_t>& ports);
/// Reads and validates one PluginInfo (flags included).
bool read_info(WireReader& r, PluginInfo& info);

} // namespace hp::scan::detail
