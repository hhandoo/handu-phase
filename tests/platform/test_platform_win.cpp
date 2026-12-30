// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp_platform_win: performance-counter clock, MMCSS scope, processor topology and the
// Windows worker pool.

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/platform/win/win.hpp"
#include "support/test_nodes.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace win = hp::platform::win;
using namespace hp::engine;

TEST_CASE("the performance counter is monotonic and has a sensible rate", "[platform][win]") {
    const std::uint64_t frequency = win::qpc_frequency();
    CHECK(frequency >= 1'000'000); // at least microsecond resolution on supported systems
    CHECK(win::qpc_frequency() == frequency);
    std::uint64_t previous = win::qpc_now();
    for (int i = 0; i < 10'000; ++i) {
        const std::uint64_t now = win::qpc_now();
        REQUIRE(now >= previous);
        previous = now;
    }
    const hp::timing::ClockSource clock = win::qpc_clock_source();
    REQUIRE(clock.valid());
    CHECK(clock.ticks_per_second == frequency);
    const std::uint64_t a = clock.now(clock.context);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const std::uint64_t b = clock.now(clock.context);
    const double elapsed = static_cast<double>(b - a) / static_cast<double>(frequency);
    CHECK(elapsed >= 0.015);
    CHECK(elapsed < 5.0);
}

TEST_CASE("MmcssScope registers and reverts the calling thread", "[platform][win]") {
    std::thread worker([] {
        win::set_thread_name(L"hp-test-mmcss");
        const win::MmcssScope scope;
        // MMCSS may be unavailable (for example in some service sessions); then the error is set.
        if (scope.ok()) {
            CHECK(scope.error() == 0);
        } else {
            CHECK(scope.error() != 0);
        }
    });
    worker.join();

    const win::MmcssScope invalid(L"no such task name");
    CHECK_FALSE(invalid.ok());
    CHECK(invalid.error() != 0);
}

namespace {

class CountingJob final : public IWorkerJob {
public:
    explicit CountingJob(unsigned participants) : participants_(participants) {}
    void work(unsigned) noexcept override {
        arrived_.fetch_add(1);
        // Bounded wait so that a helper that never arrives fails the test instead of hanging it.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (arrived_.load(std::memory_order_acquire) < participants_ &&
               std::chrono::steady_clock::now() < deadline) {
            hp::rt::cpu_relax();
        }
    }
    void reset() noexcept { arrived_.store(0); }
    [[nodiscard]] unsigned arrived() const noexcept { return arrived_.load(); }

private:
    unsigned participants_;
    std::atomic<unsigned> arrived_{0};
};

} // namespace

TEST_CASE("processor_topology finds the highest efficiency class and derives the helper count",
          "[platform][win]") {
    const win::ProcessorTopology t = win::processor_topology();
    REQUIRE(t.logical > 0);
    CHECK(t.cores > 0);
    CHECK(t.cores <= t.logical);
    CHECK(t.classes >= 1);
    CHECK(t.performance_cores >= 1);
    CHECK(t.performance_cores <= t.cores);
    CHECK(t.performance_logical >= t.performance_cores);
    CHECK(t.performance_logical <= t.logical);
    if (t.classes == 1) {
        CHECK(t.performance_logical == t.logical);
        CHECK(t.performance_cores == t.cores);
    } else {
        CHECK(t.performance_cores < t.cores);
    }
    CHECK(win::performance_logical_processors() == t.performance_logical);
    CHECK(win::default_worker_count() == win::default_worker_count(t, 0));
}

TEST_CASE("default_worker_count follows the performance cores", "[platform][win]") {
    const auto topo = [](unsigned logical, unsigned cores, unsigned p_logical, unsigned p_cores, unsigned classes) {
        win::ProcessorTopology t;
        t.logical = logical;
        t.cores = cores;
        t.performance_logical = p_logical;
        t.performance_cores = p_cores;
        t.classes = classes;
        return t;
    };
    // 8 performance cores with two threads each plus 4 efficiency cores: one helper per
    // performance core besides the audio thread's.
    CHECK(win::default_worker_count(topo(20, 12, 16, 8, 2), 20) == 7);
    // Not hybrid, with simultaneous multithreading: every core is in the one class.
    CHECK(win::default_worker_count(topo(16, 8, 16, 8, 1), 16) == 7);
    // Not hybrid, one thread per core.
    CHECK(win::default_worker_count(topo(6, 6, 6, 6, 1), 6) == 5);
    // One core: no helpers.
    CHECK(win::default_worker_count(topo(2, 1, 2, 1, 1), 2) == 0);
    CHECK(win::default_worker_count(topo(1, 1, 1, 1, 1), 1) == 0);
    // Many cores: capped.
    CHECK(win::default_worker_count(topo(128, 64, 128, 64, 1), 128) == win::kMaxDefaultWorkers);
    // Topology unavailable: assume two threads per core.
    const win::ProcessorTopology unknown;
    CHECK(win::default_worker_count(unknown, 20) == 9);
    CHECK(win::default_worker_count(unknown, 4) == 1);
    CHECK(win::default_worker_count(unknown, 2) == 0);
    CHECK(win::default_worker_count(unknown, 1) == 0);
    CHECK(win::default_worker_count(unknown, 0) == 0);
    CHECK(win::default_worker_count(unknown, 200) == win::kMaxDefaultWorkers);
}

TEST_CASE("WinWorkerPool starts helpers, registers them and runs jobs on all of them", "[platform][win][threads]") {
    constexpr unsigned kHelpers = 3;
    // The job outlives the pool: run() returns without waiting for helpers to leave work().
    CountingJob job(kHelpers + 1);
    win::WinWorkerPool pool(kHelpers);
    CHECK(pool.worker_count() == kHelpers);
    CHECK(pool.mmcss_registered() + pool.mmcss_failed() == kHelpers);
    if (pool.mmcss_failed() == 0) {
        CHECK(pool.last_mmcss_error() == 0);
    }
    const auto wait_idle = [&pool] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!pool.helpers_idle() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        return pool.helpers_idle();
    };
    for (int i = 0; i < 20; ++i) {
        // Let helpers leave the previous run, or this run would execute on the caller alone.
        REQUIRE(wait_idle());
        job.reset();
        pool.run(job);
        REQUIRE(job.arrived() == kHelpers + 1);
    }

    // A bounded run lets only the chosen helper in.
    CountingJob pair(2);
    const std::uint64_t joins_before = pool.portable().helper_joins();
    for (int i = 0; i < 20; ++i) {
        REQUIRE(wait_idle());
        pair.reset();
        pool.run(pair, 1);
        REQUIRE(pair.arrived() == 2);
    }
    REQUIRE(wait_idle());
    CHECK(pool.portable().helper_joins() - joins_before == 20);

    win::WorkerPoolOptions options;
    options.mmcss = false;
    win::WinWorkerPool plain(2, options);
    CHECK(plain.mmcss_registered() == 0);
    CHECK(plain.mmcss_failed() == 0);
}

TEST_CASE("rendering with WinWorkerPool matches serial rendering bit for bit", "[platform][win][threads]") {
    auto render = [](IWorkerPool* pool) {
        EngineConfig config;
        config.pool = pool;
        config.parallel_gate = ParallelGateOptions::always_parallel(); // hash the parallel path
        Engine engine(config);
        CompileResult r = compile_plan(hp::test::make_mix_graph(256));
        REQUIRE(r);
        engine.publish(std::move(r.plan));
        std::vector<float> left(256);
        std::vector<float> right(256);
        float* out[2] = {left.data(), right.data()};
        std::uint64_t hash = hp::test::fnv1a64(nullptr, 0);
        for (std::int64_t t = 0; t < 48'000; t += 256) {
            engine.process(BlockContext{256, t, 48000.0}, out, 2);
            hash = hp::test::fnv1a64(left.data(), sizeof(float) * left.size(), hash);
            hash = hp::test::fnv1a64(right.data(), sizeof(float) * right.size(), hash);
        }
        return hash;
    };
    const std::uint64_t serial = render(nullptr);
    win::WinWorkerPool pool(3);
    CHECK(render(&pool) == serial);
}
