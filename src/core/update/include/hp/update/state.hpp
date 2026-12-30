// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The local state of the update check (ADR 0012 item 10) and its persistence.
//
// The state is a small text file in the application's settings folder:
//
//   handuPHASE update state 1
//   last-check 1767052800
//   reported v0.1.0
//
// The first line is required; the other two are optional, in this order, and nothing else is
// allowed: every line ends with a single LF, the number is decimal seconds since 1970-01-01 UTC
// without leading zeros and at most kMaxCheckTime, and the tag is a valid release tag. The file
// is at most kMaxStateBytes long. A file that breaks any rule is ignored as a whole (the state
// counts as empty), so a damaged file can never block or force a check beyond one extra request.
//
// The file is written through the project file-system layer (hp::project::IBundleFileSystem),
// whose write_atomic() replaces it in one step: after a crash it holds the old or the new state,
// never a mixture.

#pragma once

#include "hp/project/file_system.hpp"
#include "hp/update/policy.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hp::update {

inline constexpr std::string_view kStateFileName = "update-state.txt";
inline constexpr std::string_view kStateHeader = "handuPHASE update state 1";
inline constexpr std::size_t kMaxStateBytes = 256;
inline constexpr std::int64_t kMaxCheckTime = 253'402'300'799; // 9999-12-31T23:59:59Z

[[nodiscard]] std::string encode_state(const State& state);
[[nodiscard]] std::optional<State> decode_state(std::string_view text) noexcept;

struct LoadResult {
    State state;
    project::FsStatus status; ///< not_found for a first run; other errors are reported, not fatal
    bool damaged = false;     ///< the file exists but breaks the rules above
};

/// Reads the state from `folder` (the settings folder). Never fails: problems give an empty state.
[[nodiscard]] LoadResult load_state(project::IBundleFileSystem& folder);

/// Replaces the state file atomically.
[[nodiscard]] project::FsStatus save_state(project::IBundleFileSystem& folder, const State& state);

} // namespace hp::update
