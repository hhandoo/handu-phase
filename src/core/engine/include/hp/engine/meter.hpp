// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: level metering from the audio thread to a display thread.
//
// MeterTap is a pass-through node that measures the peak and the mean square of every channel of
// each block it processes and publishes one MeterFrame per block into a MeterChannel. The
// channel is a bounded single-producer, single-consumer ring (hp::rt::SpscRing): the audio thread
// never waits, allocates or locks; when the ring is full the frame is dropped and counted. The
// display thread calls MeterChannel::drain() at its own pace and gets the largest values since
// the previous drain.
//
// Only multiplication, addition and comparison run on the audio thread; the square root of the
// mean square is taken in drain().

#pragma once

#include "hp/engine/node.hpp"
#include "hp/rt/spsc_ring.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace hp::engine {

struct MeterFrame {
    std::int64_t sample_time = 0; ///< timeline position of the block's first frame
    std::uint32_t frames = 0;
    std::uint32_t channels = 0;
    std::array<float, kMaxChannels> peak{};        ///< largest absolute sample per channel
    std::array<float, kMaxChannels> mean_square{}; ///< mean of the squared samples per channel
};

struct MeterReading {
    std::uint32_t blocks = 0;   ///< frames (blocks) drained; 0 means no new data
    std::uint32_t channels = 0; ///< channel count of the latest block
    std::int64_t sample_time = 0; ///< position of the latest block
    std::array<float, kMaxChannels> peak{}; ///< largest peak over the drained blocks
    std::array<float, kMaxChannels> rms{};  ///< largest block RMS over the drained blocks
};

class MeterChannel {
public:
    /// Not real-time. `capacity` blocks are buffered (rounded up to a power of two).
    explicit MeterChannel(std::size_t capacity = 256);

    /// Real-time, the single producer. Returns false (and counts a drop) if the ring is full.
    bool publish(const MeterFrame& frame) noexcept;

    /// Not real-time, the single consumer. Pops everything queued and combines it.
    [[nodiscard]] MeterReading drain() noexcept;

    /// Blocks dropped because the ring was full (any thread).
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
    /// Blocks published successfully (any thread).
    [[nodiscard]] std::uint64_t published() const noexcept { return published_.load(std::memory_order_relaxed); }

private:
    rt::SpscRing<MeterFrame> ring_;
    std::atomic<std::uint64_t> dropped_{0};
    std::atomic<std::uint64_t> published_{0};
};

/// Pass-through node (out = in) that meters its input into a MeterChannel.
class MeterTap final : public Node {
public:
    /// Not real-time. `channel` must not be null; it may outlive the node.
    explicit MeterTap(std::shared_ptr<MeterChannel> channel);

    void process(const BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;

    [[nodiscard]] const std::shared_ptr<MeterChannel>& channel() const noexcept { return channel_; }

private:
    std::shared_ptr<MeterChannel> channel_;
};

/// Measures one block (used by MeterTap; exposed for tests). Real-time safe.
[[nodiscard]] MeterFrame measure_block(const BlockContext& ctx, const float* const* in,
                                       std::uint32_t channels) noexcept;

} // namespace hp::engine
