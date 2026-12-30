// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/engine.hpp"

#include "hp/rtcheck/rtcheck.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <thread>

namespace hp::engine {

std::string_view library_name() noexcept {
    return "hp_engine";
}

namespace {

/// Single-writer counter increment (the audio thread): a relaxed load and store, no RMW.
void bump(std::atomic<std::uint64_t>& counter, std::uint64_t amount) noexcept {
    counter.store(counter.load(std::memory_order_relaxed) + amount, std::memory_order_relaxed);
}

} // namespace

Engine::Engine(const EngineConfig& config)
    : domain_(config.retire_reserve),
      slot_(domain_.register_reader()),
      plan_(domain_),
      pool_(config.pool),
      xrun_(config.xrun),
      detector_(config.xrun_detector),
      clock_now_(config.clock_now),
      clock_context_(config.clock_context),
      cost_clock_(config.cost_clock.valid() ? config.cost_clock : steady_cost_clock()),
      gate_(config.parallel_gate, cost_clock_.ticks_per_second) {
    if (!slot_.valid()) {
        // The domain is private to this engine and has many slots, so this cannot happen.
        throw std::logic_error("hp::engine::Engine: no epoch reader slot");
    }
}

Engine::~Engine() {
    // Helpers may still be inside the current plan's work() after the last process() returned.
    // They leave within the time it takes them to notice the block is complete (or to come back
    // from a test hook); wait for that before the plan can be destroyed.
    while (pool_ != nullptr && !pool_->helpers_idle()) {
        std::this_thread::yield();
    }
    if (in_section_) {
        domain_.exit(slot_);
    }
    domain_.unregister_reader(slot_);
}

void Engine::publish(std::unique_ptr<RenderPlan> plan) {
    plan_.publish(std::move(plan));
}

std::size_t Engine::collect() {
    return domain_.reclaim();
}

std::size_t Engine::retired_pending() const {
    return domain_.pending();
}

void Engine::process(const BlockContext& ctx, float* const* out, std::uint32_t out_channels,
                     const CallbackInfo& info) noexcept {
    const rtcheck::ScopedRealtime realtime;
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    if (xrun_ != nullptr) {
        if (info.stream_restarted) {
            detector_.reset();
        }
        detector_.observe(CallbackObservation{info.start_ticks, ctx.sample_time, ctx.frames, ctx.sample_rate,
                                              info.device_discontinuity},
                          *xrun_);
    }

    // Epoch read-side section. Helpers are not epoch readers, so the audio thread holds the
    // section for them: it is left at the end of a callback only if no helper is inside a job,
    // otherwise it stays open (the slot keeps its older epoch, which protects every plan retired
    // since) and is renewed at the start of the first later callback that finds the helpers idle.
    // Neither path waits. helpers_idle() is read with no run open, so a true result means no
    // helper is in, or can still enter, any plan rendered so far.
    if (!in_section_ || helpers_idle()) {
        domain_.enter(slot_);
        in_section_ = true;
    } else {
        held_sections_.fetch_add(1, std::memory_order_relaxed);
    }
    render(ctx, out, out_channels);
    if (helpers_idle()) {
        domain_.exit(slot_);
        in_section_ = false;
    }

    if (xrun_ != nullptr && clock_now_ != nullptr && info.budget_ticks != 0 && info.start_ticks != 0) {
        const std::uint64_t end = clock_now_(clock_context_);
        // Saturating: a budget that would pass the end of the tick range has no deadline.
        const std::uint64_t deadline = info.budget_ticks > std::numeric_limits<std::uint64_t>::max() - info.start_ticks
                                           ? std::numeric_limits<std::uint64_t>::max()
                                           : info.start_ticks + info.budget_ticks;
        if (end > deadline) {
            xrun_->deadline_miss(ctx.sample_time, end - deadline);
        }
    }
}

void Engine::render(const BlockContext& ctx, float* const* out, std::uint32_t out_channels) noexcept {
    RenderPlan* plan = plan_.load();
    const std::size_t total_bytes = sizeof(float) * ctx.frames;
    if (plan == nullptr) {
        for (std::uint32_t c = 0; c < out_channels; ++c) {
            std::memset(out[c], 0, total_bytes);
        }
        silent_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    plan_latency_.store(plan->output_latency(), std::memory_order_relaxed);
    version_seen_.store(plan->version(), std::memory_order_relaxed);

    std::uint32_t done = 0;
    while (done < ctx.frames) {
        const std::uint32_t chunk = std::min(ctx.frames - done, plan->max_block());
        BlockContext block = ctx;
        block.frames = chunk;
        block.sample_time = ctx.sample_time + std::int64_t{done};
        // Cost gate: a cheap block renders on this thread without calling the pool.
        unsigned helpers = 0;
        const unsigned workers = pool_ != nullptr ? pool_->worker_count() : 0;
        if (workers != 0 && plan->parallelism() >= 2) {
            helpers = gate_.decide(chunk, ctx.sample_rate, plan->parallelism(), workers);
            if (helpers == 0) {
                bump(serial_by_cost_, 1);
            } else {
                bump(parallel_blocks_, 1);
                bump(helpers_requested_, helpers);
            }
        }
        plan->execute(block, pool_, helpers, cost_clock_);
        const std::uint64_t cost = plan->last_block_cost();
        gate_.observe(cost, chunk, ctx.sample_rate);
        cost_estimate_.store(gate_.estimate(), std::memory_order_relaxed);
        gate_switches_.store(gate_.switches(), std::memory_order_relaxed);
        gate_probes_.store(gate_.probes(), std::memory_order_relaxed);
        if (cost > max_cost_.load(std::memory_order_relaxed)) {
            max_cost_.store(cost, std::memory_order_relaxed);
        }
        const std::size_t bytes = sizeof(float) * chunk;
        for (std::uint32_t c = 0; c < out_channels; ++c) {
            if (c < plan->channels()) {
                std::memcpy(out[c] + done, plan->output(c), bytes);
            } else {
                std::memset(out[c] + done, 0, bytes);
            }
        }
        done += chunk;
    }
}

} // namespace hp::engine
