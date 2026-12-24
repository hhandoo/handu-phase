// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: processing-node interface.

#pragma once

#include <cstdint>

namespace hp::engine {

using NodeId = std::uint32_t;

/// Maximum channel count of a render plan.
inline constexpr std::uint32_t kMaxChannels = 8;

/// Scheduling domain of a node. Every node carries the label so that ahead-of-time processing of
/// non-live paths can be added without changing the node interface. All nodes currently run in
/// the live domain.
enum class Domain : std::uint8_t {
    Live = 0,
    Ahead = 1,
};

/// Description of one processing call. The block size is a per-call value between 1 and the
/// plan's maximum block size; nodes must produce the same output for any split of the timeline
/// into blocks.
struct BlockContext {
    std::uint32_t frames = 0;     ///< frames in this call
    std::int64_t sample_time = 0; ///< timeline position of the first frame, in samples
    double sample_rate = 48000.0;
};

class Node {
public:
    Node() = default;
    virtual ~Node() = default;
    Node(const Node&) = delete;
    Node& operator=(const Node&) = delete;
    Node(Node&&) = delete;
    Node& operator=(Node&&) = delete;

    /// Not real-time. Called by the graph owner before the node first appears in a published plan
    /// and again, while the node is in no live plan, whenever the format changes.
    virtual void prepare(double sample_rate, std::uint32_t max_block, std::uint32_t channels) {
        (void)sample_rate;
        (void)max_block;
        (void)channels;
    }

    /// Not real-time. Delay, in samples, that this node adds between its input and its output.
    /// The plan compiler reads it to align parallel paths (latency compensation).
    [[nodiscard]] virtual std::uint32_t latency_samples() const noexcept { return 0; }

    /// Real-time. `in` holds the fixed-order sum of all inputs (silence if there are none) and
    /// `out` must be written completely. Both have `channels` rows of ctx.frames samples and do
    /// not alias. Must not allocate, lock, wait, perform I/O or throw.
    virtual void process(const BlockContext& ctx, const float* const* in, float* const* out,
                         std::uint32_t channels) noexcept = 0;
};

} // namespace hp::engine
