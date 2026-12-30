// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp_engine: plan compilation, scheduling, latency compensation, floating-point state,
// worker pools, the engine front end with atomic plan swap, and xrun accounting.

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/rtcheck/rtcheck.hpp"
#include "support/test_nodes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace hp::engine;
namespace tn = hp::test;

namespace {

std::shared_ptr<Node> mixer() {
    return std::make_shared<tn::Mixer>();
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

/// Renders `blocks` through `plan` and returns the interleaved output.
std::vector<float> render(RenderPlan& plan, IWorkerPool* pool, const std::vector<std::uint32_t>& blocks) {
    std::vector<float> out;
    std::int64_t t = 0;
    for (const std::uint32_t frames : blocks) {
        plan.execute(BlockContext{frames, t, 48000.0}, pool);
        for (std::uint32_t f = 0; f < frames; ++f) {
            for (std::uint32_t c = 0; c < plan.channels(); ++c) {
                out.push_back(plan.output(c)[f]);
            }
        }
        t += frames;
    }
    return out;
}

bool operator_new_layer_active() {
    return (hp::rtcheck::active_layers() & hp::rtcheck::kLayerOperatorNew) != 0;
}

} // namespace

// ---- compilation errors -------------------------------------------------------------------------

TEST_CASE("compile_plan rejects a cycle and names its nodes in edge order", "[engine][compile]") {
    GraphDesc g;
    g.output = 4;
    g.add_node(4, mixer(), "out");
    g.add_node(3, mixer(), "gamma");
    g.add_node(1, mixer(), "alpha");
    g.add_node(2, mixer(), "beta");
    g.connect(2, 3);
    g.connect(3, 1);
    g.connect(1, 2);
    g.connect(3, 4);
    const CompileResult r = compile_plan(g);
    REQUIRE_FALSE(r);
    CHECK(r.plan == nullptr);
    CHECK(r.error == CompileError::Cycle);
    CHECK(r.message == "cycle: 'alpha' (id 1) -> 'beta' (id 2) -> 'gamma' (id 3) -> 'alpha' (id 1)");
    CHECK(r.cycle == std::vector<NodeId>{1, 2, 3});
}

TEST_CASE("compile_plan finds a cycle downstream of acyclic nodes", "[engine][compile]") {
    GraphDesc g;
    g.output = 50;
    g.add_node(10, mixer(), "source");
    g.add_node(20, mixer(), "a");
    g.add_node(30, mixer(), "b");
    g.add_node(40, mixer(), "c");
    g.add_node(50, mixer(), "sink");
    g.connect(10, 20);
    g.connect(20, 30);
    g.connect(30, 40);
    g.connect(40, 30); // b <-> c
    g.connect(40, 50);
    const CompileResult r = compile_plan(g);
    REQUIRE(r.error == CompileError::Cycle);
    CHECK(r.cycle == std::vector<NodeId>{30, 40});
    CHECK(contains(r.message, "'b' (id 30)"));
    CHECK(contains(r.message, "'c' (id 40)"));
    CHECK_FALSE(contains(r.message, "'a'"));
}

TEST_CASE("compile_plan rejects a node feeding itself", "[engine][compile]") {
    GraphDesc g;
    g.output = 1;
    g.add_node(1, mixer(), "loop");
    g.connect(1, 1);
    const CompileResult r = compile_plan(g);
    CHECK(r.error == CompileError::Cycle);
    CHECK(r.cycle == std::vector<NodeId>{1});
    CHECK(contains(r.message, "'loop' (id 1) feeds itself"));
}

TEST_CASE("compile_plan reports structural errors with node names", "[engine][compile]") {
    SECTION("no nodes") {
        GraphDesc g;
        CHECK(compile_plan(g).error == CompileError::Empty);
    }
    SECTION("channel count") {
        GraphDesc g;
        g.add_node(0, mixer(), "n");
        g.channels = 0;
        CHECK(compile_plan(g).error == CompileError::InvalidFormat);
        g.channels = kMaxChannels + 1;
        CHECK(compile_plan(g).error == CompileError::InvalidFormat);
    }
    SECTION("block size") {
        GraphDesc g;
        g.add_node(0, mixer(), "n");
        g.max_block = 0;
        CHECK(compile_plan(g).error == CompileError::InvalidFormat);
        g.max_block = kMaxBlockLimit + 1;
        CHECK(compile_plan(g).error == CompileError::InvalidFormat);
        g.max_block = kMaxBlockLimit;
        CHECK(compile_plan(g));
    }
    SECTION("duplicate id") {
        GraphDesc g;
        g.add_node(5, mixer(), "first");
        g.add_node(5, mixer(), "second");
        g.output = 5;
        const CompileResult r = compile_plan(g);
        CHECK(r.error == CompileError::DuplicateNode);
        CHECK(contains(r.message, "'first'"));
        CHECK(contains(r.message, "'second'"));
    }
    SECTION("missing processor") {
        GraphDesc g;
        g.add_node(1, nullptr, "hollow");
        g.output = 1;
        const CompileResult r = compile_plan(g);
        CHECK(r.error == CompileError::MissingProcessor);
        CHECK(contains(r.message, "'hollow' (id 1)"));
    }
    SECTION("shared processor") {
        GraphDesc g;
        auto shared = mixer();
        g.add_node(1, shared, "left");
        g.add_node(2, shared, "right");
        g.output = 1;
        const CompileResult r = compile_plan(g);
        CHECK(r.error == CompileError::SharedProcessor);
        CHECK(contains(r.message, "'left' (id 1)"));
        CHECK(contains(r.message, "'right' (id 2)"));
    }
    SECTION("unknown output") {
        GraphDesc g;
        g.add_node(1, mixer(), "n");
        g.output = 9;
        CHECK(compile_plan(g).error == CompileError::UnknownOutput);
    }
    SECTION("unknown endpoint") {
        GraphDesc g;
        g.add_node(1, mixer(), "n");
        g.output = 1;
        g.connect(1, 77);
        const CompileResult r = compile_plan(g);
        CHECK(r.error == CompileError::UnknownEndpoint);
        CHECK(contains(r.message, "77"));
    }
    SECTION("duplicate edge") {
        GraphDesc g;
        g.add_node(1, mixer(), "from");
        g.add_node(2, mixer(), "to");
        g.output = 2;
        g.connect(1, 2);
        g.connect(1, 2);
        const CompileResult r = compile_plan(g);
        CHECK(r.error == CompileError::DuplicateEdge);
        CHECK(contains(r.message, "'from' (id 1) -> 'to' (id 2)"));
    }
    SECTION("compensation limit") {
        GraphDesc g;
        g.add_node(1, std::make_shared<tn::ImpulseSource>(), "src");
        g.add_node(2, std::make_shared<tn::LatencyNode>(500), "slow");
        g.add_node(3, mixer(), "mix");
        g.output = 3;
        g.connect(1, 2);
        g.connect(2, 3);
        g.connect(1, 3);
        PlanOptions options;
        options.max_compensation_samples = 499;
        const CompileResult r = compile_plan(g, options);
        CHECK(r.error == CompileError::LatencyTooLarge);
        CHECK(contains(r.message, "'src' (id 1) -> 'mix' (id 3)"));
        options.max_compensation_samples = 500;
        CHECK(compile_plan(g, options));
    }
}

// ---- order --------------------------------------------------------------------------------------

TEST_CASE("compile_plan fixes topological and summation order by node id", "[engine][compile]") {
    GraphDesc g;
    g.output = 9;
    // Insertion order is deliberately not id order.
    g.add_node(9, mixer(), "sum");
    g.add_node(7, std::make_shared<tn::ConstantSource>(1.0f), "c7");
    g.add_node(3, std::make_shared<tn::ConstantSource>(2.0f), "c3");
    g.add_node(5, std::make_shared<tn::ConstantSource>(4.0f), "c5");
    g.connect(7, 9);
    g.connect(3, 9);
    g.connect(5, 9);
    g.version = 42;
    const CompileResult r = compile_plan(g);
    REQUIRE(r);
    const RenderPlan& plan = *r.plan;
    CHECK(plan.node_count() == 4);
    CHECK(plan.version() == 42);
    CHECK(plan.output_node() == 9);
    CHECK(plan.topological_order() == std::vector<NodeId>{3, 5, 7, 9});
    CHECK(plan.summation_order(9) == std::vector<NodeId>{3, 5, 7});
    CHECK(plan.summation_order(3).empty());
    CHECK(plan.summation_order(1234).empty());
    CHECK(plan.node_name(5) == "c5");
    CHECK(plan.node_name(1234).empty());
    CHECK(plan.node_domain(5) == Domain::Live);
    CHECK(plan.edge_delay(3, 9) == 0);
    CHECK(plan.edge_delay(9, 3) == -1);
    CHECK(plan.edge_delay(1234, 9) == -1);
}

TEST_CASE("a plan sums its inputs and runs serially or in parallel with equal results", "[engine][render]") {
    GraphDesc g;
    g.output = 9;
    g.channels = 3;
    g.max_block = 32;
    g.add_node(9, mixer(), "sum");
    g.add_node(1, std::make_shared<tn::ConstantSource>(1.0f), "one");
    g.add_node(2, std::make_shared<tn::ConstantSource>(2.0f), "two");
    g.add_node(3, std::make_shared<tn::Gain>(0.5f), "half");
    g.connect(1, 9);
    g.connect(2, 3);
    g.connect(3, 9);
    CompileResult r = compile_plan(g);
    REQUIRE(r);
    RenderPlan& plan = *r.plan;
    plan.execute(BlockContext{16, 0, 48000.0}, nullptr);
    for (std::uint32_t c = 0; c < 3; ++c) {
        for (std::uint32_t f = 0; f < 16; ++f) {
            REQUIRE(plan.output(c)[f] == 2.0f);
        }
    }
    CHECK(plan.output(3) == nullptr);
    CHECK(plan.node_output(3, 0)[0] == 1.0f);
    CHECK(plan.node_output(77, 0) == nullptr);

    // Frames above the maximum block are clamped, zero frames do nothing.
    plan.execute(BlockContext{1000, 16, 48000.0}, nullptr);
    CHECK(plan.output(0)[31] == 2.0f);
    plan.execute(BlockContext{0, 0, 48000.0}, nullptr);

    PortableWorkerPool pool(3);
    plan.execute(BlockContext{32, 0, 48000.0}, &pool);
    for (std::uint32_t f = 0; f < 32; ++f) {
        REQUIRE(plan.output(1)[f] == 2.0f);
    }
}

// ---- plan parallelism ---------------------------------------------------------------------------

namespace {

std::shared_ptr<Node> unit_gain() {
    return std::make_shared<tn::Gain>(1.0f);
}

std::uint32_t parallelism_of(const GraphDesc& g) {
    const CompileResult r = compile_plan(g);
    REQUIRE(r);
    return r.plan->parallelism();
}

/// 1 -> 2 -> ... -> length.
GraphDesc chain_graph(NodeId length) {
    GraphDesc g;
    g.max_block = 16;
    g.output = length;
    g.add_node(1, std::make_shared<tn::ConstantSource>(1.0f), "source");
    for (NodeId id = 2; id <= length; ++id) {
        g.add_node(id, unit_gain(), "gain");
        g.connect(id - 1, id);
    }
    return g;
}

/// source 1 -> `width` gains (ids 100...) -> mixer 2.
GraphDesc fan_graph(NodeId width) {
    GraphDesc g;
    g.max_block = 16;
    g.output = 2;
    g.add_node(1, std::make_shared<tn::ConstantSource>(1.0f), "source");
    g.add_node(2, mixer(), "mix");
    for (NodeId k = 0; k < width; ++k) {
        g.add_node(100 + k, unit_gain(), "branch");
        g.connect(1, 100 + k);
        g.connect(100 + k, 2);
    }
    return g;
}

/// Adds a chain base -> base+1 -> base+2 -> base+3, a node base+4 fed by base+2, and a node base+5
/// with no edges: its largest antichain {base+3, base+4, base+5} has 3 nodes, but levelled from
/// the sources its widest level has 2. With `reversed`, every edge is turned round (then the
/// levelling towards the sinks is the one that falls short).
void add_skewed(GraphDesc& g, NodeId base, bool reversed) {
    const auto edge = [&](NodeId from, NodeId to) {
        if (reversed) {
            g.connect(to, from);
        } else {
            g.connect(from, to);
        }
    };
    for (NodeId k = 0; k < 6; ++k) {
        g.add_node(base + k, k == 0 ? std::make_shared<tn::ConstantSource>(1.0f) : mixer(), "skewed");
    }
    edge(base, base + 1);
    edge(base + 1, base + 2);
    edge(base + 2, base + 3);
    edge(base + 2, base + 4);
}

} // namespace

TEST_CASE("compile_plan computes how many nodes can run at once", "[engine][compile][parallelism]") {
    CHECK(parallelism_of(chain_graph(1)) == 1);
    CHECK(parallelism_of(chain_graph(2)) == 1);
    CHECK(parallelism_of(chain_graph(12)) == 1);

    // Diamond: 1 -> {2, 3} -> 4.
    GraphDesc diamond;
    diamond.output = 4;
    diamond.add_node(1, std::make_shared<tn::ConstantSource>(1.0f), "top");
    diamond.add_node(2, unit_gain(), "left");
    diamond.add_node(3, unit_gain(), "right");
    diamond.add_node(4, mixer(), "bottom");
    diamond.connect(1, 2);
    diamond.connect(1, 3);
    diamond.connect(2, 4);
    diamond.connect(3, 4);
    CHECK(parallelism_of(diamond) == 2);

    for (const NodeId width : {2u, 3u, 8u, 64u}) {
        INFO("fan-out width " << width);
        CHECK(parallelism_of(fan_graph(width)) == width);
    }

    // Unconnected sources summed by a mixer, and a fan-out without a fan-in.
    GraphDesc sum;
    sum.output = 9;
    sum.add_node(9, mixer(), "sum");
    for (NodeId id = 1; id <= 5; ++id) {
        sum.add_node(id, std::make_shared<tn::ConstantSource>(1.0f), "source");
        sum.connect(id, 9);
    }
    CHECK(parallelism_of(sum) == 5);
    GraphDesc spray;
    spray.output = 1;
    spray.add_node(1, std::make_shared<tn::ConstantSource>(1.0f), "source");
    for (NodeId id = 2; id <= 7; ++id) {
        spray.add_node(id, unit_gain(), "leaf");
        spray.connect(1, id);
    }
    CHECK(parallelism_of(spray) == 6);

    // 16 parallel tracks.
    CHECK(parallelism_of(tn::make_mix_graph(64)) == 16);

    // Exact where both levellings fall short: each levelling finds a widest level of 5 here.
    GraphDesc skewed;
    skewed.max_block = 16;
    skewed.output = 10;
    add_skewed(skewed, 10, false);
    add_skewed(skewed, 20, true);
    CHECK(parallelism_of(skewed) == 6);
}

TEST_CASE("compile_plan bounds the parallelism of large graphs by their widest level",
          "[engine][compile][parallelism]") {
    CHECK(parallelism_of(chain_graph(kExactParallelismNodes + 50)) == 1);
    CHECK(parallelism_of(fan_graph(kExactParallelismNodes + 100)) == kExactParallelismNodes + 100);
    // Beyond the exact limit the result is the widest level, a lower bound: here a long chain
    // and the two skewed gadgets have a largest antichain of 1 + 3 + 3 = 7, but every level of
    // either levelling holds at most 6 nodes.
    GraphDesc g = chain_graph(kExactParallelismNodes);
    add_skewed(g, 5000, false);
    add_skewed(g, 6000, true);
    CHECK(parallelism_of(g) == 6);
}

namespace {

/// A pool that records what the plan asks of it and runs every job on the caller alone (which
/// the pool contract allows: begin_parallel() is not called, so work(0) renders serially).
class RecordingPool final : public IWorkerPool {
public:
    explicit RecordingPool(unsigned workers) : workers_(workers) {}
    [[nodiscard]] unsigned worker_count() const noexcept override { return workers_; }
    using IWorkerPool::run;
    void run(IWorkerJob& job, unsigned max_helpers) noexcept override {
        ++runs_;
        largest_ = std::max(largest_, max_helpers);
        job.work(0);
    }
    [[nodiscard]] bool helpers_idle() const noexcept override { return true; }
    [[nodiscard]] unsigned runs() const noexcept { return runs_; }
    [[nodiscard]] unsigned largest() const noexcept { return largest_; }

private:
    unsigned workers_;
    unsigned runs_ = 0;
    unsigned largest_ = 0;
};

} // namespace

TEST_CASE("a chain plan never calls the pool and wider plans ask for parallelism - 1 helpers",
          "[engine][render][pool]") {
    const std::vector<std::uint32_t> blocks(40, 16);
    {
        CompileResult r = compile_plan(chain_graph(6));
        REQUIRE(r);
        const std::vector<float> serial = render(*r.plan, nullptr, blocks);
        RecordingPool recording(7);
        CHECK(render(*r.plan, &recording, blocks) == serial);
        CHECK(recording.runs() == 0);
        PortableWorkerPool pool(3);
        CHECK(render(*r.plan, &pool, blocks) == serial);
        CHECK(pool.runs() == 0);
        CHECK(pool.helper_joins() == 0);
        CHECK(pool.notifies() == 0);
    }
    const auto largest_request = [&](const GraphDesc& g, unsigned workers) {
        CompileResult r = compile_plan(g);
        REQUIRE(r);
        RecordingPool recording(workers);
        (void)render(*r.plan, &recording, blocks);
        CHECK(recording.runs() == blocks.size());
        return recording.largest();
    };
    CHECK(largest_request(fan_graph(2), 7) == 1);
    CHECK(largest_request(fan_graph(5), 7) == 4);
    CHECK(largest_request(tn::make_mix_graph(16), 7) == 7);  // 15 useful, capped by the pool
    CHECK(largest_request(tn::make_mix_graph(16), 31) == 15); // 16 tracks: caller + 15 helpers
    {
        // A real pool larger than the plan needs: only helper 1 ever joins a two-wide plan.
        CompileResult r = compile_plan(fan_graph(2));
        REQUIRE(r);
        const std::vector<float> serial = render(*r.plan, nullptr, blocks);
        PortableWorkerPool pool(4);
        CHECK(render(*r.plan, &pool, blocks) == serial);
        CHECK(pool.runs() == blocks.size());
        CHECK(pool.helper_joins() <= blocks.size());
        CHECK(pool.helpers_offered() == blocks.size() - pool.serial_runs());
    }
}

// ---- latency compensation -----------------------------------------------------------------------

TEST_CASE("latency compensation aligns parallel paths", "[engine][latency]") {
    // impulse -> direct (no latency) ---------------> mix
    // impulse -> look-ahead (100) -> gain (0.5) ----> mix
    GraphDesc g;
    g.output = 4;
    g.channels = 2;
    g.max_block = 64;
    g.add_node(1, std::make_shared<tn::ImpulseSource>(0), "impulse");
    g.add_node(2, std::make_shared<tn::Gain>(1.0f), "direct");
    g.add_node(3, std::make_shared<tn::LatencyNode>(100), "look-ahead");
    g.add_node(5, std::make_shared<tn::Gain>(0.5f), "trim");
    g.add_node(4, mixer(), "mix");
    g.connect(1, 2);
    g.connect(1, 3);
    g.connect(3, 5);
    g.connect(2, 4);
    g.connect(5, 4);
    CompileResult r = compile_plan(g);
    REQUIRE(r);
    RenderPlan& plan = *r.plan;
    CHECK(plan.edge_delay(2, 4) == 100);
    CHECK(plan.edge_delay(5, 4) == 0);
    CHECK(plan.edge_delay(1, 3) == 0);
    CHECK(plan.node_latency(3) == 100);
    CHECK(plan.node_latency(2) == 0);
    CHECK(plan.output_latency() == 100);

    const std::vector<std::uint32_t> blocks{64, 17, 3, 64, 64, 44};
    const std::vector<float> out = render(plan, nullptr, blocks);
    REQUIRE(out.size() == 256 * 2);
    for (std::size_t frame = 0; frame < 256; ++frame) {
        const float expected = frame == 100 ? 1.5f : 0.0f;
        REQUIRE(out[frame * 2] == expected);
        REQUIRE(out[frame * 2 + 1] == expected);
    }
}

TEST_CASE("DelayLine delays, accumulates and is block-size invariant", "[engine][latency]") {
    CHECK_THROWS_AS(DelayLine(0, 4), std::invalid_argument);
    CHECK_THROWS_AS(DelayLine(kMaxChannels + 1, 4), std::invalid_argument);

    constexpr std::uint32_t kFrames = 200;
    std::vector<float> input(kFrames);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        input[i] = static_cast<float>(i + 1);
    }
    auto run = [&](std::uint32_t delay, const std::vector<std::uint32_t>& blocks) {
        DelayLine line(1, delay);
        CHECK(line.delay() == delay);
        CHECK(line.channels() == 1);
        std::vector<float> output(kFrames, -1.0f);
        std::uint32_t done = 0;
        for (std::size_t b = 0; done < kFrames; ++b) {
            const std::uint32_t n = std::min(blocks[b % blocks.size()], kFrames - done);
            const float* in[1] = {input.data() + done};
            float* out[1] = {output.data() + done};
            line.process(in, out, n);
            done += n;
        }
        return output;
    };
    for (const std::uint32_t delay : {0u, 1u, 7u, 64u, 150u}) {
        const auto whole = run(delay, {kFrames});
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            REQUIRE(whole[i] == (i < delay ? 0.0f : input[i - delay]));
        }
        CHECK(run(delay, {1}) == whole);
        CHECK(run(delay, {3, 64, 5}) == whole);
    }

    DelayLine line(2, 2);
    std::array<float, 4> a{1, 2, 3, 4};
    std::array<float, 4> b{10, 20, 30, 40};
    std::array<float, 4> acc_a{100, 100, 100, 100};
    std::array<float, 4> acc_b{0, 0, 0, 0};
    const float* in[2] = {a.data(), b.data()};
    float* acc[2] = {acc_a.data(), acc_b.data()};
    line.accumulate(in, acc, 4);
    CHECK(acc_a == std::array<float, 4>{100, 100, 101, 102});
    CHECK(acc_b == std::array<float, 4>{0, 0, 10, 20});
    line.reset();
    float* in_place[2] = {a.data(), b.data()};
    line.process(in, in_place, 4); // in-place processing is allowed
    CHECK(a == std::array<float, 4>{0, 0, 1, 2});
}

// ---- floating-point state -----------------------------------------------------------------------

TEST_CASE("every node runs with FTZ/DAZ and a clobbered state is restored", "[engine][fpenv]") {
    if (!hp::rt::fp_flush_supported) {
        SKIP("flush-to-zero control is not available on this target");
    }
    auto clobber = std::make_shared<tn::FpClobber>();
    auto probe = std::make_shared<tn::FpProbe>();
    GraphDesc g;
    g.output = 3;
    g.max_block = 64;
    g.add_node(1, std::make_shared<tn::NoiseSource>(5), "noise");
    g.add_node(2, clobber, "clobber");
    g.add_node(3, probe, "probe");
    g.connect(1, 2);
    g.connect(2, 3);
    CompileResult r = compile_plan(g);
    REQUIRE(r);

    const hp::rt::FpState caller = hp::rt::fp_state_get();
    hp::rt::fp_state_set(hp::rt::fp_without_flush(caller));
    const hp::rt::FpState before = hp::rt::fp_state_get();
    PortableWorkerPool pool(2);
    for (int i = 0; i < 20; ++i) {
        r.plan->execute(BlockContext{64, i * 64, 48000.0}, (i % 2) != 0 ? &pool : nullptr);
        REQUIRE(hp::rt::fp_control_equal(hp::rt::fp_state_get(), before)); // caller's state is back
    }
    hp::rt::fp_state_set(caller);
    CHECK(clobber->calls() == 20);
    CHECK(probe->flush_on() == 20);
    CHECK(probe->flush_off() == 0);
    CHECK(r.plan->fp_restores() == 20);
}

TEST_CASE("FTZ/DAZ and restoring can be switched off per plan", "[engine][fpenv]") {
    if (!hp::rt::fp_flush_supported) {
        SKIP("flush-to-zero control is not available on this target");
    }
    auto probe = std::make_shared<tn::FpProbe>();
    GraphDesc g;
    g.output = 1;
    g.add_node(1, probe, "probe");
    PlanOptions options;
    options.flush_denormals = false;
    options.restore_fp_after_node = false;
    CompileResult r = compile_plan(g, options);
    REQUIRE(r);
    const hp::rt::FpState caller = hp::rt::fp_state_get();
    hp::rt::fp_state_set(hp::rt::fp_without_flush(caller));
    r.plan->execute(BlockContext{16, 0, 48000.0}, nullptr);
    hp::rt::fp_state_set(caller);
    CHECK(probe->flush_off() == 1);
    CHECK(probe->flush_on() == 0);
}

// ---- worker pools -------------------------------------------------------------------------------

namespace {

/// Every participant records its index, then waits (bounded) until all have arrived, so a run
/// only completes once each helper has entered.
class RendezvousJob final : public IWorkerJob {
public:
    explicit RendezvousJob(unsigned participants) : participants_(participants) {}
    void work(unsigned worker_index) noexcept override {
        if (worker_index < seen_.size()) {
            seen_[worker_index].fetch_add(1, std::memory_order_relaxed);
        }
        arrived_.fetch_add(1, std::memory_order_acq_rel);
        // Bounded wait so that a helper that never arrives fails the test instead of hanging it.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (arrived_.load(std::memory_order_acquire) < participants_ &&
               std::chrono::steady_clock::now() < deadline) {
            hp::rt::cpu_relax();
        }
    }
    void reset() noexcept { arrived_.store(0); }
    [[nodiscard]] unsigned seen(unsigned index) const noexcept { return seen_[index].load(); }

private:
    unsigned participants_;
    std::atomic<unsigned> arrived_{0};
    std::array<std::atomic<unsigned>, 16> seen_{};
};

struct HookLog {
    std::atomic<unsigned> started{0};
    std::atomic<unsigned> stopped{0};
    std::atomic<unsigned> index_sum{0};
    static void on_start(unsigned index, void* user) noexcept {
        auto* log = static_cast<HookLog*>(user);
        log->index_sum.fetch_add(index);
        log->started.fetch_add(1);
    }
    static void on_stop(unsigned, void* user) noexcept { static_cast<HookLog*>(user)->stopped.fetch_add(1); }
};

} // namespace

TEST_CASE("InlineWorkerPool runs the job on the caller only", "[engine][pool]") {
    InlineWorkerPool pool;
    CHECK(pool.worker_count() == 0);
    RendezvousJob job(1);
    pool.run(job);
    CHECK(job.seen(0) == 1);
    CHECK(job.seen(1) == 0);
}

namespace {

/// Polls `pool` until no helper is inside a job (bounded, so a stuck helper fails the test).
bool wait_until_idle(const IWorkerPool& pool) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!pool.helpers_idle()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

} // namespace

TEST_CASE("PortableWorkerPool runs the job on every thread and calls the hooks", "[engine][pool][threads]") {
    HookLog log;
    constexpr unsigned kHelpers = 3;
    {
        // The job outlives the pool: helpers may still be leaving work() when run() returns.
        RendezvousJob job(kHelpers + 1);
        PortableWorkerPool pool(kHelpers, WorkerHooks{&HookLog::on_start, &HookLog::on_stop, &log}, 100);
        CHECK(pool.worker_count() == kHelpers);
        constexpr unsigned kRuns = 50;
        for (unsigned i = 0; i < kRuns; ++i) {
            // run() does not wait for helpers to leave, and a run started while one is still
            // inside the previous one would be caller-only, so let them leave first.
            REQUIRE(wait_until_idle(pool));
            job.reset();
            pool.run(job);
        }
        REQUIRE(wait_until_idle(pool));
        for (unsigned index = 0; index <= kHelpers; ++index) {
            CHECK(job.seen(index) == kRuns);
        }
        CHECK(pool.runs() == kRuns);
        CHECK(pool.helper_joins() == kRuns * kHelpers);
        CHECK(pool.serial_runs() == 0);
    }
    CHECK(log.started.load() == kHelpers);
    CHECK(log.stopped.load() == kHelpers);
    CHECK(log.index_sum.load() == 1 + 2 + 3);
}

TEST_CASE("PortableWorkerPool without helpers behaves like the inline pool", "[engine][pool]") {
    PortableWorkerPool pool(0);
    RendezvousJob job(1);
    pool.run(job);
    CHECK(job.seen(0) == 1);
    CHECK(pool.worker_count() == 0);
    CHECK(pool.helpers_idle());
}

namespace {

/// Records, per helper, every run id it joined (through the on_join hook) and every work() call.
class JoinLog final : public IWorkerJob {
public:
    static constexpr unsigned kMaxHelpers = 8;

    static void on_join(unsigned index, std::uint64_t run, void* user) noexcept {
        auto* self = static_cast<JoinLog*>(user);
        // Only helper `index` writes its own entries.
        std::uint64_t& last = self->last_run_[index];
        if (run <= last) {
            self->repeated_.fetch_add(1, std::memory_order_relaxed);
        }
        last = run;
        self->joins_.fetch_add(1, std::memory_order_relaxed);
    }

    void work(unsigned worker_index) noexcept override {
        if (worker_index != 0) {
            entries_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] std::uint64_t repeated() const noexcept { return repeated_.load(); }
    [[nodiscard]] std::uint64_t joins() const noexcept { return joins_.load(); }
    [[nodiscard]] std::uint64_t entries() const noexcept { return entries_.load(); }

private:
    std::array<std::uint64_t, kMaxHelpers + 1> last_run_{};
    std::atomic<std::uint64_t> repeated_{0};
    std::atomic<std::uint64_t> joins_{0};
    std::atomic<std::uint64_t> entries_{0};
};

} // namespace

TEST_CASE("PortableWorkerPool never lets a helper enter one run twice", "[engine][pool][threads]") {
    // Tiny jobs started back to back, with spin windows from "park at once" to "spin for long",
    // so helpers keep waking for runs that are already closed or already followed by the next.
    for (const unsigned spin : {0u, 1u, 64u, 4096u, 1u << 20}) {
        JoinLog log;
        constexpr unsigned kHelpers = 3;
        constexpr unsigned kRuns = 4000;
        {
            PortableWorkerPool pool(kHelpers, WorkerHooks{nullptr, nullptr, &log, &JoinLog::on_join}, spin);
            for (unsigned i = 0; i < kRuns; ++i) {
                pool.run(log);
            }
            REQUIRE(wait_until_idle(pool));
            INFO("spin iterations " << spin);
            CHECK(pool.runs() == kRuns);
            CHECK(log.repeated() == 0);
            CHECK(log.joins() == pool.helper_joins());
            CHECK(log.entries() == pool.helper_joins());
            // A helper joins at most every parallel run once.
            CHECK(pool.helper_joins() <= std::uint64_t{kHelpers} * (kRuns - pool.serial_runs()));
        }
    }
}

TEST_CASE("PortableWorkerPool wakes parked helpers and skips the wake-up for spinning ones",
          "[engine][pool][threads]") {
    const auto wait_parked = [](const PortableWorkerPool& pool, unsigned count) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (pool.parked() != count && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return pool.parked() == count;
    };
    {
        // No spin window: helpers park as soon as they are idle, and a run that finds them parked
        // pays for at most one wake-up call per helper. It can pay for fewer: a "parked" helper may
        // still be in the standard library's short spin inside std::atomic::wait, see its new word
        // and unpark before run() reads its parked flag; then no wake-up is needed. Either way
        // every helper must join every run (the rendezvous job only completes once all have
        // arrived).
        constexpr unsigned kRuns = 5;
        RendezvousJob job(3);
        PortableWorkerPool pool(2, {}, 0);
        for (unsigned i = 1; i <= kRuns; ++i) {
            REQUIRE(wait_parked(pool, 2));
            // Give them time to get past the library's spin and block in the kernel.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            job.reset();
            const std::uint64_t before = pool.notifies();
            pool.run(job);
            CHECK(pool.notifies() - before <= 2);
            REQUIRE(wait_until_idle(pool));
        }
        for (unsigned index = 0; index < 3; ++index) {
            CHECK(job.seen(index) == kRuns);
        }
        CHECK(pool.helper_joins() == 2 * kRuns);
        CHECK(pool.notifies() >= 1);
    }
    {
        // A spin window far longer than the test: helpers never park, so the audio thread never
        // makes a wake-up call, yet every run is still picked up.
        JoinLog log;
        PortableWorkerPool pool(2, WorkerHooks{nullptr, nullptr, &log, &JoinLog::on_join}, 1u << 30);
        for (unsigned i = 0; i < 2000; ++i) {
            pool.run(log);
        }
        REQUIRE(wait_until_idle(pool));
        CHECK(pool.notifies() == 0);
        CHECK(pool.parked() == 0);
        CHECK(log.repeated() == 0);
    }
}

namespace {

/// Records, per run id, how many helpers the run allowed (written by the test before the run can
/// open) and checks every join against it in the on_join hook.
class BoundedJoinLog final : public IWorkerJob {
public:
    static constexpr unsigned kMaxRuns = 8192;
    static constexpr unsigned kMaxHelpers = 8;

    static void on_join(unsigned index, std::uint64_t run, void* user) noexcept {
        auto* self = static_cast<BoundedJoinLog*>(user);
        if (run >= kMaxRuns) {
            self->violations_.fetch_add(1);
            return;
        }
        if (index > self->allowed_[run].load()) {
            self->violations_.fetch_add(1);
        }
        if (self->joined_[run].fetch_add(1) + 1 > self->allowed_[run].load()) {
            self->violations_.fetch_add(1);
        }
        self->per_helper_[index].fetch_add(1);
    }
    void work(unsigned) noexcept override {}

    void allow(std::uint64_t run, unsigned helpers) noexcept { allowed_[run].store(helpers); }
    [[nodiscard]] std::uint64_t violations() const noexcept { return violations_.load(); }
    [[nodiscard]] std::uint64_t joins_of(unsigned index) const noexcept { return per_helper_[index].load(); }

private:
    std::array<std::atomic<unsigned>, kMaxRuns> allowed_{};
    std::array<std::atomic<unsigned>, kMaxRuns> joined_{};
    std::array<std::atomic<std::uint64_t>, kMaxHelpers + 1> per_helper_{};
    std::atomic<std::uint64_t> violations_{0};
};

bool wait_parked(const PortableWorkerPool& pool, unsigned count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (pool.parked() != count && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::yield();
    }
    return pool.parked() == count;
}

} // namespace

TEST_CASE("PortableWorkerPool lets at most max_helpers helpers into a run", "[engine][pool][threads]") {
    constexpr unsigned kHelpers = 4;
    SECTION("every chosen helper joins, no other helper does") {
        for (const unsigned spin : {0u, 1u << 20}) {
            for (const unsigned k : {0u, 1u, 2u, 4u, 9u}) {
                INFO("spin " << spin << ", max_helpers " << k);
                const unsigned chosen = std::min(k, kHelpers);
                RendezvousJob job(chosen + 1);
                PortableWorkerPool pool(kHelpers, {}, spin);
                constexpr unsigned kRuns = 20;
                for (unsigned i = 0; i < kRuns; ++i) {
                    REQUIRE(wait_until_idle(pool));
                    job.reset();
                    pool.run(job, k);
                }
                REQUIRE(wait_until_idle(pool));
                CHECK(job.seen(0) == kRuns);
                for (unsigned index = 1; index <= kHelpers; ++index) {
                    CHECK(job.seen(index) == (index <= chosen ? kRuns : 0));
                }
                CHECK(pool.helper_joins() == std::uint64_t{kRuns} * chosen);
                CHECK(pool.helpers_offered() == std::uint64_t{kRuns} * chosen);
                CHECK(pool.serial_runs() == 0);
            }
        }
    }
    SECTION("back-to-back runs of changing width never exceed their bound") {
        for (const unsigned spin : {0u, 64u, 4096u, 1u << 20}) {
            INFO("spin " << spin);
            auto log = std::make_unique<BoundedJoinLog>();
            constexpr unsigned kRuns = 6000;
            {
                PortableWorkerPool pool(kHelpers, WorkerHooks{nullptr, nullptr, log.get(), &BoundedJoinLog::on_join},
                                        spin);
                std::uint64_t parallel_runs = 0;
                std::uint64_t allowed_total = 0;
                for (unsigned i = 0; i < kRuns; ++i) {
                    const unsigned k = (i * 7) % 4; // 0, 3, 2, 1, 0, 3, ...
                    // The id the run gets if it goes parallel; no helper reads it before it opens.
                    log->allow(parallel_runs + 1, k);
                    const std::uint64_t serial_before = pool.serial_runs();
                    pool.run(*log, k);
                    if (k != 0 && pool.serial_runs() == serial_before) {
                        ++parallel_runs;
                        allowed_total += k;
                    }
                }
                REQUIRE(wait_until_idle(pool));
                CHECK(pool.runs() == kRuns);
                CHECK(log->violations() == 0);
                CHECK(pool.helper_joins() <= allowed_total);
                CHECK(pool.helpers_offered() == allowed_total);
                CHECK(log->joins_of(4) == 0); // never chosen
            }
        }
    }
}

TEST_CASE("PortableWorkerPool wakes only the helpers a run chooses", "[engine][pool][threads]") {
    constexpr unsigned kHelpers = 4;
    SECTION("parked helpers that are not chosen stay parked") {
        PortableWorkerPool pool(kHelpers, {}, 0);
        RendezvousJob job(2);
        for (unsigned i = 0; i < 5; ++i) {
            REQUIRE(wait_parked(pool, kHelpers));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            job.reset();
            const std::uint64_t before = pool.notifies();
            pool.run(job, 1);
            CHECK(pool.notifies() - before <= 1);
            REQUIRE(wait_until_idle(pool));
        }
        CHECK(job.seen(1) == 5);
        for (unsigned index = 2; index <= kHelpers; ++index) {
            CHECK(job.seen(index) == 0);
        }
        CHECK(pool.late_wakeups() == 0);
        CHECK(pool.notifies() <= 5);
    }
    SECTION("spinning helpers that a run does not choose stop spinning and park") {
        // A spin window far longer than the test: only the cut-off can make a helper park.
        PortableWorkerPool pool(3, {}, 1u << 30);
        RendezvousJob all(4);
        pool.run(all, 3); // every helper joins, then spins
        REQUIRE(wait_until_idle(pool));
        RendezvousJob one(2);
        REQUIRE(wait_parked(pool, 0));
        pool.run(one, 1);
        REQUIRE(wait_until_idle(pool));
        // Helpers 2 and 3 park; helper 1 was chosen and keeps spinning.
        REQUIRE(wait_parked(pool, 2));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK(pool.parked() == 2);
        CHECK(one.seen(1) == 1);
        CHECK(one.seen(2) == 0);
        CHECK(one.seen(3) == 0);
        // A wider run wakes them again (at most one call each) and every helper joins.
        all.reset();
        const std::uint64_t before = pool.notifies();
        pool.run(all, 3);
        CHECK(pool.notifies() - before <= 2);
        REQUIRE(wait_until_idle(pool));
        for (unsigned index = 0; index <= 3; ++index) {
            CHECK(all.seen(index) == 2);
        }
    }
    SECTION("a helper woken from its park after its run closed parks again without spinning") {
        struct Instant final : IWorkerJob {
            void work(unsigned) noexcept override {}
        } instant;
        PortableWorkerPool pool(2, {}, 1u << 30);
        RendezvousJob all(3);
        RendezvousJob one(2);
        bool seen_late = false;
        for (int attempt = 0; attempt < 20 && !seen_late; ++attempt) {
            // Park helper 2 through the cut-off (helper 1 keeps spinning)...
            all.reset();
            pool.run(all, 2);
            REQUIRE(wait_until_idle(pool));
            one.reset();
            pool.run(one, 1);
            REQUIRE(wait_until_idle(pool));
            REQUIRE(wait_parked(pool, 1));
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            // ...then offer it a job that is over long before it can come out of the kernel. Each
            // chosen helper handles the run once, by joining it or by finding it closed.
            const std::uint64_t handled_before = pool.late_wakeups() + pool.helper_joins();
            pool.run(instant, 2);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (pool.late_wakeups() + pool.helper_joins() < handled_before + 2 &&
                   std::chrono::steady_clock::now() < deadline) {
                std::this_thread::yield();
            }
            REQUIRE(pool.late_wakeups() + pool.helper_joins() == handled_before + 2);
            REQUIRE(wait_until_idle(pool));
            // Helper 1 spins on. If helper 2 came out of its park late it parks again at once;
            // without the rule it would spin for 2^30 pauses. (If it made it in time, it joined
            // and spins: try again.)
            const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (pool.parked() != 1 && std::chrono::steady_clock::now() < settle) {
                std::this_thread::yield();
            }
            seen_late = pool.parked() == 1;
        }
        CHECK(seen_late);
    }
}

// ---- engine front end ---------------------------------------------------------------------------

namespace {

std::unique_ptr<RenderPlan> constant_plan(float value, std::uint64_t version, std::uint32_t max_block = 64,
                                          std::atomic<int>* destroyed = nullptr) {
    GraphDesc g;
    g.output = 1;
    g.max_block = max_block;
    g.version = version;
    g.add_node(1, std::make_shared<tn::ConstantSource>(value, destroyed), "constant");
    CompileResult r = compile_plan(g);
    if (!r) {
        throw std::runtime_error(r.message);
    }
    return std::move(r.plan);
}

} // namespace

TEST_CASE("Engine outputs silence without a plan and the plan's output with one", "[engine][front]") {
    Engine engine;
    std::array<std::vector<float>, 3> channels;
    for (auto& c : channels) {
        c.assign(100, 9.0f);
    }
    std::array<float*, 3> out{channels[0].data(), channels[1].data(), channels[2].data()};

    engine.process(BlockContext{100, 0, 48000.0}, out.data(), 3);
    for (const auto& c : channels) {
        for (const float v : c) {
            REQUIRE(v == 0.0f);
        }
    }
    CHECK(engine.silent_callbacks() == 1);

    engine.publish(constant_plan(0.25f, 7, 32)); // max block 32: the 100-frame call is split
    for (auto& c : channels) {
        c.assign(100, 9.0f);
    }
    engine.process(BlockContext{100, 100, 48000.0}, out.data(), 3);
    for (std::size_t f = 0; f < 100; ++f) {
        REQUIRE(channels[0][f] == 0.25f);
        REQUIRE(channels[1][f] == 0.25f);
        REQUIRE(channels[2][f] == 0.0f); // beyond the plan's two channels
    }
    CHECK(engine.plan_version_seen() == 7);
    CHECK(engine.callbacks() == 2);

    engine.publish(nullptr);
    CHECK(engine.retired_pending() == 1);
    engine.process(BlockContext{100, 200, 48000.0}, out.data(), 2);
    CHECK(channels[0][50] == 0.0f);
    CHECK(engine.collect() == 1);
    CHECK(engine.retired_pending() == 0);
}

TEST_CASE("Engine output does not depend on how callbacks split the timeline", "[engine][front]") {
    auto render_with = [](const std::vector<std::uint32_t>& callbacks) {
        Engine engine;
        CompileResult r = compile_plan(tn::make_mix_graph(64));
        REQUIRE(r);
        engine.publish(std::move(r.plan));
        std::vector<float> left;
        std::vector<float> right;
        std::vector<float> a(1024);
        std::vector<float> b(1024);
        float* out[2] = {a.data(), b.data()};
        std::int64_t t = 0;
        std::size_t i = 0;
        while (t < 2000) {
            const std::uint32_t frames = callbacks[i++ % callbacks.size()];
            engine.process(BlockContext{frames, t, 48000.0}, out, 2);
            left.insert(left.end(), a.begin(), a.begin() + frames);
            right.insert(right.end(), b.begin(), b.begin() + frames);
            t += frames;
        }
        left.resize(2000);
        right.resize(2000);
        left.insert(left.end(), right.begin(), right.end());
        return left;
    };
    const auto reference = render_with({64});
    CHECK(render_with({1000}) == reference);
    CHECK(render_with({7, 300, 1, 64, 129}) == reference);
}

TEST_CASE("Engine swaps plans atomically under a running audio thread", "[engine][front][threads]") {
    std::atomic<int> destroyed{0};
    constexpr std::uint64_t kPlans = 300;
    hp::rtcheck::reset();
    {
        Engine engine;
        engine.publish(constant_plan(1.0f, 1, 64, &destroyed));
        std::atomic<bool> stop{false};
        std::atomic<bool> wrong_output{false};
        std::atomic<bool> went_back{false};
        std::atomic<std::uint64_t> callbacks{0};
        std::thread audio([&] {
            std::vector<float> a(256);
            std::vector<float> b(256);
            float* out[2] = {a.data(), b.data()};
            std::uint64_t last_version = 0;
            std::int64_t t = 0;
            while (!stop.load(std::memory_order_acquire)) {
                engine.process(BlockContext{256, t, 48000.0}, out, 2);
                t += 256;
                const std::uint64_t version = engine.plan_version_seen();
                const auto expected = static_cast<float>(version);
                for (std::size_t f = 0; f < 256; ++f) {
                    if (a[f] != expected || b[f] != expected) {
                        wrong_output.store(true);
                    }
                }
                if (version < last_version) {
                    went_back.store(true);
                }
                last_version = version;
                callbacks.fetch_add(1, std::memory_order_relaxed);
            }
        });
        for (std::uint64_t v = 2; v <= kPlans; ++v) {
            engine.publish(constant_plan(static_cast<float>(v), v, 64, &destroyed));
            if (v % 8 == 0) {
                (void)engine.collect();
            }
            if (v % 32 == 0) {
                // Let the audio thread pick up a few versions.
                const std::uint64_t seen = callbacks.load();
                while (callbacks.load() < seen + 2) {
                    std::this_thread::yield();
                }
            }
        }
        const std::uint64_t seen = callbacks.load();
        while (callbacks.load() < seen + 2) {
            std::this_thread::yield();
        }
        stop.store(true, std::memory_order_release);
        audio.join();
        CHECK_FALSE(wrong_output.load());
        CHECK_FALSE(went_back.load());
        CHECK(engine.plan_version_seen() == kPlans);
        (void)engine.collect();
        CHECK(engine.retired_pending() == 0);
        CHECK(destroyed.load() == static_cast<int>(kPlans) - 1); // every plan but the current one
        if (operator_new_layer_active()) {
            CHECK(hp::rtcheck::violation_count() == 0); // the audio thread never allocated or freed
        }
    }
    CHECK(destroyed.load() == static_cast<int>(kPlans));
}

namespace {

/// Stalls the first helper that joins a run after arm() inside the pool's on_join hook, until
/// release() (bounded, so a broken pool fails the test instead of hanging it).
class StallControl {
public:
    static void on_join(unsigned, std::uint64_t, void* user) noexcept {
        auto* self = static_cast<StallControl*>(user);
        if (!self->armed_.exchange(false)) {
            return;
        }
        self->stalled_.store(true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!self->released_.load()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                self->timed_out_.store(true);
                break;
            }
            std::this_thread::yield();
        }
        self->stalled_.store(false);
    }
    void arm() noexcept { armed_.store(true); }
    void release() noexcept { released_.store(true); }
    [[nodiscard]] bool stalled() const noexcept { return stalled_.load(); }
    [[nodiscard]] bool timed_out() const noexcept { return timed_out_.load(); }

private:
    std::atomic<bool> armed_{false};
    std::atomic<bool> stalled_{false};
    std::atomic<bool> released_{false};
    std::atomic<bool> timed_out_{false};
};

/// Two constant sources summed by a mixer; the sources count their destruction.
std::unique_ptr<RenderPlan> sum_plan(float a, float b, std::uint64_t version, std::atomic<int>* destroyed) {
    GraphDesc g;
    g.output = 9;
    g.max_block = 64;
    g.version = version;
    g.add_node(9, mixer(), "sum");
    g.add_node(1, std::make_shared<tn::ConstantSource>(a, destroyed), "a");
    g.add_node(2, std::make_shared<tn::ConstantSource>(b, destroyed), "b");
    g.connect(1, 9);
    g.connect(2, 9);
    CompileResult r = compile_plan(g);
    if (!r) {
        throw std::runtime_error(r.message);
    }
    return std::move(r.plan);
}

bool all_equal(const std::vector<float>& values, float expected) {
    return std::all_of(values.begin(), values.end(), [expected](float v) { return v == expected; });
}

} // namespace

TEST_CASE("the audio thread completes blocks while a helper is stalled inside a run",
          "[engine][front][pool][threads]") {
    StallControl control;
    std::atomic<int> destroyed_a{0};
    std::atomic<int> destroyed_b{0};
    PortableWorkerPool pool(2, WorkerHooks{nullptr, nullptr, &control, &StallControl::on_join}, 1u << 20);
    {
        EngineConfig config;
        config.pool = &pool;
        config.parallel_gate = ParallelGateOptions::always_parallel(); // helpers must join
        Engine engine(config);
        engine.publish(sum_plan(1.0f, 2.0f, 1, &destroyed_a));
        std::vector<float> a(64);
        float* out[1] = {a.data()};
        std::int64_t t = 0;
        const auto block = [&] {
            engine.process(BlockContext{64, t, 48000.0}, out, 1);
            t += 64;
        };

        // Arm the stall and render until a helper has joined a run and stalled in it. Every call
        // must return although that helper never leaves the run.
        control.arm();
        for (int i = 0; i < 100000 && !control.stalled(); ++i) {
            block();
            REQUIRE(all_equal(a, 3.0f));
        }
        REQUIRE(control.stalled());
        // The block the helper joined was completed without it.
        CHECK(all_equal(a, 3.0f));

        // While it stays inside, later blocks render on the audio thread alone, without waiting.
        const std::uint64_t serial_before = pool.serial_runs();
        const std::uint64_t joins_before = pool.helper_joins();
        for (int i = 0; i < 10; ++i) {
            block();
            CHECK(all_equal(a, 3.0f));
        }
        CHECK(control.stalled());
        CHECK(pool.serial_runs() == serial_before + 10);
        CHECK(pool.helper_joins() == joins_before);
        CHECK_FALSE(pool.helpers_idle());
        CHECK(engine.held_sections() >= 10);

        // A plan retired while the helper may still touch it is not freed.
        engine.publish(sum_plan(5.0f, 6.0f, 2, &destroyed_b));
        block();
        CHECK(all_equal(a, 11.0f));
        CHECK(engine.collect() == 0);
        CHECK(engine.retired_pending() == 1);
        CHECK(destroyed_a.load() == 0);

        // Once the helper has left, the next callback releases the old plan.
        control.release();
        REQUIRE(wait_until_idle(pool));
        CHECK_FALSE(control.timed_out());
        block();
        CHECK(all_equal(a, 11.0f));
        CHECK(engine.collect() == 1);
        CHECK(destroyed_a.load() == 2);
        CHECK(engine.retired_pending() == 0);
        for (int i = 0; i < 20; ++i) {
            block();
            CHECK(all_equal(a, 11.0f));
        }
    }
    CHECK(destroyed_b.load() == 2);
}

// ---- real-time rule checks on the render path ---------------------------------------------------

namespace {

int* volatile g_leak_sink = nullptr;

void allocate_in_process(void*) noexcept {
    g_leak_sink = new (std::nothrow) int(1);
    delete g_leak_sink;
}

} // namespace

TEST_CASE("the render path neither allocates nor frees on real-time threads", "[engine][rtcheck][threads]") {
    if (!operator_new_layer_active()) {
        SKIP("the operator-new interception layer is not linked into this build");
    }
    PortableWorkerPool pool(3);
    XrunCounter xruns;
    EngineConfig config;
    config.pool = &pool;
    config.parallel_gate = ParallelGateOptions::always_parallel(); // helpers run nodes too
    config.xrun = &xruns;
    Engine engine(config);
    CompileResult r = compile_plan(tn::make_mix_graph(128));
    REQUIRE(r);
    engine.publish(std::move(r.plan));
    std::vector<float> a(512);
    std::vector<float> b(512);
    float* out[2] = {a.data(), b.data()};

    hp::rtcheck::reset();
    for (int i = 0; i < 200; ++i) {
        engine.process(BlockContext{512, std::int64_t{i} * 512, 48000.0}, out, 2);
    }
    CHECK(hp::rtcheck::violation_count() == 0);

    // A node that allocates is caught, on whichever thread runs it.
    GraphDesc bad = tn::make_mix_graph(128);
    bad.add_node(2000, std::make_shared<tn::CallbackNode>(&allocate_in_process, nullptr), "allocating node");
    bad.connect(1000, 2000);
    bad.output = 2000;
    CompileResult r2 = compile_plan(bad);
    REQUIRE(r2);
    engine.publish(std::move(r2.plan));
    hp::rtcheck::reset();
    for (int i = 0; i < 10; ++i) {
        engine.process(BlockContext{512, std::int64_t{i} * 512, 48000.0}, out, 2);
    }
    CHECK(hp::rtcheck::violation_count(hp::rtcheck::Kind::Alloc) == 10 * 4); // 4 blocks per call
    CHECK(hp::rtcheck::violation_count(hp::rtcheck::Kind::Free) == 10 * 4);
    hp::rtcheck::reset();
}

// ---- xrun accounting ----------------------------------------------------------------------------

TEST_CASE("XrunDetector counts timeline and device discontinuities", "[engine][xrun]") {
    XrunCounter counter;
    XrunDetector detector;
    detector.observe(CallbackObservation{0, 0, 64, 48000.0, false}, counter);
    detector.observe(CallbackObservation{0, 64, 64, 48000.0, false}, counter);
    detector.observe(CallbackObservation{0, 128, 32, 48000.0, false}, counter); // block size change is fine
    CHECK(counter.counts().total() == 0);

    detector.observe(CallbackObservation{0, 200, 64, 48000.0, false}, counter); // expected 160
    auto c = counter.counts();
    CHECK(c.timeline_discontinuities == 1);
    CHECK(c.last_event_sample_time == 200);

    detector.observe(CallbackObservation{0, 264, 64, 48000.0, true}, counter); // device flag only
    detector.observe(CallbackObservation{0, 100, 64, 48000.0, false}, counter); // jumped backwards
    c = counter.counts();
    CHECK(c.timeline_discontinuities == 2);
    CHECK(c.device_discontinuities == 1);
    CHECK(c.discontinuities() == 3);
    CHECK(c.late_starts == 0);
    CHECK(detector.observed() == 6);

    detector.reset();
    detector.observe(CallbackObservation{0, 5000, 64, 48000.0, false}, counter); // first after reset
    CHECK(counter.counts().discontinuities() == 3);
    counter.reset();
    CHECK(counter.counts().total() == 0);
    CHECK(counter.counts().last_event_sample_time == -1);
}

TEST_CASE("counts_since measures an interval without resetting the counter", "[engine][xrun]") {
    XrunCounter counter;
    counter.late_start(10, 500);
    counter.deadline_miss(20, 7);
    counter.discontinuity(hp::engine::Discontinuity::Device, 30, 30);
    const hp::engine::XrunCounts baseline = counter.counts();
    CHECK(hp::engine::counts_since(counter.counts(), baseline).total() == 0);

    counter.discontinuity(hp::engine::Discontinuity::Timeline, 40, 41);
    counter.deadline_miss(50, 3);
    const hp::engine::XrunCounts c = hp::engine::counts_since(counter.counts(), baseline);
    CHECK(c.late_starts == 0);
    CHECK(c.deadline_misses == 1);
    CHECK(c.timeline_discontinuities == 1);
    CHECK(c.device_discontinuities == 0);
    CHECK(c.total() == 2);
    CHECK(c.last_event_sample_time == 50);
    CHECK(c.max_over_ticks == 7); // maxima cover the whole life of the counter
    CHECK(counter.counts().total() == 5); // the counter itself is untouched
    // A baseline from a later snapshot (or another counter) never produces a wrapped count.
    CHECK(hp::engine::counts_since(baseline, counter.counts()).total() == 0);
}

TEST_CASE("XrunDetector counts late starts against the previous block length", "[engine][xrun]") {
    // 1 tick = 1 microsecond; 48 frames at 48 kHz = 1000 ticks; late above 1500 ticks.
    XrunCounter counter;
    XrunDetector detector(XrunDetectorConfig{1'000'000, 1.5});
    std::uint64_t start = 10'000;
    std::int64_t t = 0;
    auto callback = [&](std::uint64_t gap, std::uint32_t frames) {
        start += gap;
        detector.observe(CallbackObservation{start, t, frames, 48000.0, false}, counter);
        t += frames;
    };
    callback(0, 48);
    callback(1000, 48);
    callback(1499, 48); // within tolerance
    CHECK(counter.counts().late_starts == 0);
    callback(1600, 96); // late by 600 ticks
    CHECK(counter.counts().late_starts == 1);
    CHECK(counter.counts().max_late_ticks == 600);
    callback(2900, 48); // previous block was 96 frames = 2000 ticks: within 1.5x
    CHECK(counter.counts().late_starts == 1);
    callback(5000, 48); // late by 4000 ticks
    CHECK(counter.counts().late_starts == 2);
    CHECK(counter.counts().max_late_ticks == 4000);
    callback(0, 48); // unmeasured or equal clock values are ignored
    CHECK(counter.counts().late_starts == 2);
    CHECK(counter.counts().discontinuities() == 0);

    CHECK_THROWS_AS(XrunDetector(XrunDetectorConfig{1000, 0.0}), std::invalid_argument);
    CHECK_THROWS_AS(XrunDetector(XrunDetectorConfig{1000, -2.0}), std::invalid_argument);
}

TEST_CASE("XrunDetector does not time against zero-frame callbacks", "[engine][xrun]") {
    // 1 tick = 1 microsecond; 48 frames at 48 kHz = 1000 ticks; late above 1500 ticks.
    XrunCounter counter;
    XrunDetector detector(XrunDetectorConfig{1'000'000, 1.5});
    detector.observe(CallbackObservation{10'000, 0, 48, 48000.0, false}, counter);
    detector.observe(CallbackObservation{10'400, 48, 0, 48000.0, false}, counter); // empty callback
    detector.observe(CallbackObservation{11'000, 48, 48, 48000.0, false}, counter); // on time
    detector.observe(CallbackObservation{12'000, 96, 48, 48000.0, false}, counter);
    CHECK(counter.counts().late_starts == 0);
    // Several empty callbacks in a row do not make the following ones late either.
    detector.observe(CallbackObservation{12'100, 144, 0, 48000.0, false}, counter);
    detector.observe(CallbackObservation{12'200, 144, 0, 48000.0, false}, counter);
    detector.observe(CallbackObservation{13'000, 144, 48, 48000.0, false}, counter);
    detector.observe(CallbackObservation{14'000, 192, 48, 48000.0, false}, counter);
    CHECK(counter.counts().late_starts == 0);
    CHECK(counter.counts().discontinuities() == 0);
    // A real late start after an empty callback is still measured from the last non-empty one.
    detector.observe(CallbackObservation{14'500, 240, 0, 48000.0, false}, counter);
    detector.observe(CallbackObservation{16'000, 240, 48, 48000.0, false}, counter); // 2000 > 1500
    CHECK(counter.counts().late_starts == 1);
    CHECK(counter.counts().max_late_ticks == 1000);
    // A non-finite sample rate disables timing for that reference instead of reporting nonsense.
    detector.observe(CallbackObservation{17'000, 288, 48, std::numeric_limits<double>::infinity(), false}, counter);
    detector.observe(CallbackObservation{90'000, 336, 48, 48000.0, false}, counter);
    CHECK(counter.counts().late_starts == 1);
    CHECK(detector.observed() == 12);

    CHECK_THROWS_AS(XrunDetector(XrunDetectorConfig{1000, std::numeric_limits<double>::infinity()}),
                    std::invalid_argument);
    CHECK_THROWS_AS(XrunDetector(XrunDetectorConfig{1000, std::numeric_limits<double>::quiet_NaN()}),
                    std::invalid_argument);
}

TEST_CASE("Engine feeds the xrun sink from callback information", "[engine][xrun][front]") {
    XrunCounter counter;
    EngineConfig config;
    config.xrun = &counter;
    config.xrun_detector = XrunDetectorConfig{48'000, 1.5}; // 1 tick = 1 frame at 48 kHz
    Engine engine(config);
    engine.publish(constant_plan(1.0f, 1));
    std::vector<float> a(64);
    float* out[1] = {a.data()};
    engine.process(BlockContext{64, 0, 48000.0}, out, 1, CallbackInfo{1000, false});
    engine.process(BlockContext{64, 64, 48000.0}, out, 1, CallbackInfo{1064, false});
    engine.process(BlockContext{64, 128, 48000.0}, out, 1, CallbackInfo{1300, false}); // 236 > 96: late
    engine.process(BlockContext{64, 256, 48000.0}, out, 1, CallbackInfo{1364, true}); // gap + device flag
    CHECK(engine.callbacks() == 4);
    const XrunCounts c = counter.counts();
    CHECK(c.late_starts == 1);
    CHECK(c.timeline_discontinuities == 1);
    CHECK(c.device_discontinuities == 1);
    CHECK(c.max_late_ticks == 236 - 64);
}
