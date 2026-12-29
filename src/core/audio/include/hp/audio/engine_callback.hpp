// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_audio: render callback that drives an hp::engine::Engine from a device stream.
//
// The adapter keeps the engine's timeline position across stream restarts (the transport keeps
// running through a recovery), tells the engine when a stream has restarted (so the gap is not
// counted as a late start) and reports device underruns and restarts after a loss as device
// discontinuities to the engine's xrun accounting.
//
// OutputPolicy::Silence runs the engine normally but hands the device digital silence. It is
// used by tests and measurement harnesses that must exercise the engine on real hardware
// without making any sound.

#pragma once

#include "hp/audio/device.hpp"
#include "hp/engine/engine.hpp"

#include <atomic>
#include <cstdint>

namespace hp::audio {

enum class OutputPolicy : std::uint8_t {
    Engine = 0,  ///< the device plays the engine output
    Silence = 1, ///< the engine renders, the device gets digital silence
};

class EngineRenderCallback final : public IRenderCallback {
public:
    EngineRenderCallback(engine::Engine& engine, OutputPolicy policy) noexcept : engine_(engine), policy_(policy) {}

    void render(const RenderBlock& block) noexcept override;

    /// Timeline position of the next block (relaxed snapshot).
    [[nodiscard]] std::int64_t timeline() const noexcept { return timeline_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t blocks() const noexcept { return blocks_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t restarts() const noexcept { return restarts_.load(std::memory_order_relaxed); }
    [[nodiscard]] OutputPolicy policy() const noexcept { return policy_; }

private:
    engine::Engine& engine_;
    OutputPolicy policy_;
    bool started_before_ = false;
    std::atomic<std::int64_t> timeline_{0};
    std::atomic<std::uint64_t> blocks_{0};
    std::atomic<std::uint64_t> restarts_{0};
};

} // namespace hp::audio
