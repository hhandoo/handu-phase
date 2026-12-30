// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/update/policy.hpp"

namespace hp::update {

std::string_view decision_name(Decision d) noexcept {
    switch (d) {
    case Decision::allowed: return "allowed";
    case Decision::disabled: return "disabled";
    case Decision::already_this_run: return "already_this_run";
    case Decision::too_soon: return "too_soon";
    case Decision::in_flight: return "in_flight";
    case Decision::state_unreadable: return "state_unreadable";
    }
    return "unknown";
}

Decision automatic_decision(bool enabled, const State& state, std::int64_t now) noexcept {
    if (!enabled) {
        return Decision::disabled;
    }
    if (state.last_check) {
        const std::int64_t last = *state.last_check;
        // A stored time in the future is not trusted to block the check.
        if (last <= now && now - last < kMinimumInterval) {
            return Decision::too_soon;
        }
    }
    return Decision::allowed;
}

Decision RunPolicy::begin(Trigger trigger, bool enabled, const State& state, std::int64_t now) noexcept {
    if (trigger == Trigger::automatic) {
        if (!enabled) {
            return Decision::disabled;
        }
        if (started_.load(std::memory_order_acquire)) {
            return Decision::already_this_run;
        }
        const Decision d = automatic_decision(enabled, state, now);
        if (d != Decision::allowed) {
            return d;
        }
    }
    bool expected = false;
    if (!in_flight_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return Decision::in_flight;
    }
    if (trigger == Trigger::automatic && started_.exchange(true, std::memory_order_acq_rel)) {
        // A manual check started and finished between the two loads above.
        in_flight_.store(false, std::memory_order_release);
        return Decision::already_this_run;
    }
    started_.store(true, std::memory_order_release);
    return Decision::allowed;
}

void RunPolicy::finish() noexcept {
    in_flight_.store(false, std::memory_order_release);
}

} // namespace hp::update
