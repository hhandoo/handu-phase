// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_render: built-in deterministic processing nodes.
//
// These nodes exist for headless rendering, render-hash tests and measurement harnesses. Their
// arithmetic is limited to IEEE float addition and multiplication and integer operations (no
// math-library calls), and each produces the same output for any split of the timeline into
// blocks. With the build's floating-point settings (no contraction into fused multiply-add) the
// output is therefore the same on every supported compiler for x86-64.
//
// Core library: C++20 standard library only.

#pragma once

#include "hp/engine/node.hpp"

#include <cstdint>
#include <vector>

namespace hp::render {

/// White noise from a 32-bit linear congruential generator; the state carries across blocks.
/// Odd channels are inverted so that channels differ.
class NoiseSource final : public engine::Node {
public:
    explicit NoiseSource(std::uint32_t seed, float gain = 0.25f) noexcept;
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;

private:
    std::uint32_t state_;
    float gain_;
};

/// `value` at timeline position `at` on every channel, silence elsewhere.
class ImpulseSource final : public engine::Node {
public:
    explicit ImpulseSource(std::int64_t at = 0, float value = 1.0f) noexcept : at_(at), value_(value) {}
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;

private:
    std::int64_t at_;
    float value_;
};

/// Writes silence.
class SilenceSource final : public engine::Node {
public:
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;
};

/// out = in * gain.
class Gain final : public engine::Node {
public:
    explicit Gain(float gain) noexcept : gain_(gain) {}
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;

private:
    float gain_;
};

/// Bus: out = the fixed-order sum of the inputs.
class Mixer final : public engine::Node {
public:
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;
};

/// Stateful one-pole low-pass filter run `iterations` times per sample: DSP of adjustable cost
/// whose output depends on all earlier input.
class OnePole final : public engine::Node {
public:
    explicit OnePole(std::uint32_t iterations, float coefficient = 0.5f) noexcept
        : iterations_(iterations), a_(coefficient), b_(1.0f - coefficient) {}
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;

private:
    std::uint32_t iterations_;
    float a_;
    float b_;
    float z_[engine::kMaxChannels] = {};
};

/// Delays its input by `latency` samples and reports that latency, like a look-ahead processor.
class LatencyNode final : public engine::Node {
public:
    /// Not real-time (allocates the history).
    explicit LatencyNode(std::uint32_t latency);
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override { return latency_; }
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;

private:
    std::uint32_t latency_;
    std::uint32_t position_ = 0;
    std::vector<float> history_;
};

} // namespace hp::render
