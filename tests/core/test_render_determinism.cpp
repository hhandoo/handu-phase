// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Deterministic offline render: the same graph rendered with every combination of worker count
// and callback size must produce bit-identical output. The test computes the hash of the first
// configuration and requires every other configuration to match it; the value itself is printed
// for information only (it may differ between compilers and architectures).

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "support/test_nodes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace hp::engine;
namespace tn = hp::test;

namespace {

constexpr std::uint32_t kMaxBlock = 512;
constexpr std::int64_t kTotalFrames = 48'000;
constexpr std::uint32_t kChannels = 2;

struct RenderResult {
    std::uint64_t hash = 0;
    double energy = 0.0;
};

/// Renders kTotalFrames through a fresh engine. `workers` < 0 means no pool at all.
RenderResult render(int workers, const std::vector<std::uint32_t>& callbacks) {
    std::unique_ptr<PortableWorkerPool> pool;
    if (workers >= 0) {
        pool = std::make_unique<PortableWorkerPool>(static_cast<unsigned>(workers));
    }
    EngineConfig config;
    config.pool = pool.get();
    config.parallel_gate = ParallelGateOptions::always_parallel(); // hash the parallel path
    Engine engine(config);
    CompileResult compiled = compile_plan(tn::make_mix_graph(kMaxBlock, kChannels, 8));
    REQUIRE(compiled);
    REQUIRE(compiled.plan->output_latency() == 37);
    engine.publish(std::move(compiled.plan));

    std::vector<float> left(8192);
    std::vector<float> right(8192);
    float* out[kChannels] = {left.data(), right.data()};
    RenderResult result;
    result.hash = tn::fnv1a64(nullptr, 0);
    std::int64_t t = 0;
    for (std::size_t i = 0; t < kTotalFrames; ++i) {
        std::uint32_t frames = callbacks[i % callbacks.size()];
        if (std::int64_t{frames} > kTotalFrames - t) {
            frames = static_cast<std::uint32_t>(kTotalFrames - t);
        }
        engine.process(BlockContext{frames, t, 48000.0}, out, kChannels);
        for (std::uint32_t f = 0; f < frames; ++f) {
            const float frame[kChannels] = {left[f], right[f]};
            result.hash = tn::fnv1a64(frame, sizeof(frame), result.hash);
            result.energy += static_cast<double>(frame[0]) * static_cast<double>(frame[0]);
        }
        t += frames;
    }
    return result;
}

std::string describe(int workers, const std::vector<std::uint32_t>& callbacks) {
    std::string text = workers < 0 ? "no pool" : std::to_string(workers) + " helper(s)";
    text += ", callbacks {";
    for (std::size_t i = 0; i < callbacks.size(); ++i) {
        text += (i == 0 ? "" : ",") + std::to_string(callbacks[i]);
    }
    return text + "}";
}

} // namespace

TEST_CASE("offline render is bit-identical across worker counts and block sizes", "[engine][determinism][threads]") {
    const std::vector<int> worker_counts{-1, 0, 1, 2, 3, 7};
    const std::vector<std::vector<std::uint32_t>> callback_patterns{
        {kMaxBlock}, {32}, {1}, {4096}, {1, 17, 64, 511, 128, 3, 300, 1000}};

    const RenderResult reference = render(worker_counts.front(), callback_patterns.front());
    CHECK(reference.energy > 1.0); // the graph produces a real signal, not silence
    std::printf("render hash (%lld frames, %u channels): 0x%016llx\n", static_cast<long long>(kTotalFrames),
                kChannels, static_cast<unsigned long long>(reference.hash));

    for (const int workers : worker_counts) {
        for (const auto& callbacks : callback_patterns) {
            const RenderResult result = render(workers, callbacks);
            INFO(describe(workers, callbacks));
            CHECK(result.hash == reference.hash);
        }
    }
}

TEST_CASE("repeated renders with the same configuration are identical", "[engine][determinism][threads]") {
    const RenderResult first = render(3, {64});
    for (int i = 0; i < 5; ++i) {
        CHECK(render(3, {64}).hash == first.hash);
    }
}
