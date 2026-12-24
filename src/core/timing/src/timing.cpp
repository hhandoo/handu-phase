// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/timing/timing.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace hp::timing {
namespace {

std::uint64_t steady_now(void*) noexcept {
    const auto since_epoch = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch).count());
}

// Converts seconds to ticks, rounding to nearest and saturating at the type's maximum.
std::uint64_t seconds_to_ticks(double seconds, std::uint64_t ticks_per_second) noexcept {
    const double ticks = std::round(seconds * static_cast<double>(ticks_per_second));
    if (!(ticks > 0.0)) {
        return 0;
    }
    if (ticks >= 18446744073709551615.0) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return static_cast<std::uint64_t>(ticks);
}

Summary summarize(std::vector<std::uint64_t>& ticks, double us_per_tick) {
    Summary s;
    s.samples = ticks.size();
    if (ticks.empty()) {
        return s;
    }
    std::sort(ticks.begin(), ticks.end());
    const std::span<const std::uint64_t> sorted(ticks);
    const auto to_us = [us_per_tick](std::uint64_t t) { return static_cast<double>(t) * us_per_tick; };
    s.min_us = to_us(sorted.front());
    s.p50_us = to_us(nearest_rank(sorted, 0.50));
    s.p99_us = to_us(nearest_rank(sorted, 0.99));
    s.p999_us = to_us(nearest_rank(sorted, 0.999));
    s.max_us = to_us(sorted.back());
    double sum = 0.0;
    for (const std::uint64_t t : sorted) {
        sum += static_cast<double>(t);
    }
    s.mean_us = sum / static_cast<double>(sorted.size()) * us_per_tick;
    return s;
}

} // namespace

std::string_view library_name() noexcept {
    return "hp_timing";
}

ClockSource steady_clock_source() noexcept {
    return ClockSource{&steady_now, nullptr, 1'000'000'000u};
}

CallbackTimer::CallbackTimer(ClockSource clock, std::size_t ring_capacity) : clock_(clock), ring_(ring_capacity) {
    if (!clock_.valid()) {
        throw std::invalid_argument("hp::timing::CallbackTimer: clock source is not valid");
    }
}

std::uint64_t nearest_rank(std::span<const std::uint64_t> sorted, double fraction) noexcept {
    if (sorted.empty()) {
        return 0;
    }
    if (!(fraction > 0.0)) {
        return sorted.front();
    }
    if (fraction >= 1.0) {
        return sorted.back();
    }
    // rank = ceil(fraction * n), 1-based. A small tolerance keeps exact products such as
    // 0.99 * 100 from rounding up to the next rank because of binary representation error.
    const double scaled = fraction * static_cast<double>(sorted.size());
    double rank = std::ceil(scaled - 1e-9 * scaled);
    if (rank < 1.0) {
        rank = 1.0;
    }
    const auto index = static_cast<std::size_t>(rank) - 1;
    return sorted[std::min(index, sorted.size() - 1)];
}

TimingAggregator::TimingAggregator(const AggregatorConfig& config)
    : ticks_per_second_(config.ticks_per_second),
      period_seconds_(config.period_seconds),
      budget_ticks_(seconds_to_ticks(config.period_seconds * config.budget_fraction, config.ticks_per_second)),
      late_ticks_(seconds_to_ticks(config.period_seconds * config.late_factor, config.ticks_per_second)),
      capacity_(config.capacity) {
    // The tick thresholds above are computed before this check; seconds_to_ticks() is defined for
    // every input (it saturates), so that is harmless.
    const auto positive_finite = [](double value) { return value > 0.0 && std::isfinite(value); };
    if (config.ticks_per_second == 0 || !positive_finite(config.period_seconds) ||
        !positive_finite(config.budget_fraction) || !positive_finite(config.late_factor) || config.capacity == 0) {
        throw std::invalid_argument("hp::timing::TimingAggregator: invalid configuration");
    }
    records_.reserve(capacity_);
}

bool TimingAggregator::add(const CallbackRecord& record) noexcept {
    if (records_.size() >= capacity_) {
        ++overflow_;
        return false;
    }
    records_.push_back(record); // capacity reserved by the constructor: never reallocates
    return true;
}

void TimingAggregator::clear() noexcept {
    records_.clear();
    dropped_ = 0;
    overflow_ = 0;
}

TimingStats TimingAggregator::compute() const {
    TimingStats stats;
    stats.callbacks = records_.size();
    stats.dropped = dropped_;
    stats.overflow = overflow_;
    const double us_per_tick = 1e6 / static_cast<double>(ticks_per_second_);
    stats.period_us = period_seconds_ * 1e6;
    stats.budget_us = static_cast<double>(budget_ticks_) * us_per_tick;

    std::vector<std::uint64_t> durations;
    durations.reserve(records_.size());
    for (const CallbackRecord& r : records_) {
        const std::uint64_t d = r.end >= r.start ? r.end - r.start : 0;
        durations.push_back(d);
        if (d > budget_ticks_) {
            ++stats.deadline_misses;
        }
    }
    stats.duration = summarize(durations, us_per_tick);

    std::vector<std::uint64_t> intervals;
    if (records_.size() > 1) {
        intervals.reserve(records_.size() - 1);
    }
    for (std::size_t i = 1; i < records_.size(); ++i) {
        const std::uint64_t previous = records_[i - 1].start;
        const std::uint64_t current = records_[i].start;
        const std::uint64_t interval = current >= previous ? current - previous : 0;
        intervals.push_back(interval);
        if (interval > late_ticks_) {
            ++stats.late_starts;
        }
    }
    stats.interval = summarize(intervals, us_per_tick);
    return stats;
}

} // namespace hp::timing
