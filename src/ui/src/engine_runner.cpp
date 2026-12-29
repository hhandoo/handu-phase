// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "engine_runner.hpp"

#include "block_pacer.hpp"

#include "timeline_model.hpp"

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/render/nodes.hpp"

#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>

namespace hp::ui {

namespace {

/// The placeholder signal of one track, scaled by the track's gain and silenced when the track is
/// not audible.
class PlaceholderSource final : public engine::Node {
public:
    PlaceholderSource(std::uint64_t seed, std::uint32_t beat_frames, TrackControls* controls) noexcept
        : seed_(seed), beat_frames_(beat_frames), controls_(controls) {}

    void process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                 std::uint32_t channels) noexcept override {
        const float gain = controls_->audible.load(std::memory_order_relaxed)
                               ? controls_->gain.load(std::memory_order_relaxed)
                               : 0.0f;
        for (std::uint32_t i = 0; i < ctx.frames; ++i) {
            const float s = gain * placeholder_sample(seed_, ctx.sample_time + i, beat_frames_);
            for (std::uint32_t c = 0; c < channels; ++c) {
                out[c][i] = s;
            }
        }
    }

private:
    std::uint64_t seed_;
    std::uint32_t beat_frames_;
    TrackControls* controls_;
};

/// out = in * gain, with the gain read from an atomic once per block.
class LiveGain final : public engine::Node {
public:
    explicit LiveGain(std::shared_ptr<std::atomic<float>> gain) noexcept : gain_(std::move(gain)) {}

    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        const float g = gain_->load(std::memory_order_relaxed);
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t i = 0; i < ctx.frames; ++i) {
                out[c][i] = in[c][i] * g;
            }
        }
    }

private:
    std::shared_ptr<std::atomic<float>> gain_;
};

} // namespace

std::vector<bool> audible_tracks(const std::vector<bool>& mute, const std::vector<bool>& solo) {
    bool any_solo = false;
    for (const bool s : solo) {
        any_solo = any_solo || s;
    }
    std::vector<bool> audible(mute.size());
    for (std::size_t i = 0; i < mute.size(); ++i) {
        const bool soloed = i < solo.size() && solo[i];
        audible[i] = !mute[i] && (!any_solo || soloed);
    }
    return audible;
}

EngineRunner::EngineRunner(const TimelineModel& model, std::uint32_t block_frames)
    : sample_rate_(model.sample_rate), block_(block_frames), engine_(std::make_unique<engine::Engine>()),
      master_gain_(std::make_shared<std::atomic<float>>(1.0f)),
      master_meter_(std::make_shared<engine::MeterChannel>(256)), left_(block_frames), right_(block_frames) {
    if (block_frames == 0 || block_frames > 8192) {
        throw std::invalid_argument("EngineRunner: block size must be 1..8192");
    }
    engine::GraphDesc graph;
    graph.channels = 2;
    graph.max_block = block_frames;
    constexpr engine::NodeId kMaster = 1;
    constexpr engine::NodeId kMasterGain = 2;
    constexpr engine::NodeId kMasterMeter = 3;
    graph.add_node(kMaster, std::make_shared<render::Mixer>(), "master");
    graph.add_node(kMasterGain, std::make_shared<LiveGain>(master_gain_), "master gain");
    graph.add_node(kMasterMeter, std::make_shared<engine::MeterTap>(master_meter_), "master meter");
    graph.connect(kMaster, kMasterGain);
    graph.connect(kMasterGain, kMasterMeter);
    graph.output = kMasterMeter;

    engine::NodeId next = 16;
    for (const TimelineTrack& track : model.tracks) {
        auto controls = std::make_unique<TrackControls>();
        controls->gain.store(static_cast<float>(track.gain), std::memory_order_relaxed);
        auto meter = std::make_shared<engine::MeterChannel>(256);
        const engine::NodeId source = next++;
        const engine::NodeId tap = next++;
        graph.add_node(source, std::make_shared<PlaceholderSource>(track.seed, model.beat_frames, controls.get()),
                       track.name + " source");
        graph.add_node(tap, std::make_shared<engine::MeterTap>(meter), track.name + " meter");
        graph.connect(source, tap);
        graph.connect(tap, kMaster);
        controls_.push_back(std::move(controls));
        track_meters_.push_back(std::move(meter));
    }
    std::vector<bool> mute;
    std::vector<bool> solo;
    for (const TimelineTrack& track : model.tracks) {
        mute.push_back(track.mute);
        solo.push_back(track.solo);
    }
    const std::vector<bool> audible = audible_tracks(mute, solo);
    for (std::size_t i = 0; i < audible.size(); ++i) {
        controls_[i]->audible.store(audible[i], std::memory_order_relaxed);
    }

    for (const auto& entry : graph.nodes) {
        entry.node->prepare(sample_rate_, block_frames, graph.channels);
    }
    engine::CompileResult result = engine::compile_plan(graph);
    if (!result) {
        throw std::runtime_error("EngineRunner: " + result.message);
    }
    engine_->publish(std::move(result.plan));
}

EngineRunner::~EngineRunner() { stop(); }

void EngineRunner::start() {
    if (thread_.joinable()) {
        return;
    }
    quit_.store(false, std::memory_order_relaxed);
    thread_ = std::thread([this] { run(); });
}

void EngineRunner::stop() {
    if (!thread_.joinable()) {
        return;
    }
    quit_.store(true, std::memory_order_relaxed);
    thread_.join();
    engine_->collect();
}

std::uint64_t EngineRunner::callbacks() const noexcept { return engine_->callbacks(); }

void EngineRunner::render_now(std::uint32_t blocks) {
    for (std::uint32_t i = 0; i < blocks; ++i) {
        render_one();
    }
}

void EngineRunner::render_one() noexcept {
    const std::int64_t seek = seek_.exchange(-1, std::memory_order_relaxed);
    std::int64_t pos = position_.load(std::memory_order_relaxed);
    if (seek >= 0) {
        pos = seek;
    }
    float* out[2] = {left_.data(), right_.data()};
    engine_->process(engine::BlockContext{block_, pos, sample_rate_}, out, 2);
    position_.store(pos + block_, std::memory_order_relaxed);
}

void EngineRunner::run() {
    using clock = std::chrono::steady_clock;
    const auto period = std::chrono::duration_cast<clock::duration>(
        std::chrono::duration<double>(static_cast<double>(block_) / sample_rate_));
    // A late wake-up is made up by rendering the blocks that are due; only a lag of more than
    // 250 ms (a debugger break, a suspended machine) is dropped.
    BlockPacer<clock> pacer(period, std::chrono::milliseconds(250));
    pacer.start(clock::now());
    while (!quit_.load(std::memory_order_relaxed)) {
        const std::uint32_t due = pacer.due(clock::now());
        for (std::uint32_t i = 0; i < due && !quit_.load(std::memory_order_relaxed); ++i) {
            if (playing_.load(std::memory_order_relaxed)) {
                render_one();
            } else {
                const std::int64_t seek = seek_.exchange(-1, std::memory_order_relaxed);
                if (seek >= 0) {
                    position_.store(seek, std::memory_order_relaxed);
                }
            }
        }
        // Waiting happens between callbacks, as it would inside a device driver; process() itself
        // never waits.
        std::this_thread::sleep_until(pacer.next());
    }
}

} // namespace hp::ui
