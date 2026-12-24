// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/engine.hpp"

#include "hp/rtcheck/rtcheck.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace hp::engine {

std::string_view library_name() noexcept {
    return "hp_engine";
}

Engine::Engine(const EngineConfig& config)
    : domain_(config.retire_reserve),
      slot_(domain_.register_reader()),
      plan_(domain_),
      pool_(config.pool),
      xrun_(config.xrun),
      detector_(config.xrun_detector) {
    if (!slot_.valid()) {
        // The domain is private to this engine and has many slots, so this cannot happen.
        throw std::logic_error("hp::engine::Engine: no epoch reader slot");
    }
}

Engine::~Engine() {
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
        detector_.observe(CallbackObservation{info.start_ticks, ctx.sample_time, ctx.frames, ctx.sample_rate,
                                              info.device_discontinuity},
                          *xrun_);
    }

    const rt::EpochGuard guard(domain_, slot_);
    RenderPlan* plan = plan_.load();
    const std::size_t total_bytes = sizeof(float) * ctx.frames;
    if (plan == nullptr) {
        for (std::uint32_t c = 0; c < out_channels; ++c) {
            std::memset(out[c], 0, total_bytes);
        }
        silent_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    version_seen_.store(plan->version(), std::memory_order_relaxed);

    std::uint32_t done = 0;
    while (done < ctx.frames) {
        const std::uint32_t chunk = std::min(ctx.frames - done, plan->max_block());
        BlockContext block = ctx;
        block.frames = chunk;
        block.sample_time = ctx.sample_time + std::int64_t{done};
        plan->execute(block, pool_);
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
