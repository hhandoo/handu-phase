// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the cost gate of parallel rendering (hp/engine/parallel_gate.hpp): the policy on its
// own, the cost measurement of RenderPlan, and the Engine driving both with a fake clock whose
// ticks advance only inside nodes, so that block costs are exact.

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/engine/parallel_gate.hpp"
#include "support/test_nodes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace hp::engine;
namespace tn = hp::test;

namespace {

constexpr std::uint64_t kTicksPerSecond = 1'000'000; // 1 tick = 1 microsecond
constexpr std::uint32_t kFrames = 480;               // 10 ms at 48 kHz
constexpr double kRate = 48000.0;

/// A clock that only moves when a node advances it.
struct FakeClock {
    std::atomic<std::uint64_t> ticks{1'000};
    std::atomic<std::uint64_t> node_cost{0}; // ticks each cost node adds per block

    static std::uint64_t read(void* self) noexcept {
        return static_cast<FakeClock*>(self)->ticks.load(std::memory_order_relaxed);
    }
    static void spend(void* self) noexcept {
        auto* clock = static_cast<FakeClock*>(self);
        clock->ticks.fetch_add(clock->node_cost.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    [[nodiscard]] CostClock cost_clock() noexcept { return CostClock{&FakeClock::read, this, kTicksPerSecond}; }
};

/// source -> `width` cost nodes -> mixer: parallelism `width`; a block costs width * node_cost.
GraphDesc cost_graph(FakeClock& clock, NodeId width, std::uint32_t max_block = kFrames) {
    GraphDesc g;
    g.max_block = max_block;
    g.channels = 1;
    g.output = 2;
    g.add_node(1, std::make_shared<tn::ConstantSource>(0.25f), "source");
    g.add_node(2, std::make_shared<tn::Mixer>(), "mix");
    for (NodeId k = 0; k < width; ++k) {
        g.add_node(100 + k, std::make_shared<tn::CallbackNode>(&FakeClock::spend, &clock), "cost");
        g.connect(1, 100 + k);
        g.connect(100 + k, 2);
    }
    return g;
}

/// A pool that records each request and runs the job on the caller alone (allowed by the pool
/// contract: begin_parallel() is not called, so the plan renders serially in work(0)).
class RecordingPool final : public IWorkerPool {
public:
    explicit RecordingPool(unsigned workers) : workers_(workers) {}
    [[nodiscard]] unsigned worker_count() const noexcept override { return workers_; }
    using IWorkerPool::run;
    void run(IWorkerJob& job, unsigned max_helpers) noexcept override {
        requests.push_back(max_helpers);
        job.work(0);
    }
    [[nodiscard]] bool helpers_idle() const noexcept override { return true; }
    std::vector<unsigned> requests; // test thread only; reserved up front

private:
    unsigned workers_;
};

/// Feeds `cost` twice so that a confirming gate takes it as its estimate.
void settle(ParallelGate& gate, std::uint64_t cost) {
    gate.observe(cost);
    gate.observe(cost);
}

} // namespace

// ---- the policy ---------------------------------------------------------------------------------

TEST_CASE("ParallelGate keeps cheap blocks serial and never shares a chain", "[engine][gate]") {
    ParallelGate gate(ParallelGateOptions{}, kTicksPerSecond);
    CHECK_FALSE(gate.forced());
    CHECK(gate.enter_threshold(kFrames, kRate) == 2'500); // 25 % of 10 ms
    CHECK(gate.enter_threshold(64, kRate) == 500);         // the 0.5 ms floor
    CHECK(gate.enter_threshold(kFrames, 0.0) == 500);      // no budget known: the floor
    for (int i = 0; i < 1000; ++i) {
        CHECK(gate.decide(kFrames, kRate, 16, 7) == 0);
        gate.observe(400); // the 16-track graph of the timing harness: about 0.4 ms
    }
    CHECK_FALSE(gate.parallel_mode());
    CHECK(gate.switches() == 0);

    // However expensive, a plan of parallelism 1 or a pool without helpers is never shared.
    settle(gate, 50'000);
    CHECK(gate.decide(kFrames, kRate, 1, 7) == 0);
    CHECK(gate.decide(kFrames, kRate, 0, 7) == 0);
    CHECK(gate.decide(kFrames, kRate, 16, 0) == 0);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 7);
}

TEST_CASE("ParallelGate goes parallel on the third block of a sustained rise and ignores a single outlier",
          "[engine][gate]") {
    ParallelGate gate(ParallelGateOptions{}, kTicksPerSecond);
    settle(gate, 300);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 0);

    // One very long block (an audio thread pre-empted in the middle of a serial block) changes
    // nothing.
    gate.observe(30'000);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 0);
    gate.observe(300);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 0);
    CHECK(gate.switches() == 0);

    // A graph edit makes every block cost 4 ms: the second expensive block sets the estimate,
    // so the block after it is parallel.
    gate.observe(4'000);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 0);
    gate.observe(4'000);
    CHECK(gate.estimate() == 4'000);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 7); // ceil(4000 / 500) - 1 = 7
    CHECK(gate.switches() == 1);

    // Without confirmation a single block is enough.
    ParallelGateOptions eager;
    eager.confirm_rise = false;
    ParallelGate fast(eager, kTicksPerSecond);
    fast.observe(300);
    CHECK(fast.decide(kFrames, kRate, 16, 7) == 0);
    fast.observe(4'000);
    CHECK(fast.decide(kFrames, kRate, 16, 7) == 7);
}

TEST_CASE("ParallelGate probes in parallel once after an over-budget block", "[engine][gate]") {
    ParallelGate gate(ParallelGateOptions{}, kTicksPerSecond);
    REQUIRE(gate.budget_ticks(kFrames, kRate) == 10'000);
    CHECK(gate.budget_ticks(kFrames, 0.0) == 0);
    settle(gate, 300);
    REQUIRE(gate.decide(kFrames, kRate, 16, 7) == 0);

    // A single over-budget block (here an outlier): the next block alone is a parallel probe, the
    // mode and the estimate do not change, and the gate is serial again after it.
    gate.observe(30'000, kFrames, kRate);
    CHECK(gate.estimate() < 30'000);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 7); // helpers for 30 ms, capped
    CHECK_FALSE(gate.parallel_mode());
    CHECK(gate.probes() == 1);
    gate.observe(300, kFrames, kRate);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 0);
    CHECK(gate.switches() == 0);
    CHECK(gate.estimate() <= 300);

    // A probe is used once, even if no block is observed in between.
    gate.observe(12'000, kFrames, kRate);
    CHECK(gate.decide(kFrames, kRate, 16, 3) == 3);
    CHECK(gate.decide(kFrames, kRate, 16, 3) == 0);
    CHECK(gate.probes() == 2);

    // A real step above the budget (12 ms of a 10 ms block): the probe block measures it again,
    // which confirms the rise, so only the first block was late.
    ParallelGate step(ParallelGateOptions{}, kTicksPerSecond);
    settle(step, 300);
    step.observe(12'000, kFrames, kRate); // late, rendered serially
    CHECK(step.decide(kFrames, kRate, 16, 7) == 7); // probe
    step.observe(12'000, kFrames, kRate);
    CHECK(step.estimate() == 12'000);
    CHECK(step.decide(kFrames, kRate, 16, 7) == 7); // parallel mode now
    CHECK(step.parallel_mode());
    CHECK(step.switches() == 1);
    CHECK(step.probes() == 1);

    // Below the budget no probe is armed: confirmation applies (4 ms of 10 ms).
    ParallelGate below(ParallelGateOptions{}, kTicksPerSecond);
    settle(below, 300);
    below.observe(4'000, kFrames, kRate);
    CHECK(below.decide(kFrames, kRate, 16, 7) == 0);
    CHECK(below.probes() == 0);

    // In parallel mode a probe raises the helper count for one block.
    ParallelGate busy(ParallelGateOptions{}, kTicksPerSecond);
    settle(busy, 3'000);
    REQUIRE(busy.decide(kFrames, kRate, 16, 15) == 5); // ceil(3000 / 500) - 1
    busy.observe(11'000, kFrames, kRate);
    CHECK(busy.decide(kFrames, kRate, 16, 15) == 15); // ceil(11000 / 500) - 1, capped
    busy.observe(3'000, kFrames, kRate);
    CHECK(busy.decide(kFrames, kRate, 16, 15) == 5);
    CHECK(busy.probes() == 0); // counted only when a probe makes a serial-mode block parallel

    // No probe without a budget, without confirmation (the estimate follows at once) or when
    // forced (always parallel anyway).
    ParallelGate unknown(ParallelGateOptions{}, kTicksPerSecond);
    unknown.observe(30'000, kFrames, 0.0);
    CHECK(unknown.decide(kFrames, 0.0, 16, 7) == 0);
    ParallelGateOptions eager;
    eager.confirm_rise = false;
    ParallelGate fast(eager, kTicksPerSecond);
    fast.observe(12'000, kFrames, kRate);
    CHECK(fast.decide(kFrames, kRate, 16, 7) == 7);
    CHECK(fast.probes() == 0);
    ParallelGate forced(ParallelGateOptions::always_parallel(), kTicksPerSecond);
    forced.observe(30'000, kFrames, kRate);
    CHECK(forced.decide(kFrames, kRate, 16, 7) == 7);
    CHECK(forced.probes() == 0);
}

TEST_CASE("ParallelGate without a known budget uses the floor, or never goes parallel", "[engine][gate]") {
    ParallelGateOptions no_floor;
    no_floor.min_parallel_us = 0.0; // budget_fraction stays 0.25: not forced
    ParallelGate gate(no_floor, kTicksPerSecond);
    CHECK_FALSE(gate.forced());
    CHECK(gate.enter_threshold(kFrames, kRate) == 2'500);
    CHECK(gate.enter_threshold(kFrames, 0.0) == std::numeric_limits<std::uint64_t>::max());
    CHECK(gate.enter_threshold(kFrames, std::numeric_limits<double>::quiet_NaN()) ==
          std::numeric_limits<std::uint64_t>::max());
    settle(gate, 50'000);
    CHECK(gate.decide(kFrames, 0.0, 16, 7) == 0);
    CHECK(gate.decide(kFrames, std::numeric_limits<double>::quiet_NaN(), 16, 7) == 0);
    CHECK(gate.decide(kFrames, kRate, 16, 7) == 7); // a known budget again
}

TEST_CASE("ParallelGate falls slowly and does not flap around the threshold", "[engine][gate]") {
    ParallelGate gate(ParallelGateOptions{}, kTicksPerSecond);
    settle(gate, 4'000);
    REQUIRE(gate.decide(kFrames, kRate, 16, 15) == 7);

    // Between the leave threshold (0.6 * 2500 = 1500) and the enter threshold: stays parallel.
    for (int i = 0; i < 500; ++i) {
        gate.observe(2'000);
        CHECK(gate.decide(kFrames, kRate, 16, 15) > 0);
    }
    CHECK(gate.estimate() == 2'000);
    CHECK(gate.decide(kFrames, kRate, 16, 15) == 3); // ceil(2000 / 500) - 1
    CHECK(gate.switches() == 1);

    // The cost drops to nothing: the estimate falls by 1/64 per block, so the gate stays
    // parallel for a while and turns serial once the estimate is below 1500 (about 19 blocks).
    int blocks = 0;
    while (gate.decide(kFrames, kRate, 16, 15) != 0) {
        gate.observe(100);
        ++blocks;
        REQUIRE(blocks < 1000);
    }
    CHECK(blocks >= 15);
    CHECK(blocks <= 25);
    CHECK_FALSE(gate.parallel_mode());
    CHECK(gate.switches() == 2);

    // Costs that alternate across the threshold every block never switch it back on: with
    // confirmation the estimate rises only to the cheaper of each pair.
    ParallelGate flapping(ParallelGateOptions{}, kTicksPerSecond);
    for (int i = 0; i < 2000; ++i) {
        flapping.observe(i % 2 == 0 ? 2'600 : 1'400);
        CHECK(flapping.decide(kFrames, kRate, 16, 15) == 0);
    }
    CHECK(flapping.switches() == 0);

    // A cost that hovers between the thresholds after entering does not leave either.
    ParallelGate hovering(ParallelGateOptions{}, kTicksPerSecond);
    settle(hovering, 2'600);
    for (int i = 0; i < 2000; ++i) {
        hovering.observe(i % 2 == 0 ? 2'600 : 1'600);
        CHECK(hovering.decide(kFrames, kRate, 16, 15) > 0);
    }
    CHECK(hovering.switches() == 1);
}

TEST_CASE("ParallelGate asks for more helpers as the cost grows", "[engine][gate]") {
    const auto helpers_for = [](std::uint64_t cost, std::uint32_t parallelism, unsigned workers) {
        ParallelGate gate(ParallelGateOptions{}, kTicksPerSecond);
        settle(gate, cost);
        return gate.decide(64, kRate, parallelism, workers); // threshold: the 500 us floor
    };
    CHECK(helpers_for(400, 16, 15) == 0);    // below the threshold
    CHECK(helpers_for(500, 16, 15) == 0);    // parallel mode, but one thread's worth of work
    CHECK(helpers_for(501, 16, 15) == 1);
    CHECK(helpers_for(1'000, 16, 15) == 1);
    CHECK(helpers_for(1'001, 16, 15) == 2);
    CHECK(helpers_for(2'500, 16, 15) == 4);
    CHECK(helpers_for(5'000, 16, 15) == 9);
    CHECK(helpers_for(100'000, 16, 15) == 15); // capped by parallelism - 1 and the pool
    CHECK(helpers_for(100'000, 16, 7) == 7);
    CHECK(helpers_for(100'000, 3, 15) == 2);

    ParallelGateOptions coarse;
    coarse.per_helper_us = 2'000.0;
    ParallelGate gate(coarse, kTicksPerSecond);
    settle(gate, 5'000);
    CHECK(gate.decide(kFrames, kRate, 16, 15) == 2); // ceil(5000 / 2000) - 1
}

TEST_CASE("ParallelGate with a zero threshold forces parallel rendering", "[engine][gate]") {
    const ParallelGateOptions options = ParallelGateOptions::always_parallel();
    CHECK(options.forces_parallel());
    CHECK_FALSE(ParallelGateOptions{}.forces_parallel());
    ParallelGate gate(options, kTicksPerSecond);
    CHECK(gate.forced());
    CHECK(gate.parallel_mode());
    CHECK(gate.enter_threshold(kFrames, kRate) == 0);
    for (int i = 0; i < 10; ++i) {
        CHECK(gate.decide(kFrames, kRate, 16, 7) == 7); // the full request, whatever the cost
        CHECK(gate.decide(kFrames, kRate, 4, 7) == 3);
        gate.observe(static_cast<std::uint64_t>(i));
    }
    CHECK(gate.decide(kFrames, kRate, 1, 7) == 0); // still never for a chain
    CHECK(gate.decide(kFrames, kRate, 16, 0) == 0);
    CHECK(gate.switches() == 0);
}

TEST_CASE("ParallelGate rejects invalid options", "[engine][gate]") {
    const auto rejects = [](auto change) {
        ParallelGateOptions options;
        change(options);
        CHECK_THROWS_AS(ParallelGate(options, kTicksPerSecond), std::invalid_argument);
    };
    CHECK_THROWS_AS(ParallelGate(ParallelGateOptions{}, 0), std::invalid_argument);
    rejects([](ParallelGateOptions& o) { o.budget_fraction = -0.1; });
    rejects([](ParallelGateOptions& o) { o.min_parallel_us = std::numeric_limits<double>::quiet_NaN(); });
    rejects([](ParallelGateOptions& o) { o.serial_ratio = 1.5; });
    rejects([](ParallelGateOptions& o) { o.per_helper_us = 0.0; });
    rejects([](ParallelGateOptions& o) { o.fall_divisor = 0; });
    EngineConfig config;
    config.parallel_gate.serial_ratio = -1.0;
    CHECK_THROWS_AS(Engine(config), std::invalid_argument);
}

// ---- cost measurement ---------------------------------------------------------------------------

TEST_CASE("RenderPlan measures the serial-equivalent cost of a block", "[engine][gate][render]") {
    FakeClock clock;
    clock.node_cost = 7;
    CompileResult r = compile_plan(cost_graph(clock, 6));
    REQUIRE(r);
    RecordingPool recording(7);
    recording.requests.reserve(16);

    // Without a clock nothing is measured.
    r.plan->execute(BlockContext{kFrames, 0, kRate}, nullptr);
    CHECK(r.plan->last_block_cost() == 0);
    // Serially, the whole block is timed: the six cost nodes.
    r.plan->execute(BlockContext{kFrames, 0, kRate}, &recording, 0, clock.cost_clock());
    CHECK(recording.requests.empty());
    CHECK(r.plan->last_block_cost() == 42);
    // A pool run that the pool executes on the caller alone is timed as a serial block.
    r.plan->execute(BlockContext{kFrames, 0, kRate}, &recording, 3, clock.cost_clock());
    REQUIRE(recording.requests.size() == 1);
    CHECK(recording.requests[0] == 3);
    CHECK(r.plan->last_block_cost() == 42);
    // A request is capped by parallelism - 1 and by the pool.
    r.plan->execute(BlockContext{kFrames, 0, kRate}, &recording, 100, clock.cost_clock());
    REQUIRE(recording.requests.size() == 2);
    CHECK(recording.requests[1] == 5);
}

TEST_CASE("RenderPlan sums node times across helpers in a parallel block", "[engine][gate][threads]") {
    FakeClock clock;
    clock.node_cost = 10;
    CompileResult r = compile_plan(cost_graph(clock, 8));
    REQUIRE(r);
    PortableWorkerPool pool(3);
    std::uint64_t parallel_blocks = 0;
    for (int i = 0; i < 200; ++i) {
        const std::uint64_t serial_before = pool.serial_runs();
        r.plan->execute(BlockContext{kFrames, std::int64_t{i} * kFrames, kRate}, &pool, 3, clock.cost_clock());
        // Each node is timed on the thread that ran it; another thread's node may advance the
        // shared fake clock in the middle, so the sum is at least the exact cost.
        CHECK(r.plan->last_block_cost() >= 80);
        if (pool.serial_runs() == serial_before) {
            ++parallel_blocks;
        } else {
            CHECK(r.plan->last_block_cost() == 80); // timed as a whole on the caller
        }
    }
    CHECK(parallel_blocks > 0);
}

// ---- the Engine ---------------------------------------------------------------------------------

TEST_CASE("Engine renders cheap blocks serially and goes parallel on the third block of a rise",
          "[engine][gate][front]") {
    FakeClock clock;
    clock.node_cost = 20; // 16 nodes: 320 us per block
    RecordingPool recording(15);
    recording.requests.reserve(4096);
    EngineConfig config;
    config.pool = &recording;
    config.cost_clock = clock.cost_clock();
    Engine engine(config);
    CompileResult r = compile_plan(cost_graph(clock, 16));
    REQUIRE(r);
    REQUIRE(r.plan->parallelism() == 16);
    engine.publish(std::move(r.plan));
    CHECK(engine.cost_ticks_per_second() == kTicksPerSecond);
    CHECK_FALSE(engine.gate_forced());

    std::vector<float> out(kFrames);
    float* rows[1] = {out.data()};
    std::int64_t t = 0;
    const auto block = [&] {
        engine.process(BlockContext{kFrames, t, kRate}, rows, 1);
        t += kFrames;
    };

    for (int i = 0; i < 300; ++i) {
        block();
    }
    CHECK(recording.requests.empty());
    CHECK(engine.serial_by_cost_blocks() == 300);
    CHECK(engine.parallel_blocks() == 0);
    CHECK(engine.cost_estimate_ticks() == 320);

    // The graph gets heavier: 16 x 250 us = 4 ms per block, above 25 % of the 10 ms budget.
    clock.node_cost = 250;
    block(); // first expensive block: rendered serially, not yet trusted
    block(); // second: confirms the rise
    CHECK(recording.requests.empty());
    CHECK(engine.cost_estimate_ticks() == 4'000);
    block(); // parallel
    REQUIRE(recording.requests.size() == 1);
    CHECK(recording.requests[0] == 7); // ceil(4000 / 500) - 1
    for (int i = 0; i < 99; ++i) {
        block();
    }
    CHECK(recording.requests.size() == 100);
    CHECK(engine.parallel_blocks() == 100);
    CHECK(engine.helpers_requested() == 700);
    CHECK(engine.serial_by_cost_blocks() == 302);
    CHECK(engine.gate_switches() == 1);
    CHECK(engine.max_block_cost_ticks() == 4'000);

    // Back to cheap: a few blocks stay parallel, then the engine renders serially again.
    clock.node_cost = 20;
    for (int i = 0; i < 300; ++i) {
        block();
    }
    const std::size_t after_drop = recording.requests.size() - 100;
    CHECK(after_drop >= 50); // 4000 -> 1500 at 1/64 per block takes about 63 blocks
    CHECK(after_drop <= 80);
    CHECK(engine.gate_switches() == 2);
    CHECK(engine.serial_by_cost_blocks() + engine.parallel_blocks() == 702);
}

TEST_CASE("Engine carries the cost estimate across plan switches", "[engine][gate][front]") {
    FakeClock clock;
    RecordingPool recording(15);
    recording.requests.reserve(4096);
    EngineConfig config;
    config.pool = &recording;
    config.cost_clock = clock.cost_clock();
    Engine engine(config);
    std::vector<float> out(kFrames);
    float* rows[1] = {out.data()};
    std::int64_t t = 0;
    const auto block = [&] {
        engine.process(BlockContext{kFrames, t, kRate}, rows, 1);
        t += kFrames;
    };
    const auto publish = [&](NodeId width) {
        CompileResult r = compile_plan(cost_graph(clock, width));
        REQUIRE(r);
        engine.publish(std::move(r.plan));
    };
    clock.node_cost = 100;

    // A light plan (4 x 100 us), then a heavy one (16 x 100 us = 1.6 ms, below the 2.5 ms
    // threshold) and a heavier one (16 x 200 us = 3.2 ms, above it but within the budget): the
    // estimate follows each new plan like any sustained rise.
    publish(4);
    for (int i = 0; i < 100; ++i) {
        block();
    }
    CHECK(engine.cost_estimate_ticks() == 400);
    publish(16);
    block();
    block();
    CHECK(engine.cost_estimate_ticks() == 1'600);
    CHECK(recording.requests.empty());
    clock.node_cost = 200;
    block(); // first block of the costlier work: serial, not yet trusted
    block(); // confirms
    CHECK(recording.requests.empty());
    block();
    REQUIRE(recording.requests.size() == 1);
    CHECK(recording.requests[0] == 6); // ceil(3200 / 500) - 1

    // Heavy to light: the estimate carries over and decays, so the light plan is rendered in
    // parallel for a while (its parallelism caps the request), then serially.
    publish(4);
    block();
    REQUIRE(recording.requests.size() == 2);
    CHECK(recording.requests[1] == 3); // parallelism 4 - 1
    const std::size_t before = recording.requests.size();
    for (int i = 0; i < 300; ++i) {
        block();
    }
    const std::size_t parallel_after_swap = recording.requests.size() - before;
    CHECK(parallel_after_swap >= 30); // 3200 -> 1500 at 1/64 per block: about 48 blocks
    CHECK(parallel_after_swap <= 60);
    CHECK_FALSE(engine.gate_forced());
    CHECK(engine.gate_switches() == 2);
    CHECK(engine.cost_estimate_ticks() < 1'000);

    // Light to a plan whose first block is over budget (16 x 700 us = 11.2 ms of 10 ms): the
    // late block makes the next one a probe, which confirms the rise.
    clock.node_cost = 700;
    publish(16);
    const std::size_t base = recording.requests.size();
    block(); // late, serial: nothing was known about the new cost
    CHECK(recording.requests.size() == base);
    block(); // probe
    REQUIRE(recording.requests.size() == base + 1);
    CHECK(recording.requests[base] == 15);
    CHECK(engine.gate_probes() == 1);
    block(); // parallel mode
    REQUIRE(recording.requests.size() == base + 2);
    CHECK(engine.gate_switches() == 3);
    CHECK(engine.gate_probes() == 1);
}

TEST_CASE("Engine gates each chunk of a long callback on the chunk's own budget", "[engine][gate][front]") {
    FakeClock clock;
    clock.node_cost = 50; // 16 nodes: 800 us per chunk, whatever its length
    RecordingPool recording(15);
    recording.requests.reserve(256);
    EngineConfig config;
    config.pool = &recording;
    config.cost_clock = clock.cost_clock();
    Engine engine(config);
    CompileResult r = compile_plan(cost_graph(clock, 16, 128)); // a 480-frame callback: 128, 128, 128, 96
    REQUIRE(r);
    engine.publish(std::move(r.plan));
    std::vector<float> out(kFrames);
    float* rows[1] = {out.data()};
    // A 128-frame chunk has a 2.67 ms budget, so its threshold is 667 us (a 96-frame chunk: the
    // 500 us floor), and 800 us is above both. Against the whole callback's 10 ms budget the
    // threshold would be 2.5 ms and the blocks would stay serial.
    engine.process(BlockContext{kFrames, 0, kRate}, rows, 1);
    CHECK(recording.requests.size() == 2); // chunks 1 and 2 serial (rise confirmed by chunk 2)
    CHECK(engine.serial_by_cost_blocks() == 2);
    CHECK(engine.parallel_blocks() == 2);
    for (int i = 1; i < 10; ++i) {
        engine.process(BlockContext{kFrames, std::int64_t{i} * kFrames, kRate}, rows, 1);
    }
    CHECK(engine.parallel_blocks() == 38);
    CHECK(std::all_of(recording.requests.begin(), recording.requests.end(), [](unsigned h) { return h == 1; }));
}

TEST_CASE("Engine ignores a zero-frame callback in the cost gate", "[engine][gate][front]") {
    FakeClock clock;
    clock.node_cost = 20;
    RecordingPool recording(15);
    recording.requests.reserve(16);
    EngineConfig config;
    config.pool = &recording;
    config.cost_clock = clock.cost_clock();
    Engine engine(config);
    CompileResult r = compile_plan(cost_graph(clock, 16));
    REQUIRE(r);
    engine.publish(std::move(r.plan));
    std::vector<float> out(kFrames);
    float* rows[1] = {out.data()};
    engine.process(BlockContext{kFrames, 0, kRate}, rows, 1);
    engine.process(BlockContext{kFrames, kFrames, kRate}, rows, 1);
    REQUIRE(engine.cost_estimate_ticks() == 320);
    clock.node_cost = 250; // 4 ms
    engine.process(BlockContext{kFrames, 2 * kFrames, kRate}, rows, 1);
    // A zero-frame callback renders nothing, is not observed and so does not reset the pending
    // confirmation of the rise.
    engine.process(BlockContext{0, 3 * kFrames, kRate}, rows, 1);
    CHECK(engine.serial_by_cost_blocks() == 3);
    engine.process(BlockContext{kFrames, 3 * kFrames, kRate}, rows, 1);
    CHECK(engine.cost_estimate_ticks() == 4'000);
    engine.process(BlockContext{kFrames, 4 * kFrames, kRate}, rows, 1);
    CHECK(recording.requests.size() == 1);
}

TEST_CASE("Engine never asks the pool for a chain, however expensive", "[engine][gate][front]") {
    FakeClock clock;
    clock.node_cost = 5'000;
    RecordingPool recording(7);
    EngineConfig config;
    config.pool = &recording;
    config.cost_clock = clock.cost_clock();
    Engine engine(config);
    GraphDesc g;
    g.max_block = kFrames;
    g.channels = 1;
    g.output = 3;
    g.add_node(1, std::make_shared<tn::ConstantSource>(1.0f), "source");
    g.add_node(2, std::make_shared<tn::CallbackNode>(&FakeClock::spend, &clock), "cost");
    g.add_node(3, std::make_shared<tn::CallbackNode>(&FakeClock::spend, &clock), "cost");
    g.connect(1, 2);
    g.connect(2, 3);
    CompileResult r = compile_plan(g);
    REQUIRE(r);
    REQUIRE(r.plan->parallelism() == 1);
    engine.publish(std::move(r.plan));
    std::vector<float> out(kFrames);
    float* rows[1] = {out.data()};
    for (int i = 0; i < 50; ++i) {
        engine.process(BlockContext{kFrames, std::int64_t{i} * kFrames, kRate}, rows, 1);
    }
    CHECK(recording.requests.empty());
    CHECK(engine.serial_by_cost_blocks() == 0); // not a choice of the gate: nothing to share
    CHECK(engine.parallel_blocks() == 0);
    CHECK(engine.cost_estimate_ticks() == 10'000);
}

TEST_CASE("Engine with a forced gate asks for the full helper count on every block", "[engine][gate][front]") {
    FakeClock clock;
    RecordingPool recording(7);
    recording.requests.reserve(64);
    EngineConfig config;
    config.pool = &recording;
    config.cost_clock = clock.cost_clock();
    config.parallel_gate = ParallelGateOptions::always_parallel();
    Engine engine(config);
    CHECK(engine.gate_forced());
    CompileResult r = compile_plan(cost_graph(clock, 16));
    REQUIRE(r);
    engine.publish(std::move(r.plan));
    std::vector<float> out(kFrames);
    float* rows[1] = {out.data()};
    for (int i = 0; i < 20; ++i) {
        engine.process(BlockContext{kFrames, std::int64_t{i} * kFrames, kRate}, rows, 1);
    }
    REQUIRE(recording.requests.size() == 20);
    CHECK(std::all_of(recording.requests.begin(), recording.requests.end(), [](unsigned h) { return h == 7; }));
    CHECK(engine.parallel_blocks() == 20);
    CHECK(engine.serial_by_cost_blocks() == 0);
}

TEST_CASE("gated, forced and serial rendering are bit-identical", "[engine][gate][front][threads]") {
    // The mix graph followed by a pass-through node that advances the fake clock: switching the
    // cost moves the gate between serial and parallel blocks while the audio stays the same.
    const auto render = [](IWorkerPool* pool, const ParallelGateOptions& gate, std::uint64_t* parallel,
                           std::uint64_t* serial) {
        FakeClock clock;
        EngineConfig config;
        config.pool = pool;
        config.cost_clock = clock.cost_clock();
        config.parallel_gate = gate;
        Engine engine(config);
        GraphDesc g = tn::make_mix_graph(256);
        g.add_node(2000, std::make_shared<tn::CallbackNode>(&FakeClock::spend, &clock), "cost");
        g.connect(1000, 2000);
        g.output = 2000;
        CompileResult r = compile_plan(g);
        REQUIRE(r);
        engine.publish(std::move(r.plan));
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* out[2] = {left.data(), right.data()};
        std::uint64_t hash = tn::fnv1a64(nullptr, 0);
        std::int64_t t = 0;
        for (int i = 0; i < 400; ++i) {
            // 100 cheap blocks, 100 expensive ones (2 ms of a 5.3 ms budget), and again.
            clock.node_cost = (i / 100) % 2 == 0 ? 10 : 2'000;
            engine.process(BlockContext{256, t, 48000.0}, out, 2);
            hash = tn::fnv1a64(left.data(), sizeof(float) * left.size(), hash);
            hash = tn::fnv1a64(right.data(), sizeof(float) * right.size(), hash);
            t += 256;
        }
        *parallel = engine.parallel_blocks();
        *serial = engine.serial_by_cost_blocks();
        return hash;
    };
    std::uint64_t parallel = 0;
    std::uint64_t serial = 0;
    const std::uint64_t reference = render(nullptr, ParallelGateOptions{}, &parallel, &serial);
    CHECK(parallel == 0);
    PortableWorkerPool pool(3);
    CHECK(render(&pool, ParallelGateOptions{}, &parallel, &serial) == reference);
    CHECK(parallel > 100); // the expensive phases
    CHECK(serial > 100);   // the cheap phases
    CHECK(render(&pool, ParallelGateOptions::always_parallel(), &parallel, &serial) == reference);
    CHECK(parallel == 400);
    CHECK(serial == 0);
}
