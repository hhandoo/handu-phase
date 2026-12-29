// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_timing: audio-callback timing measurement.
//
// Real-time side: CallbackTimer::begin()/end() read an injected clock and push one fixed-size
// record into a preallocated single-producer/single-consumer ring. No allocation, no locks, no
// I/O; when the ring is full the record is dropped and counted.
//
// Off-thread side: a non-real-time thread drains the ring into a TimingAggregator, which keeps
// up to a fixed number of records (preallocated) and computes nearest-rank percentiles
// (p50, p99, p99.9), maximum and mean of the callback duration and of the interval between
// callback starts, plus deadline misses (duration above the budget) and late starts (interval
// above a multiple of the nominal period).
//
// The clock is injected so that core code stays free of operating-system calls: the platform
// layer supplies a high-resolution counter, tests supply a scripted clock, and
// steady_clock_source() is a portable fallback.

#pragma once

#include "hp/rt/spsc_ring.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace hp::timing {

/// Name of this library as used in build checks and diagnostics.
[[nodiscard]] std::string_view library_name() noexcept;

/// Monotonic tick source. `now` must be real-time safe (no allocation, no locks).
struct ClockSource {
    std::uint64_t (*now)(void* context) noexcept = nullptr;
    void* context = nullptr;
    std::uint64_t ticks_per_second = 0;

    [[nodiscard]] bool valid() const noexcept { return now != nullptr && ticks_per_second != 0; }
};

/// Portable clock based on std::chrono::steady_clock; ticks are nanoseconds.
[[nodiscard]] ClockSource steady_clock_source() noexcept;

/// One measured callback.
struct CallbackRecord {
    std::uint64_t start = 0; ///< clock ticks at callback entry
    std::uint64_t end = 0;   ///< clock ticks at callback exit
    std::uint32_t frames = 0;
    std::uint32_t tag = 0; ///< caller-defined (stream id, thread index, ...)
};

class CallbackTimer {
public:
    /// Not real-time safe. `ring_capacity` is rounded up to a power of two. Throws
    /// std::invalid_argument if the clock is not valid.
    CallbackTimer(ClockSource clock, std::size_t ring_capacity);

    /// Real-time safe: reads the clock.
    [[nodiscard]] std::uint64_t begin() const noexcept { return clock_.now(clock_.context); }

    /// Real-time safe: reads the clock and queues one record (counted as dropped if the ring is
    /// full).
    void end(std::uint64_t start, std::uint32_t frames, std::uint32_t tag = 0) noexcept {
        const std::uint64_t finish = clock_.now(clock_.context);
        if (!ring_.try_push(CallbackRecord{start, finish, frames, tag})) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    /// Single consumer thread. Calls sink(const CallbackRecord&) for every queued record and
    /// returns how many there were.
    template <class Sink>
    std::size_t drain(Sink&& sink) {
        std::size_t count = 0;
        CallbackRecord record;
        while (ring_.try_pop(record)) {
            sink(record);
            ++count;
        }
        return count;
    }

    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
    [[nodiscard]] const ClockSource& clock() const noexcept { return clock_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return ring_.capacity(); }

private:
    ClockSource clock_;
    rt::SpscRing<CallbackRecord> ring_;
    std::atomic<std::uint64_t> dropped_{0};
};

/// Times the enclosing scope as one callback.
class ScopedCallbackTiming {
public:
    ScopedCallbackTiming(CallbackTimer& timer, std::uint32_t frames, std::uint32_t tag = 0) noexcept
        : timer_(timer), start_(timer.begin()), frames_(frames), tag_(tag) {}
    ~ScopedCallbackTiming() { timer_.end(start_, frames_, tag_); }
    ScopedCallbackTiming(const ScopedCallbackTiming&) = delete;
    ScopedCallbackTiming& operator=(const ScopedCallbackTiming&) = delete;
    ScopedCallbackTiming(ScopedCallbackTiming&&) = delete;
    ScopedCallbackTiming& operator=(ScopedCallbackTiming&&) = delete;

private:
    CallbackTimer& timer_;
    std::uint64_t start_;
    std::uint32_t frames_;
    std::uint32_t tag_;
};

/// Summary of one series, in microseconds. All zero for an empty series.
struct Summary {
    std::uint64_t samples = 0;
    double min_us = 0.0;
    double p50_us = 0.0;
    double p99_us = 0.0;
    double p999_us = 0.0;
    double max_us = 0.0;
    double mean_us = 0.0;
};

struct TimingStats {
    std::uint64_t callbacks = 0;       ///< records aggregated
    Summary duration;                  ///< end - start of each callback
    Summary interval;                  ///< start[i] - start[i-1] (callbacks - 1 samples)
    std::uint64_t deadline_misses = 0; ///< duration > budget
    std::uint64_t late_starts = 0;     ///< interval > late_factor * period
    std::uint64_t dropped = 0;         ///< lost on the real-time side (ring full)
    std::uint64_t overflow = 0;        ///< rejected by the aggregator (capacity reached)
    double period_us = 0.0;
    double budget_us = 0.0;
};

/// Nearest-rank percentile of an ascending series: the smallest value with at least
/// `fraction` of the samples at or below it. `fraction` is clamped to [0, 1]; empty input gives 0.
[[nodiscard]] std::uint64_t nearest_rank(std::span<const std::uint64_t> sorted, double fraction) noexcept;

struct AggregatorConfig {
    std::uint64_t ticks_per_second = 0; ///< from the clock
    double period_seconds = 0.0;        ///< nominal callback period
    double budget_fraction = 1.0;       ///< deadline = budget_fraction * period
    double late_factor = 1.5;           ///< late start: interval > late_factor * period
    std::size_t capacity = 1u << 16;    ///< maximum records kept (preallocated)
};

class TimingAggregator {
public:
    /// Not real-time safe (allocates `capacity` records). Throws std::invalid_argument for a zero
    /// tick rate, a period, budget fraction or late factor that is not a positive finite number,
    /// or a zero capacity.
    explicit TimingAggregator(const AggregatorConfig& config);

    /// Adds one record. Never allocates. Returns false (and counts an overflow) when the capacity
    /// is reached.
    bool add(const CallbackRecord& record) noexcept;

    /// Records lost on the real-time side, reported with the statistics.
    void set_dropped(std::uint64_t dropped) noexcept { dropped_ = dropped; }

    /// Computes the statistics. Not real-time safe (allocates scratch space for sorting).
    [[nodiscard]] TimingStats compute() const;

    [[nodiscard]] std::size_t size() const noexcept { return records_.size(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::span<const CallbackRecord> records() const noexcept { return records_; }

    /// Forgets all records and counters; keeps the allocation.
    void clear() noexcept;

private:
    std::uint64_t ticks_per_second_;
    double period_seconds_;
    std::uint64_t budget_ticks_;
    std::uint64_t late_ticks_;
    std::size_t capacity_;
    std::vector<CallbackRecord> records_;
    std::uint64_t dropped_ = 0;
    std::uint64_t overflow_ = 0;
};

} // namespace hp::timing
