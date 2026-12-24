// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: multi-channel integer-sample delay line.
//
// The plan compiler inserts one on every input edge whose source path has less latency than the
// longest path into the same node, so that all inputs arrive aligned (latency compensation).
// Storage is allocated by the constructor; processing never allocates. Output is identical for
// any split of the signal into blocks.

#pragma once

#include "hp/engine/node.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace hp::engine {

class DelayLine {
public:
    /// An empty delay line (zero channels, zero delay).
    DelayLine() noexcept = default;

    /// Not real-time. Allocates `channels * delay` samples of silence. Throws
    /// std::invalid_argument if `channels` is 0 or above kMaxChannels.
    DelayLine(std::uint32_t channels, std::uint32_t delay);

    DelayLine(const DelayLine&) = delete;
    DelayLine& operator=(const DelayLine&) = delete;
    DelayLine(DelayLine&&) noexcept = default;
    DelayLine& operator=(DelayLine&&) noexcept = default;
    ~DelayLine() = default;

    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
    [[nodiscard]] std::uint32_t delay() const noexcept { return delay_; }

    /// Real-time. out[c][f] = in[c][f - delay] for the first channels() rows. `in` and `out` may
    /// be the same buffers.
    void process(const float* const* in, float* const* out, std::uint32_t frames) noexcept;

    /// Real-time. accumulator[c][f] += in[c][f - delay]. `in` and `accumulator` must not alias.
    void accumulate(const float* const* in, float* const* accumulator, std::uint32_t frames) noexcept;

    /// Real-time. Clears the stored history to silence.
    void reset() noexcept;

private:
    template <bool Add>
    void run(const float* const* in, float* const* out, std::uint32_t frames) noexcept;

    std::uint32_t channels_ = 0;
    std::uint32_t delay_ = 0;
    std::uint32_t position_ = 0;
    std::unique_ptr<float[]> history_; // channels_ rows of delay_ samples
};

} // namespace hp::engine
