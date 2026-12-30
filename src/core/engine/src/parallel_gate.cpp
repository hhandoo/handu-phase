// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/parallel_gate.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace hp::engine {

namespace {

std::uint64_t steady_now(void*) noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

bool finite_non_negative(double value) noexcept {
    return std::isfinite(value) && value >= 0.0;
}

} // namespace

CostClock steady_cost_clock() noexcept {
    return CostClock{&steady_now, nullptr, 1'000'000'000};
}

ParallelGate::ParallelGate(const ParallelGateOptions& options, std::uint64_t ticks_per_second)
    : budget_fraction_(options.budget_fraction),
      min_ticks_(options.min_parallel_us * static_cast<double>(ticks_per_second) / 1e6),
      serial_ratio_(options.serial_ratio),
      per_helper_ticks_(options.per_helper_us * static_cast<double>(ticks_per_second) / 1e6),
      ticks_per_second_(static_cast<double>(ticks_per_second)),
      fall_divisor_(options.fall_divisor),
      confirm_rise_(options.confirm_rise),
      forced_(options.forces_parallel()) {
    if (ticks_per_second == 0 || !finite_non_negative(options.budget_fraction) ||
        !finite_non_negative(options.min_parallel_us) || !finite_non_negative(options.serial_ratio) ||
        options.serial_ratio > 1.0 || !std::isfinite(options.per_helper_us) || options.per_helper_us <= 0.0 ||
        options.fall_divisor == 0) {
        throw std::invalid_argument("hp::engine::ParallelGate: invalid options");
    }
}

namespace {

constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

/// Ticks as an integer, rounded up; kNever for a value beyond the tick range.
std::uint64_t to_ticks(double ticks) noexcept {
    if (!(ticks < 1.8e19)) {
        return kNever;
    }
    return static_cast<std::uint64_t>(std::ceil(ticks));
}

} // namespace

std::uint64_t ParallelGate::budget_ticks(std::uint32_t frames, double sample_rate) const noexcept {
    if (!(std::isfinite(sample_rate) && sample_rate > 0.0)) {
        return 0;
    }
    return to_ticks(static_cast<double>(frames) * ticks_per_second_ / sample_rate);
}

std::uint64_t ParallelGate::enter_threshold(std::uint32_t frames, double sample_rate) const noexcept {
    if (forced_) {
        return 0;
    }
    double budget = 0.0;
    if (std::isfinite(sample_rate) && sample_rate > 0.0) {
        budget = static_cast<double>(frames) * ticks_per_second_ / sample_rate;
    } else if (min_ticks_ <= 0.0) {
        // No budget and no floor: a zero threshold would make every block parallel.
        return kNever;
    }
    const double threshold = std::max(min_ticks_, budget_fraction_ * budget);
    // A threshold beyond the tick range can never be reached.
    return to_ticks(threshold);
}

unsigned ParallelGate::decide(std::uint32_t frames, double sample_rate, std::uint32_t parallelism,
                              unsigned workers) noexcept {
    if (parallelism < 2 || workers == 0) {
        return 0;
    }
    const unsigned cap = std::min<unsigned>(parallelism - 1, workers);
    if (forced_) {
        return cap;
    }
    const std::uint64_t enter = enter_threshold(frames, sample_rate);
    if (!parallel_) {
        if (estimate_ >= enter) {
            parallel_ = true;
            ++switches_;
        }
    } else {
        const double leave = serial_ratio_ * static_cast<double>(enter);
        if (static_cast<double>(estimate_) < leave) {
            parallel_ = false;
            ++switches_;
        }
    }
    // A pending probe (the last block reached its budget) applies to this block only.
    const std::uint64_t probe = probe_;
    probe_ = 0;
    std::uint64_t basis = estimate_;
    if (!parallel_) {
        if (probe == 0 || probe < enter) {
            return 0;
        }
        basis = probe;
    } else {
        basis = std::max(basis, probe); // more helpers for one block; not counted as a probe
    }
    // ceil(cost / per_helper) threads share the block; the caller is one of them.
    const double threads = std::ceil(static_cast<double>(basis) / per_helper_ticks_);
    if (!(threads > 1.0)) {
        return 0;
    }
    if (!parallel_) {
        ++probes_;
    }
    if (threads - 1.0 >= static_cast<double>(cap)) {
        return cap;
    }
    return static_cast<unsigned>(threads - 1.0);
}

void ParallelGate::observe(std::uint64_t cost_ticks, std::uint32_t frames, double sample_rate) noexcept {
    observe(cost_ticks);
    if (forced_ || !confirm_rise_) {
        return; // forced: always parallel anyway; no confirmation: the estimate already follows
    }
    const std::uint64_t budget = budget_ticks(frames, sample_rate);
    if (budget != 0 && cost_ticks >= budget && cost_ticks > estimate_) {
        probe_ = cost_ticks;
    }
}

void ParallelGate::observe(std::uint64_t cost_ticks) noexcept {
    probe_ = 0;
    std::uint64_t rise = cost_ticks;
    if (confirm_rise_) {
        rise = have_last_ ? std::min(cost_ticks, last_cost_) : 0;
    }
    last_cost_ = cost_ticks;
    have_last_ = true;

    std::uint64_t decayed = estimate_ - estimate_ / fall_divisor_;
    if (decayed == estimate_ && estimate_ != 0 && fall_divisor_ > 1) {
        --decayed; // small estimates still fall
    }
    estimate_ = std::max(decayed, rise);
}

} // namespace hp::engine
