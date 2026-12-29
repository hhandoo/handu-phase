// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/meter.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace hp::engine {

MeterChannel::MeterChannel(std::size_t capacity) : ring_(capacity) {}

bool MeterChannel::publish(const MeterFrame& frame) noexcept {
    if (!ring_.try_push(frame)) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    published_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

MeterReading MeterChannel::drain() noexcept {
    MeterReading reading;
    std::array<float, kMaxChannels> max_ms{};
    MeterFrame frame;
    while (ring_.try_pop(frame)) {
        ++reading.blocks;
        reading.channels = std::min(frame.channels, kMaxChannels);
        reading.sample_time = frame.sample_time;
        for (std::uint32_t c = 0; c < reading.channels; ++c) {
            reading.peak[c] = std::max(reading.peak[c], frame.peak[c]);
            max_ms[c] = std::max(max_ms[c], frame.mean_square[c]);
        }
    }
    for (std::uint32_t c = 0; c < reading.channels; ++c) {
        reading.rms[c] = std::sqrt(max_ms[c]);
    }
    return reading;
}

MeterFrame measure_block(const BlockContext& ctx, const float* const* in, std::uint32_t channels) noexcept {
    MeterFrame frame;
    frame.sample_time = ctx.sample_time;
    frame.frames = ctx.frames;
    frame.channels = std::min(channels, kMaxChannels);
    for (std::uint32_t c = 0; c < frame.channels; ++c) {
        const float* row = in[c];
        float peak = 0.0f;
        float sum = 0.0f;
        for (std::uint32_t i = 0; i < ctx.frames; ++i) {
            const float s = row[i];
            const float a = s < 0.0f ? -s : s;
            peak = a > peak ? a : peak; // a NaN sample never raises the peak
            sum += s * s;
        }
        frame.peak[c] = peak;
        frame.mean_square[c] = ctx.frames > 0 ? sum / static_cast<float>(ctx.frames) : 0.0f;
    }
    return frame;
}

MeterTap::MeterTap(std::shared_ptr<MeterChannel> channel) : channel_(std::move(channel)) {
    if (!channel_) {
        throw std::invalid_argument("MeterTap: channel must not be null");
    }
}

void MeterTap::process(const BlockContext& ctx, const float* const* in, float* const* out,
                       std::uint32_t channels) noexcept {
    for (std::uint32_t c = 0; c < channels; ++c) {
        std::copy(in[c], in[c] + ctx.frames, out[c]);
    }
    (void)channel_->publish(measure_block(ctx, in, channels));
}

} // namespace hp::engine
