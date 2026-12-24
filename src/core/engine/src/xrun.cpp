// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/xrun.hpp"

#include <cmath>
#include <stdexcept>

namespace hp::engine {

namespace {

void store_max(std::atomic<std::uint64_t>& target, std::uint64_t value) noexcept {
    std::uint64_t seen = target.load(std::memory_order_relaxed);
    while (value > seen && !target.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {
    }
}

} // namespace

void XrunCounter::late_start(std::int64_t sample_time, std::uint64_t late_by_ticks) noexcept {
    late_starts_.fetch_add(1, std::memory_order_relaxed);
    store_max(max_late_, late_by_ticks);
    last_event_.store(sample_time, std::memory_order_relaxed);
}

void XrunCounter::deadline_miss(std::int64_t sample_time, std::uint64_t over_by_ticks) noexcept {
    deadline_.fetch_add(1, std::memory_order_relaxed);
    store_max(max_over_, over_by_ticks);
    last_event_.store(sample_time, std::memory_order_relaxed);
}

void XrunCounter::discontinuity(Discontinuity kind, std::int64_t expected_sample_time,
                                std::int64_t actual_sample_time) noexcept {
    (void)expected_sample_time;
    if (kind == Discontinuity::Device) {
        device_.fetch_add(1, std::memory_order_relaxed);
    } else {
        timeline_.fetch_add(1, std::memory_order_relaxed);
    }
    last_event_.store(actual_sample_time, std::memory_order_relaxed);
}

XrunCounts XrunCounter::counts() const noexcept {
    XrunCounts c;
    c.late_starts = late_starts_.load(std::memory_order_relaxed);
    c.timeline_discontinuities = timeline_.load(std::memory_order_relaxed);
    c.device_discontinuities = device_.load(std::memory_order_relaxed);
    c.deadline_misses = deadline_.load(std::memory_order_relaxed);
    c.max_late_ticks = max_late_.load(std::memory_order_relaxed);
    c.max_over_ticks = max_over_.load(std::memory_order_relaxed);
    c.last_event_sample_time = last_event_.load(std::memory_order_relaxed);
    return c;
}

void XrunCounter::reset() noexcept {
    late_starts_.store(0, std::memory_order_relaxed);
    timeline_.store(0, std::memory_order_relaxed);
    device_.store(0, std::memory_order_relaxed);
    deadline_.store(0, std::memory_order_relaxed);
    max_late_.store(0, std::memory_order_relaxed);
    max_over_.store(0, std::memory_order_relaxed);
    last_event_.store(-1, std::memory_order_relaxed);
}

XrunDetector::XrunDetector(const XrunDetectorConfig& config) : config_(config) {
    if (!(config.late_factor > 0.0) || !std::isfinite(config.late_factor)) {
        throw std::invalid_argument("hp::engine::XrunDetector: late_factor must be a positive finite number");
    }
}

void XrunDetector::observe(const CallbackObservation& now, IXrunAccounting& sink) noexcept {
    ++observed_;
    if (now.device_discontinuity) {
        sink.discontinuity(Discontinuity::Device, now.sample_time, now.sample_time);
    }
    if (has_previous_) {
        const std::int64_t expected = previous_.sample_time + std::int64_t{previous_.frames};
        if (now.sample_time != expected) {
            sink.discontinuity(Discontinuity::Timeline, expected, now.sample_time);
        }
        const bool timed = config_.ticks_per_second != 0 && previous_.start_ticks != 0 && now.start_ticks != 0 &&
                           previous_.sample_rate > 0.0;
        if (timed && now.start_ticks > previous_.start_ticks) {
            const double period_ticks = static_cast<double>(previous_.frames) / previous_.sample_rate *
                                        static_cast<double>(config_.ticks_per_second);
            const std::uint64_t interval = now.start_ticks - previous_.start_ticks;
            if (static_cast<double>(interval) > config_.late_factor * period_ticks) {
                const double late = static_cast<double>(interval) - period_ticks;
                sink.late_start(now.sample_time, late > 0.0 ? static_cast<std::uint64_t>(late) : 0);
            }
        }
    }
    previous_ = now;
    has_previous_ = true;
}

} // namespace hp::engine
