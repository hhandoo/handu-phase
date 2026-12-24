// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp_platform_win: performance-counter clock, MMCSS scope and the Windows worker pool.

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/platform/win/win.hpp"
#include "support/test_nodes.hpp"

#include <catch2/catch_test_macros.hpp>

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
