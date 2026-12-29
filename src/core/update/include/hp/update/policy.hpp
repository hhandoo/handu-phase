// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// When the update check may send its request (ADR 0012 items 1 to 3) and the two values it
// keeps on the machine (item 10).
//
//   automatic  only while the user has turned the check on, at most once per application start
//              (a manual check in the same run counts), and only if the most recent check is at
//              least kMinimumInterval old. A stored time in the future (the clock was moved
//              back) does not block the check; the next check stores the current time again.
//   manual     "Check now": allowed whether or not automatic checks are on.
//   both       never while another check of the same run is still in flight; there is no
//              retry: a failed check counts like a successful one.
//
// RunPolicy holds the per-run part and is safe to call from several threads.

#pragma once

#include "hp/update/version.hpp"

#include <atomic>
#include <cstdint>
#include <optional>
#include <string_view>

namespace hp::update {

inline constexpr std::int64_t kMinimumInterval = 24 * 60 * 60; // seconds

/// The only data the update check stores: when the most recent check happened (seconds since
/// 1970-01-01 UTC) and which version it reported.
struct State {
    std::optional<std::int64_t> last_check;
    std::optional<Version> reported;

    friend bool operator==(const State&, const State&) = default;
};

enum class Trigger : std::uint8_t { automatic, manual };

enum class Decision : std::uint8_t {
    allowed = 0,
    disabled,          ///< automatic check while the check is off
    already_this_run,  ///< automatic check after a check in this run
    too_soon,          ///< automatic check within kMinimumInterval of the last one
    in_flight,         ///< another check of this run has not finished
    state_unreadable,  ///< automatic check while the stored state cannot be read (see run_check)
};

[[nodiscard]] std::string_view decision_name(Decision d) noexcept;

/// Pure part of the rule: may an automatic check run now, given the stored state?
[[nodiscard]] Decision automatic_decision(bool enabled, const State& state, std::int64_t now) noexcept;

class RunPolicy {
public:
    /// Decides and, if allowed, marks a check as started. Every allowed begin() must be followed
    /// by exactly one finish().
    [[nodiscard]] Decision begin(Trigger trigger, bool enabled, const State& state, std::int64_t now) noexcept;
    void finish() noexcept;

    [[nodiscard]] bool checked_this_run() const noexcept { return started_.load(std::memory_order_acquire); }
    [[nodiscard]] bool in_flight() const noexcept { return in_flight_.load(std::memory_order_acquire); }

private:
    std::atomic<bool> started_{false};
    std::atomic<bool> in_flight_{false};
};

} // namespace hp::update
