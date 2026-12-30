// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Latency reporting, loopback calibration (through a simulated loop, never a device), and the
// engine's deadline-miss and restart handling.

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/engine/latency.hpp"
#include "hp/engine/xrun.hpp"
#include "hp/render/nodes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

using namespace hp::engine;

TEST_CASE("the latency report combines device hints, plan latency and the user offset", "[engine][latency]") {
    LatencySources s;
    s.sample_rate = 48000.0;
    s.output_device_frames = 512;
    s.has_input = true;
    s.input_device_frames = 480;
    s.user_offset_frames = 32;
    s.plan_latency_frames = 2000;
    const LatencyReport r = make_latency_report(s);
    CHECK_FALSE(r.calibrated);
    CHECK(r.reported_round_trip_frames == 1024);
    CHECK(r.round_trip_frames == 1024);
    CHECK(r.record_offset_frames == 1024);
    CHECK(r.playback_frames == 2512);
    CHECK(r.output_ms() == 512.0 * 1000.0 / 48000.0);
    CHECK(r.round_trip_ms() == 1024.0 * 1000.0 / 48000.0);

    s.measured_round_trip_frames = 1101;
    const LatencyReport m = make_latency_report(s);
    CHECK(m.calibrated);
    CHECK(m.round_trip_frames == 1101);
    CHECK(m.reported_round_trip_frames == 1024);
    CHECK(m.record_offset_frames == 1101);

    s.has_input = false;
    s.measured_round_trip_frames.reset();
    const LatencyReport out_only = make_latency_report(s);
    CHECK(out_only.input_frames == 0);
    CHECK(out_only.round_trip_frames == 512 + 32);

    s.sample_rate = 0.0;
    CHECK_THROWS_AS(make_latency_report(s), std::invalid_argument);
    s.sample_rate = std::numeric_limits<double>::infinity();
    CHECK_THROWS_AS(make_latency_report(s), std::invalid_argument);
}

namespace {

/// A simulated closed loop: input frame p carries output frame p - delay, scaled by `gain`, plus
/// a small deterministic noise floor. The calibrator emits and listens on the same frames, as on
/// a duplex stream. `delay` must be at least `block`.
LoopbackResult run_loop(std::uint32_t delay, std::uint32_t block, float gain, float noise,
                        const LoopbackConfig& config = {}) {
    LoopbackCalibrator cal(config);
    // History of everything emitted, so that input frame p carries output frame p - delay.
    std::vector<float> emitted;
    std::vector<float> out(block);
    std::vector<float> in(block);
    std::uint32_t state = 12345u;
    std::int64_t position = 0;
    while (!cal.finished()) {
        for (std::uint32_t f = 0; f < block; ++f) {
            const std::int64_t source = position + std::int64_t{f} - std::int64_t{delay};
            float v = 0.0f;
            if (source >= 0 && source < static_cast<std::int64_t>(emitted.size())) {
                v = emitted[static_cast<std::size_t>(source)] * gain;
            }
            state = state * 1664525u + 1013904223u;
            in[f] = v + static_cast<float>(static_cast<std::int32_t>(state)) * (1.0f / 2147483648.0f) * noise;
        }
        cal.process(in.data(), out.data(), block);
        emitted.insert(emitted.end(), out.begin(), out.end());
        position += block;
    }
    return cal.result();
}

} // namespace

TEST_CASE("loopback calibration measures the round trip of a simulated loop exactly", "[engine][latency][calibration]") {
    for (const std::uint32_t delay : {300u, 1101u, 4096u, 7999u}) {
        for (const std::uint32_t block : {64u, 256u, 480u}) {
            if (delay < block) {
                continue; // the simulated loop needs whole blocks of history
            }
            const LoopbackResult r = run_loop(delay, block, 0.7f, 0.0005f);
            INFO("delay " << delay << ", block " << block);
            CHECK(r.ok);
            CHECK(r.matched == 4);
            CHECK(r.unmatched == 0);
            CHECK(r.round_trip_frames == std::int64_t{delay});
            CHECK(r.spread_frames == 0);
        }
    }
}

TEST_CASE("loopback calibration reports a missing loop", "[engine][latency][calibration]") {
    LoopbackCalibrator cal(LoopbackConfig{});
    std::vector<float> out(512);
    std::vector<float> in(512, 0.0f);
    while (!cal.finished()) {
        cal.process(in.data(), out.data(), 512);
    }
    const LoopbackResult r = cal.result();
    CHECK_FALSE(r.ok);
    CHECK(r.matched == 0);
    CHECK(r.unmatched == 4);
    CHECK(r.round_trip_frames == -1);
    // Too quiet to cross the threshold: no match either.
    const LoopbackResult quiet = run_loop(1000, 256, 0.2f, 0.0f);
    CHECK_FALSE(quiet.ok);
}

TEST_CASE("the calibrator never emits more than -40 dBFS and stops after its pulses", "[engine][latency][calibration]") {
    LoopbackConfig config;
    config.amplitude = 0.9f; // asks for far too much
    config.pulses = 3;
    LoopbackCalibrator cal(config);
    CHECK(cal.config().amplitude == kMaxProbeAmplitude);
    std::vector<float> out(1000);
    float peak = 0.0f;
    std::uint32_t nonzero = 0;
    while (!cal.finished()) {
        cal.process(nullptr, out.data(), 1000);
        for (const float v : out) {
            peak = std::max(peak, std::fabs(v));
            nonzero += v != 0.0f ? 1u : 0u;
        }
    }
    CHECK(peak == kMaxProbeAmplitude);
    CHECK(nonzero == 3 * config.pulse_frames);
    CHECK(cal.position() >= cal.pulse_start(2) + config.interval_frames);
    cal.process(nullptr, out.data(), 1000);
    CHECK(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.0f; }));
}

TEST_CASE("the calibrator rejects configurations that cannot work", "[engine][latency][calibration]") {
    LoopbackConfig c;
    c.pulses = 0;
    CHECK_THROWS_AS(LoopbackCalibrator(c), std::invalid_argument);
    c = LoopbackConfig{};
    c.max_latency_frames = c.interval_frames;
    CHECK_THROWS_AS(LoopbackCalibrator(c), std::invalid_argument);
    c = LoopbackConfig{};
    c.threshold_fraction = 1.0f;
    CHECK_THROWS_AS(LoopbackCalibrator(c), std::invalid_argument);
    c = LoopbackConfig{};
    c.sample_rate = -1.0;
    CHECK_THROWS_AS(LoopbackCalibrator(c), std::invalid_argument);
}

// ---- deadline misses and restarts ---------------------------------------------------------------

namespace {

struct ScriptedClock {
    std::uint64_t now = 0;
    static std::uint64_t read(void* self) noexcept { return static_cast<ScriptedClock*>(self)->now; }
};

std::unique_ptr<RenderPlan> silence_plan() {
    GraphDesc g;
    g.channels = 1;
    g.max_block = 256;
    g.output = 1;
    g.add_node(1, std::make_shared<hp::render::SilenceSource>(), "silence");
    CompileResult r = compile_plan(g);
    return std::move(r.plan);
}

} // namespace

TEST_CASE("the engine counts callbacks that overrun their budget", "[engine][xrun][deadline]") {
    XrunCounter counter;
    ScriptedClock clock;
    EngineConfig config;
    config.xrun = &counter;
    config.xrun_detector = XrunDetectorConfig{48'000, 1.5};
    config.clock_now = &ScriptedClock::read;
    config.clock_context = &clock;
    Engine engine(config);
    engine.publish(silence_plan());
    std::vector<float> a(64);
    float* out[1] = {a.data()};

    // The clock reads 1100 at the end of every callback below.
    clock.now = 1100;
    CallbackInfo info;
    info.start_ticks = 1000;
    info.budget_ticks = 200; // deadline 1200: met
    engine.process(BlockContext{64, 0, 48000.0}, out, 1, info);
    CHECK(counter.counts().deadline_misses == 0);
    info.start_ticks = 1064;
    info.budget_ticks = 30; // deadline 1094: missed by 6
    engine.process(BlockContext{64, 64, 48000.0}, out, 1, info);
    info.start_ticks = 1080;
    info.budget_ticks = 0; // no budget: not checked
    clock.now = 99'999;
    engine.process(BlockContext{64, 128, 48000.0}, out, 1, info);
    const XrunCounts c = counter.counts();
    CHECK(c.deadline_misses == 1);
    CHECK(c.max_over_ticks == 6);
    CHECK(c.total() == c.deadline_misses + c.late_starts + c.discontinuities());
}

TEST_CASE("a saturated budget never reads as a missed deadline", "[engine][xrun][deadline]") {
    XrunCounter counter;
    ScriptedClock clock;
    EngineConfig config;
    config.xrun = &counter;
    config.clock_now = &ScriptedClock::read;
    config.clock_context = &clock;
    Engine engine(config);
    engine.publish(silence_plan());
    std::vector<float> a(64);
    float* out[1] = {a.data()};

    // block_budget_ticks() saturates at the maximum; start + budget must not wrap round.
    clock.now = 1100;
    CallbackInfo info;
    info.start_ticks = 1000;
    info.budget_ticks = std::numeric_limits<std::uint64_t>::max();
    engine.process(BlockContext{64, 0, 48000.0}, out, 1, info);
    info.start_ticks = 1050;
    info.budget_ticks = std::numeric_limits<std::uint64_t>::max() - 10;
    engine.process(BlockContext{64, 64, 48000.0}, out, 1, info);
    CHECK(counter.counts().deadline_misses == 0);
}

TEST_CASE("a stream restart is not counted as a late start", "[engine][xrun]") {
    XrunCounter counter;
    EngineConfig config;
    config.xrun = &counter;
    config.xrun_detector = XrunDetectorConfig{48'000, 1.5};
    Engine engine(config);
    engine.publish(silence_plan());
    std::vector<float> a(64);
    float* out[1] = {a.data()};
    CallbackInfo info;
    info.start_ticks = 1000;
    engine.process(BlockContext{64, 0, 48000.0}, out, 1, info);
    // Half a second later, on a restarted stream, with the timeline continuing.
    info.start_ticks = 25'000;
    info.stream_restarted = true;
    engine.process(BlockContext{64, 64, 48000.0}, out, 1, info);
    CHECK(counter.counts().late_starts == 0);
    // Without the flag the same gap is a late start.
    info.start_ticks = 50'000;
    info.stream_restarted = false;
    engine.process(BlockContext{64, 128, 48000.0}, out, 1, info);
    CHECK(counter.counts().late_starts == 1);
}

TEST_CASE("the engine reports the latency of the plan it renders", "[engine][latency]") {
    Engine engine;
    GraphDesc g;
    g.channels = 1;
    g.max_block = 128;
    g.output = 3;
    g.add_node(1, std::make_shared<hp::render::ImpulseSource>(0), "impulse");
    g.add_node(2, std::make_shared<hp::render::LatencyNode>(123), "look-ahead");
    g.add_node(3, std::make_shared<hp::render::Mixer>(), "master");
    g.connect(1, 2);
    g.connect(2, 3);
    g.connect(1, 3);
    CompileResult r = compile_plan(g);
    REQUIRE(r);
    CHECK(r.plan->output_latency() == 123);
    engine.publish(std::move(r.plan));
    std::vector<float> a(128);
    float* out[1] = {a.data()};
    CHECK(engine.plan_latency_seen() == 0);
    engine.process(BlockContext{128, 0, 48000.0}, out, 1);
    CHECK(engine.plan_latency_seen() == 123);
    LatencySources s;
    s.plan_latency_frames = engine.plan_latency_seen();
    s.output_device_frames = 256;
    CHECK(make_latency_report(s).playback_frames == 379);
}
