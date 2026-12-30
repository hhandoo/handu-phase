// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: cost gate for parallel rendering.
//
// Waking helper threads only pays when a block is expensive. The M2.1 timing runs showed that on
// a cheap block (the 16-track test graph costs well under 0.5 ms of a 10 ms block) about nine in
// ten woken helpers arrive after the caller has already finished the block, and that the wake-up
// calls and the occasional helper that is pre-empted while it holds a node cost more than the
// parallelism saves. The gate therefore renders a block in parallel only when its measured cost
// says it is worth it, and then asks for as many helpers as the cost can keep busy.
//
// Measure. RenderPlan::execute() reports the serial-equivalent cost of each block: the sum of
// the time each node took, whichever thread ran it. A block rendered serially is timed as a whole
// (two clock reads per block); a block rendered in parallel is timed per node (two clock reads per
// node, only in parallel blocks, which the gate opens only for blocks that cost at least
// min_parallel_us, so the clock reads are a negligible share of the block). Both measures are
// comparable, so the estimate does not jump when the mode changes.
//
// Estimate. A decaying peak of the cost: it rises at once to the smaller of the last two block
// costs (a sustained rise is followed after two blocks, a single outlier such as an audio thread
// pre-empted in the middle of a serial block is ignored; confirm_rise = false follows a single
// block) and falls by 1/fall_divisor of itself per block (the default 64 halves it in about 44
// blocks, about 0.4 s at a 10 ms block), so a cheap block now and then does not switch an
// expensive graph back to serial.
//
// Decide. Every block, on the audio thread, with no allocation, lock or system call:
//   enter    = max(min_parallel_us, budget_fraction * block budget)  (budget = frames / rate)
//   leave    = serial_ratio * enter                                    (hysteresis)
//   serial mode switches to parallel when estimate >= enter, parallel switches back when
//   estimate < leave. In serial mode the block runs on the caller and the pool is not called.
//   In parallel mode the block asks for
//     helpers = clamp(ceil(estimate / per_helper_us) - 1, 0, min(parallelism - 1, workers))
//   and a result of 0 also renders on the caller alone.
//
// Defaults. budget_fraction 0.25: a block that one thread finishes in a quarter of its budget
// leaves three quarters of margin, and parallel rendering would only add wake-up calls and the
// risk of a pre-empted helper holding a node (helper wake-to-run latency was measured at about
// 0.1-0.2 ms with tails of about 30 ms). min_parallel_us 500: at small periods (64 frames at 48
// kHz is a 1.33 ms budget) a block below 0.5 ms is over before most woken helpers arrive.
// per_helper_us 500: each helper should find at least about 2.5 times the typical wake-up latency
// of work. serial_ratio 0.6 keeps a graph whose cost hovers around the threshold in one mode.
//
// Forcing. A zero threshold (budget_fraction == 0 and min_parallel_us == 0, see
// ParallelGateOptions::always_parallel()) disables the gate: every block asks for
// min(parallelism - 1, workers) helpers, as before the gate existed. Tests and render-hash tests
// use it so that the parallel path stays exercised. An Engine without a cost clock cannot
// measure and also behaves this way (but the Engine supplies a portable clock by default).

#pragma once

#include <cstdint>

namespace hp::engine {

/// Monotonic tick source for cost measurement. `now` must be real-time safe and callable from
/// any thread (it is read by the audio thread and by pool helpers).
struct CostClock {
    std::uint64_t (*now)(void* context) noexcept = nullptr;
    void* context = nullptr;
    std::uint64_t ticks_per_second = 0;

    [[nodiscard]] bool valid() const noexcept { return now != nullptr && ticks_per_second != 0; }
};

/// A std::chrono::steady_clock clock in nanoseconds (the Engine's default cost clock).
[[nodiscard]] CostClock steady_cost_clock() noexcept;

struct ParallelGateOptions {
    /// Go parallel when the estimated cost reaches this fraction of the block's real-time budget
    /// (frames / sample rate) ...
    double budget_fraction = 0.25;
    /// ... or this many microseconds, whichever is larger.
    double min_parallel_us = 500.0;
    /// Go back to serial when the estimate falls below serial_ratio times the parallel threshold.
    /// In [0, 1].
    double serial_ratio = 0.6;
    /// Cost, in microseconds, that justifies one more thread on a block. Greater than zero.
    double per_helper_us = 500.0;
    /// The estimate falls by estimate / fall_divisor per block. At least 1.
    std::uint32_t fall_divisor = 64;
    /// The estimate rises to the smaller of the last two block costs (true) or to the last block
    /// cost (false).
    bool confirm_rise = true;

    /// Options that make every block parallel (threshold 0).
    [[nodiscard]] static ParallelGateOptions always_parallel() noexcept {
        ParallelGateOptions options;
        options.budget_fraction = 0.0;
        options.min_parallel_us = 0.0;
        return options;
    }
    /// True for a zero threshold: the gate never chooses serial rendering.
    [[nodiscard]] bool forces_parallel() const noexcept { return budget_fraction <= 0.0 && min_parallel_us <= 0.0; }
};

/// The policy. Not thread-safe: one audio thread calls decide() and observe().
class ParallelGate {
public:
    /// Not real-time. Throws std::invalid_argument for options outside their ranges or a zero
    /// tick rate.
    ParallelGate(const ParallelGateOptions& options, std::uint64_t ticks_per_second);

    /// Real-time. Helpers to ask for on the next block of `frames` frames at `sample_rate` for a
    /// plan of `parallelism` with a pool of `workers` helpers; 0 means render serially on the
    /// caller without calling the pool. Always 0 when parallelism < 2 or workers == 0.
    [[nodiscard]] unsigned decide(std::uint32_t frames, double sample_rate, std::uint32_t parallelism,
                                  unsigned workers) noexcept;

    /// Real-time. Feeds the serial-equivalent cost of the block just rendered, in ticks.
    void observe(std::uint64_t cost_ticks) noexcept;

    /// Current cost estimate, in ticks.
    [[nodiscard]] std::uint64_t estimate() const noexcept { return estimate_; }
    /// True while the gate is in parallel mode (always true when forced).
    [[nodiscard]] bool parallel_mode() const noexcept { return forced_ || parallel_; }
    [[nodiscard]] bool forced() const noexcept { return forced_; }
    /// Times the mode changed between serial and parallel.
    [[nodiscard]] std::uint64_t switches() const noexcept { return switches_; }
    /// Threshold to enter parallel mode for a block, in ticks (0 when forced).
    [[nodiscard]] std::uint64_t enter_threshold(std::uint32_t frames, double sample_rate) const noexcept;

private:
    double budget_fraction_;
    double min_ticks_;
    double serial_ratio_;
    double per_helper_ticks_;
    double ticks_per_second_;
    std::uint32_t fall_divisor_;
    bool confirm_rise_;
    bool forced_;
    bool parallel_ = false;
    bool have_last_ = false;
    std::uint64_t last_cost_ = 0;
    std::uint64_t estimate_ = 0;
    std::uint64_t switches_ = 0;
};

} // namespace hp::engine
