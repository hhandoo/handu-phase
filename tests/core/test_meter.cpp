// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the engine's level meters: MeterTap and MeterChannel.

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/engine/meter.hpp"
#include "hp/rtcheck/rtcheck.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace hp::engine;

namespace {

/// Writes `value` on every channel.
class ConstantNode final : public Node {
public:
    explicit ConstantNode(float value) noexcept : value_(value) {}
    void process(const BlockContext& ctx, const float* const*, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t i = 0; i < ctx.frames; ++i) {
                out[c][i] = c == 0 ? value_ : -value_ * 0.5f;
            }
        }
    }

private:
    float value_;
};

} // namespace

TEST_CASE("measure_block computes peak and mean square per channel", "[engine][meter]") {
    std::vector<float> left{0.5f, -1.0f, 0.25f, 0.0f};
    std::vector<float> right{0.0f, 0.0f, 0.0f, 0.0f};
    const float* in[2] = {left.data(), right.data()};
    const MeterFrame f = measure_block(BlockContext{4, 4096, 48000.0}, in, 2);
    CHECK(f.sample_time == 4096);
    CHECK(f.frames == 4);
    CHECK(f.channels == 2);
    CHECK(f.peak[0] == 1.0f);
    CHECK(f.mean_square[0] == Catch::Approx((0.25 + 1.0 + 0.0625) / 4.0));
    CHECK(f.peak[1] == 0.0f);
    CHECK(f.mean_square[1] == 0.0f);
}

TEST_CASE("MeterChannel drains the largest values and counts drops", "[engine][meter]") {
    MeterChannel channel(4);
    MeterFrame a;
    a.channels = 2;
    a.sample_time = 0;
    a.peak = {0.5f, 0.1f};
    a.mean_square = {0.04f, 0.01f};
    MeterFrame b = a;
    b.sample_time = 256;
    b.peak = {0.25f, 0.8f};
    b.mean_square = {0.16f, 0.0f};
    CHECK(channel.publish(a));
    CHECK(channel.publish(b));
    const MeterReading r = channel.drain();
    CHECK(r.blocks == 2);
    CHECK(r.channels == 2);
    CHECK(r.sample_time == 256);
    CHECK(r.peak[0] == 0.5f);
    CHECK(r.peak[1] == 0.8f);
    CHECK(r.rms[0] == Catch::Approx(0.4));
    CHECK(r.rms[1] == Catch::Approx(0.1));
    CHECK(channel.drain().blocks == 0);

    for (int i = 0; i < 4; ++i) {
        CHECK(channel.publish(a));
    }
    CHECK_FALSE(channel.publish(a));
    CHECK(channel.dropped() == 1);
    CHECK(channel.published() == 6);
    CHECK(channel.drain().blocks == 4);
}

TEST_CASE("MeterTap passes audio through and meters it inside a render plan", "[engine][meter]") {
    CHECK_THROWS_AS(MeterTap(nullptr), std::invalid_argument);

    auto channel = std::make_shared<MeterChannel>(64);
    GraphDesc g;
    g.channels = 2;
    g.max_block = 128;
    g.add_node(1, std::make_shared<ConstantNode>(0.5f), "source");
    g.add_node(2, std::make_shared<MeterTap>(channel), "meter");
    g.connect(1, 2);
    g.output = 2;
    CompileResult r = compile_plan(g);
    REQUIRE(r);
    Engine engine;
    engine.publish(std::move(r.plan));

    std::vector<float> left(256);
    std::vector<float> right(256);
    float* out[2] = {left.data(), right.data()};
    engine.process(BlockContext{256, 0, 48000.0}, out, 2); // split into two blocks of 128
    CHECK(left[0] == 0.5f);
    CHECK(left[255] == 0.5f);
    CHECK(right[10] == -0.25f);

    const MeterReading reading = channel->drain();
    CHECK(reading.blocks == 2);
    CHECK(reading.sample_time == 128);
    CHECK(reading.peak[0] == 0.5f);
    CHECK(reading.peak[1] == 0.25f);
    CHECK(reading.rms[0] == Catch::Approx(0.5));
}

TEST_CASE("metering does not allocate on the audio thread", "[engine][meter][rtcheck]") {
    if ((hp::rtcheck::active_layers() & hp::rtcheck::kLayerOperatorNew) == 0) {
        SKIP("the operator-new interception layer is not linked into this build");
    }
    auto channel = std::make_shared<MeterChannel>(8);
    MeterTap tap(channel);
    std::vector<float> buf(64, 0.25f);
    std::vector<float> res(64);
    const float* in[1] = {buf.data()};
    float* out[1] = {res.data()};
    hp::rtcheck::reset();
    {
        const hp::rtcheck::ScopedRealtime rt;
        for (int i = 0; i < 32; ++i) { // overflows the ring: drops must not allocate either
            tap.process(BlockContext{64, std::int64_t{i} * 64, 48000.0}, in, out, 1);
        }
    }
    CHECK(hp::rtcheck::violation_count() == 0);
    CHECK(channel->dropped() == 24);
    hp::rtcheck::reset();
}

TEST_CASE("a meter producer and consumer run concurrently", "[engine][meter][threads]") {
    auto channel = std::make_shared<MeterChannel>(32);
    std::atomic<bool> done{false};
    std::thread producer([&] {
        MeterTap tap(channel);
        std::vector<float> buf(32);
        std::vector<float> res(32);
        const float* in[1] = {buf.data()};
        float* out[1] = {res.data()};
        for (int i = 0; i < 20000; ++i) {
            for (std::size_t k = 0; k < buf.size(); ++k) {
                buf[k] = static_cast<float>(i % 100) / 100.0f;
            }
            tap.process(BlockContext{32, std::int64_t{i} * 32, 48000.0}, in, out, 1);
        }
        done.store(true, std::memory_order_release);
    });
    std::uint64_t drained = 0;
    float max_peak = 0.0f;
    while (!done.load(std::memory_order_acquire)) {
        const MeterReading r = channel->drain();
        drained += r.blocks;
        max_peak = std::max(max_peak, r.peak[0]);
        std::this_thread::yield();
    }
    producer.join();
    const MeterReading last = channel->drain();
    drained += last.blocks;
    max_peak = std::max(max_peak, last.peak[0]);
    CHECK(drained + channel->dropped() == 20000);
    CHECK(drained == channel->published());
    CHECK(drained > 0);
    CHECK(max_peak <= 0.99f);
}
