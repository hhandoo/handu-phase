// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/audio/engine_callback.hpp"

#include <cstring>

namespace hp::audio {

void EngineRenderCallback::render(const RenderBlock& block) noexcept {
    const std::int64_t position = timeline_.load(std::memory_order_relaxed);
    engine::BlockContext ctx;
    ctx.frames = block.frames;
    ctx.sample_time = position;
    ctx.sample_rate = block.sample_rate;
    engine::CallbackInfo info;
    info.start_ticks = block.wake_ticks;
    info.budget_ticks = block.budget_ticks;
    info.stream_restarted = block.first_block;
    const bool restart_after_run = block.first_block && started_before_;
    info.device_discontinuity = block.device_underrun || restart_after_run;
    if (block.first_block) {
        if (started_before_) {
            restarts_.fetch_add(1, std::memory_order_relaxed);
        }
        started_before_ = true;
    }
    engine_.process(ctx, block.out, block.channels, info);
    if (policy_ == OutputPolicy::Silence) {
        for (std::uint32_t c = 0; c < block.channels; ++c) {
            std::memset(block.out[c], 0, sizeof(float) * block.frames);
        }
    }
    timeline_.store(position + std::int64_t{block.frames}, std::memory_order_relaxed);
    blocks_.fetch_add(1, std::memory_order_relaxed);
}

} // namespace hp::audio
