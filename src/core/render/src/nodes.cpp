// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/render/nodes.hpp"

#include <cstring>

namespace hp::render {

NoiseSource::NoiseSource(std::uint32_t seed, float gain) noexcept : state_(seed == 0 ? 1u : seed), gain_(gain) {}

void NoiseSource::process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                          std::uint32_t channels) noexcept {
    for (std::uint32_t f = 0; f < ctx.frames; ++f) {
        state_ = state_ * 1664525u + 1013904223u;
        const float v = static_cast<float>(static_cast<std::int32_t>(state_)) * (1.0f / 2147483648.0f) * gain_;
        for (std::uint32_t c = 0; c < channels; ++c) {
            out[c][f] = (c & 1u) != 0 ? -v : v;
        }
    }
}

void ImpulseSource::process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                            std::uint32_t channels) noexcept {
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::uint32_t f = 0; f < ctx.frames; ++f) {
            out[c][f] = (ctx.sample_time + std::int64_t{f} == at_) ? value_ : 0.0f;
        }
    }
}

void SilenceSource::process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                            std::uint32_t channels) noexcept {
    for (std::uint32_t c = 0; c < channels; ++c) {
        std::memset(out[c], 0, sizeof(float) * ctx.frames);
    }
}

void Gain::process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                   std::uint32_t channels) noexcept {
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::uint32_t f = 0; f < ctx.frames; ++f) {
            out[c][f] = in[c][f] * gain_;
        }
    }
}

void Mixer::process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                    std::uint32_t channels) noexcept {
    for (std::uint32_t c = 0; c < channels; ++c) {
        std::memcpy(out[c], in[c], sizeof(float) * ctx.frames);
    }
}

void OnePole::process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                      std::uint32_t channels) noexcept {
    for (std::uint32_t c = 0; c < channels && c < engine::kMaxChannels; ++c) {
        float z = z_[c];
        for (std::uint32_t f = 0; f < ctx.frames; ++f) {
            const float x = in[c][f] * b_;
            for (std::uint32_t k = 0; k < iterations_; ++k) {
                const float decayed = z * a_;
                z = decayed + x;
            }
            out[c][f] = z;
        }
        z_[c] = z;
    }
}

LatencyNode::LatencyNode(std::uint32_t latency)
    : latency_(latency), history_(static_cast<std::size_t>(latency) * engine::kMaxChannels, 0.0f) {}

void LatencyNode::process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                          std::uint32_t channels) noexcept {
    if (latency_ == 0) {
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::memcpy(out[c], in[c], sizeof(float) * ctx.frames);
        }
        return;
    }
    std::uint32_t end = position_;
    for (std::uint32_t c = 0; c < channels && c < engine::kMaxChannels; ++c) {
        float* row = history_.data() + static_cast<std::size_t>(c) * latency_;
        std::uint32_t pos = position_;
        for (std::uint32_t f = 0; f < ctx.frames; ++f) {
            const float delayed = row[pos];
            row[pos] = in[c][f];
            out[c][f] = delayed;
            pos = pos + 1 == latency_ ? 0 : pos + 1;
        }
        end = pos;
    }
    position_ = end;
}

} // namespace hp::render
