// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: audio engine core (processing graph, render plan, worker pool, engine front end).
// Core library: C++20 standard library only, no operating-system or UI headers.
//
//   node.hpp         processing-node interface
//   graph.hpp        graph description and the plan compiler (cycle rejection, latency compensation)
//   graph_controller.hpp  main-thread graph owner: prepare, publish, restart a node out of the plan
//   render_plan.hpp  immutable compiled plan and the dependency-counter scheduler
//   worker_pool.hpp  abstract worker pool, inline and portable implementations
//   delay_line.hpp   latency-compensation delay line
//   xrun.hpp         late-start, deadline-miss and discontinuity accounting
//   latency.hpp      latency reporting and loopback calibration
//
// Engine (this header) owns the plan that the audio thread renders. A non-real-time thread
// compiles a new plan and calls publish(), which swaps it in with one atomic exchange; the audio
// thread picks it up at its next callback. The previous plan is retired to an epoch domain and
// freed by a later collect() on a non-real-time thread once the audio thread can no longer be
// using it. The audio thread never allocates, frees, locks or waits for the publisher.
//
// Helper threads of the worker pool may still be inside a plan's work() after process() has
// returned (the pool never makes the audio thread wait for them). The audio thread therefore
// keeps its epoch read-side section open across callbacks while any helper is inside a job, so a
// plan retired in the meantime is not freed under a helper; see process().
//
// Parallel rendering is gated on measured block cost (parallel_gate.hpp). The Engine owns the
// gate: before every block it asks the gate how many helpers to request (none on a cheap block,
// which then renders on the audio thread without calling the pool) and after the block it feeds
// the gate the plan's measured serial-equivalent cost. The gate's estimate carries across plan
// switches. A more expensive plan sets it after its second block, so its third block is the first
// parallel one; a block whose cost reached its real-time budget makes the next block a parallel
// probe at once (parallel_gate.hpp).
//
// Switching plans does not carry per-plan state across: latency-compensation delay lines start
// silent in the new plan. Node state lives in the nodes, which the plans share.

#pragma once

#include "hp/engine/node.hpp"
#include "hp/engine/parallel_gate.hpp"
#include "hp/engine/render_plan.hpp"
#include "hp/engine/worker_pool.hpp"
#include "hp/engine/xrun.hpp"
#include "hp/rt/epoch.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>

namespace hp::engine {

/// Name of this library as used in build checks and diagnostics.
[[nodiscard]] std::string_view library_name() noexcept;

struct EngineConfig {
    /// Helper threads for parallel rendering; null renders serially on the audio thread. Must
    /// outlive the engine.
    IWorkerPool* pool = nullptr;
    /// Receives late-start and discontinuity events; null disables xrun accounting. Must outlive
    /// the engine.
    IXrunAccounting* xrun = nullptr;
    XrunDetectorConfig xrun_detector{};
    /// Clock read at the end of every callback to detect deadline misses (see
    /// CallbackInfo::budget_ticks). Must be real-time safe and tick at
    /// xrun_detector.ticks_per_second. Null disables deadline-miss detection.
    std::uint64_t (*clock_now)(void* context) noexcept = nullptr;
    void* clock_context = nullptr;
    /// Retired plans that can be pending before retire() has to grow its list.
    std::size_t retire_reserve = 16;
    /// Cost gate for parallel rendering (parallel_gate.hpp). ParallelGateOptions::always_parallel()
    /// makes every block with a usable plan and pool parallel (tests, render-hash tests).
    ParallelGateOptions parallel_gate{};
    /// Clock that measures block costs for the gate; read on the audio thread and on pool helpers.
    /// Separate from clock_now so that a scripted deadline clock sees only its own reads. An
    /// invalid clock (the default) selects steady_cost_clock().
    CostClock cost_clock{};
};

/// Per-callback information from the device back end.
struct CallbackInfo {
    std::uint64_t start_ticks = 0;     ///< clock at callback entry (0 if not measured)
    bool device_discontinuity = false; ///< the back end reported lost or glitched data
    /// Time the callback may take, in clock ticks; 0 disables the deadline check. A callback
    /// whose end (read from EngineConfig::clock_now) is later than start_ticks + budget_ticks is
    /// reported as a deadline miss.
    std::uint64_t budget_ticks = 0;
    /// First callback of a newly started stream: the xrun detector forgets the previous callback
    /// so that the gap before a deliberate restart is not counted as a late start.
    bool stream_restarted = false;
};

class Engine {
public:
    /// Not real-time. Throws std::invalid_argument for an invalid xrun detector or gate
    /// configuration.
    explicit Engine(const EngineConfig& config = {});
    /// Not real-time. The caller guarantees that process() is no longer running. Waits (yielding)
    /// until no pool helper is inside a job, then releases the plans.
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    Engine(Engine&&) = delete;
    Engine& operator=(Engine&&) = delete;

    /// Not real-time, one publishing thread at a time. Makes `plan` (may be null: silence) the plan
    /// for the next callback and retires the previous one.
    void publish(std::unique_ptr<RenderPlan> plan);

    /// Not real-time. Frees retired plans that the audio thread can no longer hold; returns how
    /// many were freed.
    std::size_t collect();

    /// Retired plans not yet freed.
    [[nodiscard]] std::size_t retired_pending() const;

    /// Real-time, the single audio thread. Renders ctx.frames frames into out[0..out_channels),
    /// each of which must hold ctx.frames samples. Calls longer than the plan's maximum block
    /// are split into several blocks. Writes silence when no plan is published; channels beyond
    /// the plan's channel count are silent.
    void process(const BlockContext& ctx, float* const* out, std::uint32_t out_channels,
                 const CallbackInfo& info = {}) noexcept;

    /// Statistics (relaxed snapshots, any thread).
    [[nodiscard]] std::uint64_t callbacks() const noexcept { return callbacks_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t silent_callbacks() const noexcept {
        return silent_.load(std::memory_order_relaxed);
    }
    /// Version of the plan used by the latest callback (0 before the first rendered plan).
    [[nodiscard]] std::uint64_t plan_version_seen() const noexcept {
        return version_seen_.load(std::memory_order_relaxed);
    }
    /// Output latency of the plan used by the latest callback (RenderPlan::output_latency()).
    [[nodiscard]] std::uint32_t plan_latency_seen() const noexcept {
        return plan_latency_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] IWorkerPool* pool() const noexcept { return pool_; }
    /// Callbacks that started while a pool helper was still inside a job of an earlier callback,
    /// so the epoch section was kept open instead of renewed.
    [[nodiscard]] std::uint64_t held_sections() const noexcept {
        return held_sections_.load(std::memory_order_relaxed);
    }

    /// Cost-gate statistics. A block is one plan execution (a callback longer than the plan's
    /// maximum block is several). Only blocks for which parallel rendering was possible (a pool
    /// with helpers and a plan whose parallelism is 2 or more) are counted.
    /// Blocks the gate rendered on the audio thread alone because they were cheap.
    [[nodiscard]] std::uint64_t serial_by_cost_blocks() const noexcept {
        return serial_by_cost_.load(std::memory_order_relaxed);
    }
    /// Blocks handed to the pool with at least one helper requested. The pool may still run such
    /// a block on the audio thread alone (its serial-run counter counts those).
    [[nodiscard]] std::uint64_t parallel_blocks() const noexcept {
        return parallel_blocks_.load(std::memory_order_relaxed);
    }
    /// Sum, over parallel blocks, of the helpers requested.
    [[nodiscard]] std::uint64_t helpers_requested() const noexcept {
        return helpers_requested_.load(std::memory_order_relaxed);
    }
    /// Times the gate changed between serial and parallel mode.
    [[nodiscard]] std::uint64_t gate_switches() const noexcept {
        return gate_switches_.load(std::memory_order_relaxed);
    }
    /// Blocks the gate handed to the pool while in serial mode, as a probe after an over-budget
    /// block (counted in parallel_blocks() too).
    [[nodiscard]] std::uint64_t gate_probes() const noexcept {
        return gate_probes_.load(std::memory_order_relaxed);
    }
    /// Current cost estimate, and the largest single block cost measured so far, in cost-clock
    /// ticks (cost_ticks_per_second() per second).
    [[nodiscard]] std::uint64_t cost_estimate_ticks() const noexcept {
        return cost_estimate_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t max_block_cost_ticks() const noexcept {
        return max_cost_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t cost_ticks_per_second() const noexcept { return cost_clock_.ticks_per_second; }
    /// True when the gate is configured to force parallel rendering.
    [[nodiscard]] bool gate_forced() const noexcept { return gate_.forced(); }

private:
    void render(const BlockContext& ctx, float* const* out, std::uint32_t out_channels) noexcept;

    // Declaration order matters: plan_ refers to domain_ and must be destroyed first.
    rt::EpochDomain domain_;
    rt::EpochDomain::ReaderSlot slot_;
    rt::RcuPtr<RenderPlan> plan_;
    IWorkerPool* pool_;
    IXrunAccounting* xrun_;
    XrunDetector detector_;
    std::uint64_t (*clock_now_)(void*) noexcept;
    void* clock_context_;
    std::atomic<std::uint64_t> callbacks_{0};
    std::atomic<std::uint64_t> silent_{0};
    std::atomic<std::uint64_t> version_seen_{0};
    std::atomic<std::uint32_t> plan_latency_{0};
    std::atomic<std::uint64_t> held_sections_{0};
    bool in_section_ = false; // audio thread only: the epoch read-side section is open
    CostClock cost_clock_;
    ParallelGate gate_; // audio thread only
    std::atomic<std::uint64_t> serial_by_cost_{0};
    std::atomic<std::uint64_t> parallel_blocks_{0};
    std::atomic<std::uint64_t> helpers_requested_{0};
    std::atomic<std::uint64_t> gate_switches_{0};
    std::atomic<std::uint64_t> gate_probes_{0};
    std::atomic<std::uint64_t> cost_estimate_{0};
    std::atomic<std::uint64_t> max_cost_{0};

    [[nodiscard]] bool helpers_idle() const noexcept { return pool_ == nullptr || pool_->helpers_idle(); }
};

} // namespace hp::engine
