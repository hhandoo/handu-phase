// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Deterministic processing nodes and helpers for the engine tests.
//
// Arithmetic is limited to IEEE float addition and multiplication (no math library calls), and
// every node produces the same output for any split of the timeline into blocks, so rendered
// output can be compared bit for bit across worker counts and block sizes.

#pragma once

#include "hp/engine/graph.hpp"
#include "hp/engine/node.hpp"
#include "hp/rt/fpenv.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace hp::test {

/// White noise from a 32-bit linear congruential generator; the state carries across blocks.
/// Odd channels are inverted so that channels differ.
class NoiseSource final : public engine::Node {
public:
    explicit NoiseSource(std::uint32_t seed, float gain = 0.25f) : state_(seed == 0 ? 1u : seed), gain_(gain) {}

    void process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t f = 0; f < ctx.frames; ++f) {
            state_ = state_ * 1664525u + 1013904223u;
            const float v = static_cast<float>(static_cast<std::int32_t>(state_)) * (1.0f / 2147483648.0f) * gain_;
            for (std::uint32_t c = 0; c < channels; ++c) {
                out[c][f] = (c & 1u) != 0 ? -v : v;
            }
        }
    }

private:
    std::uint32_t state_;
    float gain_;
};

/// 1.0 at timeline position `at` on every channel, silence elsewhere.
class ImpulseSource final : public engine::Node {
public:
    explicit ImpulseSource(std::int64_t at = 0) : at_(at) {}

    void process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t f = 0; f < ctx.frames; ++f) {
                out[c][f] = (ctx.sample_time + std::int64_t{f} == at_) ? 1.0f : 0.0f;
            }
        }
    }

private:
    std::int64_t at_;
};

/// Constant output; counts destructions so tests can see when a plan released it.
class ConstantSource final : public engine::Node {
public:
    ConstantSource(float value, std::atomic<int>* destroyed = nullptr) : value_(value), destroyed_(destroyed) {}
    ~ConstantSource() override {
        if (destroyed_ != nullptr) {
            destroyed_->fetch_add(1);
        }
    }
    ConstantSource(const ConstantSource&) = delete;
    ConstantSource& operator=(const ConstantSource&) = delete;
    ConstantSource(ConstantSource&&) = delete;
    ConstantSource& operator=(ConstantSource&&) = delete;

    void process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t f = 0; f < ctx.frames; ++f) {
                out[c][f] = value_;
            }
        }
    }

private:
    float value_;
    std::atomic<int>* destroyed_;
};

class Gain final : public engine::Node {
public:
    explicit Gain(float gain) : gain_(gain) {}

    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t f = 0; f < ctx.frames; ++f) {
                out[c][f] = in[c][f] * gain_;
            }
        }
    }

private:
    float gain_;
};

/// Bus: output = the fixed-order sum of the inputs.
class Mixer final : public engine::Node {
public:
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::memcpy(out[c], in[c], sizeof(float) * ctx.frames);
        }
    }
};

/// Stateful one-pole filter run `iterations` times per sample: a stand-in for DSP of adjustable
/// cost whose output depends on all earlier input.
class OnePole final : public engine::Node {
public:
    explicit OnePole(std::uint32_t iterations, float coefficient = 0.5f) : iterations_(iterations), a_(coefficient) {}

    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels && c < engine::kMaxChannels; ++c) {
            float z = z_[c];
            for (std::uint32_t f = 0; f < ctx.frames; ++f) {
                const float x = in[c][f];
                for (std::uint32_t k = 0; k < iterations_; ++k) {
                    z = z * a_ + x * (1.0f - a_);
                }
                out[c][f] = z;
            }
            z_[c] = z;
        }
    }

private:
    std::uint32_t iterations_;
    float a_;
    float z_[engine::kMaxChannels] = {};
};

/// Delays its input by `latency` samples and reports that latency to the plan compiler, like a
/// look-ahead processor.
class LatencyNode final : public engine::Node {
public:
    explicit LatencyNode(std::uint32_t latency) : latency_(latency), history_(std::size_t{latency} * engine::kMaxChannels) {}

    [[nodiscard]] std::uint32_t latency_samples() const noexcept override { return latency_; }

    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        if (latency_ == 0) {
            for (std::uint32_t c = 0; c < channels; ++c) {
                std::memcpy(out[c], in[c], sizeof(float) * ctx.frames);
            }
            return;
        }
        std::uint32_t end = position_;
        for (std::uint32_t c = 0; c < channels && c < engine::kMaxChannels; ++c) {
            float* row = history_.data() + std::size_t{c} * latency_;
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

private:
    std::uint32_t latency_;
    std::uint32_t position_ = 0;
    std::vector<float> history_;
};

/// Copies input to output, then turns flush-to-zero off: a misbehaving plugin.
class FpClobber final : public engine::Node {
public:
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::memcpy(out[c], in[c], sizeof(float) * ctx.frames);
        }
        rt::fp_state_set(rt::fp_without_flush(rt::fp_state_get()));
        calls_.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t calls() const noexcept { return calls_.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> calls_{0};
};

/// Copies input to output and records whether FTZ/DAZ was on when process() was entered.
class FpProbe final : public engine::Node {
public:
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        if (rt::fp_flush_active()) {
            on_.fetch_add(1, std::memory_order_relaxed);
        } else {
            off_.fetch_add(1, std::memory_order_relaxed);
        }
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::memcpy(out[c], in[c], sizeof(float) * ctx.frames);
        }
    }
    [[nodiscard]] std::uint64_t flush_on() const noexcept { return on_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t flush_off() const noexcept { return off_.load(std::memory_order_relaxed); }

private:
    std::atomic<std::uint64_t> on_{0};
    std::atomic<std::uint64_t> off_{0};
};

/// Copies input to output and calls a function (used to provoke real-time rule violations).
class CallbackNode final : public engine::Node {
public:
    using Function = void (*)(void* user) noexcept;
    CallbackNode(Function function, void* user) : function_(function), user_(user) {}

    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::memcpy(out[c], in[c], sizeof(float) * ctx.frames);
        }
        if (function_ != nullptr) {
            function_(user_);
        }
    }

private:
    Function function_;
    void* user_;
};

/// 64-bit FNV-1a over raw bytes.
[[nodiscard]] inline std::uint64_t fnv1a64(const void* data, std::size_t size,
                                           std::uint64_t hash = 14695981039346656037ull) noexcept {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

/// A mixing graph with fan-out, fan-in, a send bus and a latency path:
///   16 noise sources -> 16 filters -> 4 group buses -> master
///   every 4th filter also feeds a send bus, which goes through a look-ahead node into master
///   one filter goes through a look-ahead node before its group bus
/// Edges are added in a scrambled order so that the compiler, not insertion order, decides the
/// summation order. Every call builds fresh nodes (fresh state).
inline engine::GraphDesc make_mix_graph(std::uint32_t max_block, std::uint32_t channels = 2,
                                        std::uint32_t filter_iterations = 4) {
    using engine::NodeId;
    engine::GraphDesc g;
    g.channels = channels;
    g.max_block = max_block;
    g.output = 1000;
    g.version = 1;
    g.add_node(1000, std::make_shared<Mixer>(), "master");
    g.add_node(900, std::make_shared<OnePole>(filter_iterations, 0.7f), "send bus");
    g.add_node(901, std::make_shared<LatencyNode>(37), "send look-ahead");
    g.add_node(950, std::make_shared<LatencyNode>(5), "track 3 look-ahead");
    for (NodeId b = 0; b < 4; ++b) {
        g.add_node(800 + b, std::make_shared<Gain>(0.5f + 0.1f * static_cast<float>(b)), "group " + std::to_string(b));
    }
    for (NodeId t = 0; t < 16; ++t) {
        g.add_node(100 + t, std::make_shared<NoiseSource>(1234u + t * 77u), "source " + std::to_string(t));
        g.add_node(200 + t, std::make_shared<OnePole>(filter_iterations, 0.3f + 0.01f * static_cast<float>(t)),
                   "filter " + std::to_string(t));
    }
    for (NodeId t = 16; t-- > 0;) {
        if (t == 3) {
            g.connect(200 + t, 950);
            g.connect(950, 800 + (t % 4));
        } else {
            g.connect(200 + t, 800 + (t % 4));
        }
        g.connect(100 + t, 200 + t);
        if (t % 4 == 0) {
            g.connect(200 + t, 900);
        }
    }
    g.connect(901, 1000);
    g.connect(900, 901);
    for (NodeId b = 4; b-- > 0;) {
        g.connect(800 + b, 1000);
    }
    return g;
}

} // namespace hp::test
