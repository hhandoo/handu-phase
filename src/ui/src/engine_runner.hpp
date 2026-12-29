// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Runs the engine for the UI without an audio device.
//
// The runner builds a render plan from the timeline model (one placeholder source per track,
// each followed by a gain stage and a MeterTap, summed into a master bus with its own MeterTap)
// and calls Engine::process() from its own thread at the pace of the sample rate, as a device
// callback would. The rendered audio is discarded: nothing is sent to any device, so the UI makes
// no sound. The thread that calls process() plays the role of the audio thread: it never takes a
// lock, never allocates and never waits for the UI. The UI talks to it only through atomics
// (transport, gain, audibility) and reads levels through the lock-free MeterChannels.
//
// Qt-free.

#pragma once

#include "hp/engine/meter.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace hp::engine {
class Engine;
}

namespace hp::ui {

struct TimelineModel;

/// Per-track controls shared between the UI thread (writer) and the audio thread (reader).
struct TrackControls {
    std::atomic<float> gain{1.0f};
    std::atomic<bool> audible{true}; ///< false when muted, or when another track is soloed
};

class EngineRunner {
public:
    /// Not real-time. Builds and publishes the plan; the thread starts with start().
    EngineRunner(const TimelineModel& model, std::uint32_t block_frames = 512);
    ~EngineRunner();
    EngineRunner(const EngineRunner&) = delete;
    EngineRunner& operator=(const EngineRunner&) = delete;
    EngineRunner(EngineRunner&&) = delete;
    EngineRunner& operator=(EngineRunner&&) = delete;

    /// Starts and stops the callback thread (idempotent).
    void start();
    void stop();

    /// Transport (any thread).
    void set_playing(bool playing) noexcept { playing_.store(playing, std::memory_order_relaxed); }
    [[nodiscard]] bool playing() const noexcept { return playing_.load(std::memory_order_relaxed); }
    void set_position(std::int64_t frame) noexcept { seek_.store(frame < 0 ? 0 : frame, std::memory_order_relaxed); }
    [[nodiscard]] std::int64_t position() const noexcept { return position_.load(std::memory_order_relaxed); }

    [[nodiscard]] std::size_t track_count() const noexcept { return controls_.size(); }
    [[nodiscard]] TrackControls& controls(std::size_t track) noexcept { return *controls_[track]; }
    void set_master_gain(float gain) noexcept { master_gain_->store(gain, std::memory_order_relaxed); }

    [[nodiscard]] engine::MeterChannel& track_meter(std::size_t track) noexcept { return *track_meters_[track]; }
    [[nodiscard]] engine::MeterChannel& master_meter() noexcept { return *master_meter_; }

    /// Callbacks rendered so far (any thread).
    [[nodiscard]] std::uint64_t callbacks() const noexcept;
    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }

    /// Renders `blocks` callbacks on the calling thread, without pacing (tests). Must not be used
    /// while the thread runs.
    void render_now(std::uint32_t blocks);

private:
    void run();
    void render_one() noexcept;

    double sample_rate_;
    std::uint32_t block_;
    std::unique_ptr<engine::Engine> engine_;
    std::vector<std::unique_ptr<TrackControls>> controls_;
    std::shared_ptr<std::atomic<float>> master_gain_;
    std::vector<std::shared_ptr<engine::MeterChannel>> track_meters_;
    std::shared_ptr<engine::MeterChannel> master_meter_;
    std::vector<float> left_, right_;
    std::atomic<bool> playing_{false};
    std::atomic<std::int64_t> position_{0};
    std::atomic<std::int64_t> seek_{-1};
    std::atomic<bool> quit_{false};
    std::thread thread_;
};

/// The effective audibility of each track for the given mute and solo flags.
[[nodiscard]] std::vector<bool> audible_tracks(const std::vector<bool>& mute, const std::vector<bool>& solo);

} // namespace hp::ui
