// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp_timing with a scripted clock, so every number is exact.

#include "hp/timing/timing.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

using hp::timing::AggregatorConfig;
using hp::timing::CallbackRecord;
using hp::timing::CallbackTimer;
using hp::timing::ClockSource;
using hp::timing::TimingAggregator;

namespace {

/// Returns the scripted values in order; repeats the last one when the script runs out.
struct ScriptedClock {
    std::vector<std::uint64_t> ticks;
    std::size_t next = 0;

    static std::uint64_t now(void* context) noexcept {
        auto* self = static_cast<ScriptedClock*>(context);
        if (self->ticks.empty()) {
            return 0;
        }
        const std::size_t i = self->next < self->ticks.size() ? self->next++ : self->ticks.size() - 1;
        return self->ticks[i];
    }

    ClockSource source(std::uint64_t ticks_per_second) { return ClockSource{&ScriptedClock::now, this, ticks_per_second}; }
};

constexpr std::uint64_t kMicro = 1'000'000; // 1 tick = 1 microsecond

AggregatorConfig config_1ms(std::size_t capacity = 4096) {
    AggregatorConfig config;
    config.ticks_per_second = kMicro;
    config.period_seconds = 0.001; // 1000 ticks
    config.budget_fraction = 0.05; // 50 ticks
    config.late_factor = 1.5;      // 1500 ticks
    config.capacity = capacity;
    return config;
}

} // namespace

TEST_CASE("nearest_rank follows the nearest-rank definition", "[timing]") {
    std::vector<std::uint64_t> values;
    for (std::uint64_t v = 1; v <= 100; ++v) {
        values.push_back(v);
    }
    CHECK(hp::timing::nearest_rank(values, 0.50) == 50);
    CHECK(hp::timing::nearest_rank(values, 0.99) == 99);
    CHECK(hp::timing::nearest_rank(values, 0.999) == 100);
    CHECK(hp::timing::nearest_rank(values, 0.0) == 1);
    CHECK(hp::timing::nearest_rank(values, -1.0) == 1);
    CHECK(hp::timing::nearest_rank(values, 1.0) == 100);
    CHECK(hp::timing::nearest_rank(values, 2.0) == 100);
    CHECK(hp::timing::nearest_rank(values, 0.505) == 51);
    CHECK(hp::timing::nearest_rank({}, 0.5) == 0);

    std::vector<std::uint64_t> thousand;
    for (std::uint64_t v = 1; v <= 1000; ++v) {
        thousand.push_back(v);
    }
    CHECK(hp::timing::nearest_rank(thousand, 0.999) == 999);
    CHECK(hp::timing::nearest_rank(thousand, 0.99) == 990);
}

TEST_CASE("CallbackTimer records start, end, frames and tag from the injected clock", "[timing]") {
    ScriptedClock clock{{100, 130, 1100, 1190}};
    CallbackTimer timer(clock.source(kMicro), 16);
    {
        const hp::timing::ScopedCallbackTiming scope(timer, 64, 7);
    }
    const std::uint64_t start = timer.begin();
    timer.end(start, 128, 9);

    std::vector<CallbackRecord> seen;
    CHECK(timer.drain([&](const CallbackRecord& r) { seen.push_back(r); }) == 2);
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].start == 100);
    CHECK(seen[0].end == 130);
    CHECK(seen[0].frames == 64);
    CHECK(seen[0].tag == 7);
    CHECK(seen[1].start == 1100);
    CHECK(seen[1].end == 1190);
    CHECK(seen[1].frames == 128);
    CHECK(seen[1].tag == 9);
    CHECK(timer.dropped() == 0);
}

TEST_CASE("CallbackTimer counts records dropped when the ring is full", "[timing]") {
    ScriptedClock clock{{1}};
    CallbackTimer timer(clock.source(kMicro), 8);
    REQUIRE(timer.capacity() == 8);
    for (int i = 0; i < 20; ++i) {
        timer.end(timer.begin(), 32);
    }
    CHECK(timer.dropped() == 12);
    CHECK(timer.drain([](const CallbackRecord&) {}) == 8);
}

TEST_CASE("CallbackTimer rejects an invalid clock", "[timing]") {
    CHECK_THROWS_AS(CallbackTimer(ClockSource{}, 8), std::invalid_argument);
    CHECK_THROWS_AS(CallbackTimer(ClockSource{&ScriptedClock::now, nullptr, 0}, 8), std::invalid_argument);
    CHECK(hp::timing::steady_clock_source().valid());
}

TEST_CASE("TimingAggregator computes percentiles, misses and late starts", "[timing]") {
    // 1000 callbacks, nominally 1000 ticks apart. Durations cycle 1..100 ticks, so each value
    // appears ten times. Callback 500 starts 1000 ticks late; callback 501 is back on the grid.
    TimingAggregator aggregator(config_1ms());
    for (std::uint64_t i = 0; i < 1000; ++i) {
        const std::uint64_t start = i * 1000 + (i == 500 ? 1000 : 0);
        const std::uint64_t duration = i % 100 + 1;
        REQUIRE(aggregator.add(CallbackRecord{start, start + duration, 48, 0}));
    }
    aggregator.set_dropped(3);
    const auto stats = aggregator.compute();

    CHECK(stats.callbacks == 1000);
    CHECK(stats.duration.samples == 1000);
    CHECK(stats.duration.min_us == 1.0);
    CHECK(stats.duration.p50_us == 50.0);
    CHECK(stats.duration.p99_us == 99.0);
    CHECK(stats.duration.p999_us == 100.0);
    CHECK(stats.duration.max_us == 100.0);
    CHECK(stats.duration.mean_us == 50.5);
    CHECK(stats.deadline_misses == 500); // durations 51..100
    CHECK(stats.budget_us == 50.0);
    CHECK(stats.period_us == 1000.0);

    CHECK(stats.interval.samples == 999);
    CHECK(stats.late_starts == 1);       // the 2000-tick interval into callback 500
    CHECK(stats.interval.max_us == 2000.0);
    CHECK(stats.interval.min_us == 0.0); // callback 501 started right after the late one
    CHECK(stats.interval.p50_us == 1000.0);
    CHECK(stats.dropped == 3);
    CHECK(stats.overflow == 0);
}

TEST_CASE("TimingAggregator is preallocated and counts overflow", "[timing]") {
    TimingAggregator aggregator(config_1ms(4));
    CHECK(aggregator.capacity() == 4);
    for (std::uint64_t i = 0; i < 6; ++i) {
        (void)aggregator.add(CallbackRecord{i * 1000, i * 1000 + 10, 48, 0});
    }
    CHECK(aggregator.size() == 4);
    const auto stats = aggregator.compute();
    CHECK(stats.callbacks == 4);
    CHECK(stats.overflow == 2);
    aggregator.clear();
    CHECK(aggregator.size() == 0);
    CHECK(aggregator.compute().overflow == 0);
    CHECK(aggregator.compute().duration.samples == 0);
    CHECK(aggregator.compute().duration.p99_us == 0.0);
}

TEST_CASE("TimingAggregator rejects invalid configurations", "[timing]") {
    AggregatorConfig config = config_1ms();
    config.ticks_per_second = 0;
    CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
    config = config_1ms();
    config.period_seconds = 0.0;
    CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
    config = config_1ms();
    config.budget_fraction = -1.0;
    CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
    config = config_1ms();
    config.late_factor = 0.0;
    CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
    config = config_1ms();
    config.capacity = 0;
    CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
}

TEST_CASE("TimingAggregator rejects non-finite periods, budgets and late factors", "[timing]") {
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    for (const double bad : {kInf, -kInf, kNaN}) {
        AggregatorConfig config = config_1ms();
        config.period_seconds = bad;
        CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
        config = config_1ms();
        config.late_factor = bad;
        CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
        config = config_1ms();
        config.budget_fraction = bad;
        CHECK_THROWS_AS(TimingAggregator(config), std::invalid_argument);
    }
    // Large but finite values are still accepted; the thresholds saturate.
    AggregatorConfig config = config_1ms();
    config.late_factor = 1e300;
    const TimingAggregator aggregator(config);
    CHECK(aggregator.compute().late_starts == 0);
}

TEST_CASE("timing records flow from a real-time thread to an aggregating thread", "[timing][threads]") {
    // The clock advances by 10 ticks on every read, from any thread that reads it.
    struct Counter {
        std::atomic<std::uint64_t> value{0};
        static std::uint64_t now(void* context) noexcept {
            return static_cast<Counter*>(context)->value.fetch_add(10, std::memory_order_relaxed) + 10;
        }
    } counter;
    CallbackTimer timer(ClockSource{&Counter::now, &counter, kMicro}, 64);
    TimingAggregator aggregator(config_1ms(100'000));
    constexpr int kCallbacks = 20'000;
    std::atomic<bool> done{false};
    std::thread audio([&] {
        for (int i = 0; i < kCallbacks; ++i) {
            const hp::timing::ScopedCallbackTiming scope(timer, 64);
        }
        done.store(true, std::memory_order_release);
    });
    std::size_t drained = 0;
    while (!done.load(std::memory_order_acquire)) {
        drained += timer.drain([&](const CallbackRecord& r) { (void)aggregator.add(r); });
        std::this_thread::yield();
    }
    audio.join();
    drained += timer.drain([&](const CallbackRecord& r) { (void)aggregator.add(r); });
    aggregator.set_dropped(timer.dropped());
    const auto stats = aggregator.compute();
    CHECK(drained + timer.dropped() == kCallbacks);
    CHECK(stats.callbacks == drained);
    CHECK(stats.duration.min_us == 10.0); // end is always the read after start
    CHECK(stats.duration.max_us == 10.0);
}
