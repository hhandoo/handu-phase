// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: worker-pool interface used by the render-plan scheduler.
//
// The scheduler only needs "run this job on the calling thread and on up to K helper threads,
// and return as soon as the job is complete". K is the parallelism the job can use (for a render
// plan, its widest set of nodes that can run at once, minus the caller), so a block that has work
// for one or two helpers wakes only those. Platform layers provide pools with real-time thread
// priorities; core provides two portable ones:
//   InlineWorkerPool    no helper threads (offline render, tests)
//   PortableWorkerPool  std::thread helpers; per-thread hooks let a platform layer add priority,
//                       naming or scheduling-class changes without re-implementing the
//                       synchronisation.
//
// Contract between a pool and its jobs.
//   - The caller's work(0) must not return before the job is complete; helpers only speed it up.
//     run() returns when work(0) returns. It does not wait for helpers to leave work(): a helper
//     that was pre-empted inside work() must never be able to stall the audio thread.
//   - run(job, max_helpers) lets at most max_helpers helpers into the run, and wakes no other
//     helper for it. max_helpers == 0 runs the job on the caller alone, without begin_parallel().
//     run(job) is run(job, worker_count()).
//   - Each helper enters work() at most once per run(), and only while that run is open.
//   - Because helpers may still be inside work() after run() returned, a job (and everything its
//     work() touches) must stay valid until helpers_idle() is true or the pool is destroyed. The
//     Engine does this for render plans by keeping its epoch read-side section open.
//   - run() does not let helpers join while any helper is still inside an earlier run: such a run
//     executes on the caller alone (counted by serial_runs() for the portable pool), so a job's
//     per-run state is never reset under a helper that is still working on the previous run.
//   - On the calling thread run() never blocks and makes at most max_helpers wake-up system
//     calls (one per chosen helper that is parked), none while the chosen helpers are spinning.

#pragma once

#include "hp/rt/cpu.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

namespace hp::engine {

class IWorkerJob {
public:
    /// Real-time, the thread that called IWorkerPool::run(). Called before helpers can join a run
    /// that they are allowed to join; never called for a run that executes on the caller alone.
    /// Prepares the per-run state that helpers will read. Returning false makes this run
    /// caller-only (work(0) is still called).
    virtual bool begin_parallel() noexcept { return true; }

    /// Called on every participating thread; index 0 is the thread that called IWorkerPool::run()
    /// and must complete the job by itself if no helper joins. Real-time context.
    virtual void work(unsigned worker_index) noexcept = 0;

protected:
    IWorkerJob() = default;
    virtual ~IWorkerJob() = default;
    IWorkerJob(const IWorkerJob&) = default;
    IWorkerJob& operator=(const IWorkerJob&) = default;
    IWorkerJob(IWorkerJob&&) = default;
    IWorkerJob& operator=(IWorkerJob&&) = default;
};

class IWorkerPool {
public:
    IWorkerPool() = default;
    virtual ~IWorkerPool() = default;
    IWorkerPool(const IWorkerPool&) = delete;
    IWorkerPool& operator=(const IWorkerPool&) = delete;
    IWorkerPool(IWorkerPool&&) = delete;
    IWorkerPool& operator=(IWorkerPool&&) = delete;

    /// Number of helper threads besides the caller.
    [[nodiscard]] virtual unsigned worker_count() const noexcept = 0;

    /// Real-time. Runs job.work(0) on the caller and job.work(i) on at most `max_helpers` helpers
    /// (fewer if the pool has fewer) that wake while the run is open; no other helper is woken or
    /// enters the run. max_helpers == 0 runs the job on the caller alone. Returns when work(0)
    /// returns, without waiting for helpers. Must not be called from two threads at the same time.
    virtual void run(IWorkerJob& job, unsigned max_helpers) noexcept = 0;

    /// Real-time. run(job, worker_count()): every helper may join.
    void run(IWorkerJob& job) noexcept { run(job, worker_count()); }

    /// Real-time safe, any thread. True when no helper is inside (or about to enter) the work() of
    /// any job. When it returns true while no run() is in progress, every job of an earlier run()
    /// may be destroyed: no helper can enter it any more.
    [[nodiscard]] virtual bool helpers_idle() const noexcept = 0;
};

class InlineWorkerPool final : public IWorkerPool {
public:
    [[nodiscard]] unsigned worker_count() const noexcept override { return 0; }
    using IWorkerPool::run;
    void run(IWorkerJob& job, unsigned) noexcept override { job.work(0); }
    [[nodiscard]] bool helpers_idle() const noexcept override { return true; }
};

/// Per-thread hooks of PortableWorkerPool. All run on the helper thread itself.
struct WorkerHooks {
    void (*on_start)(unsigned worker_index, void* user) noexcept = nullptr; ///< before the first job
    void (*on_stop)(unsigned worker_index, void* user) noexcept = nullptr;  ///< before the thread exits
    void* user = nullptr;
    /// After a helper has joined run number `run` (run numbers start at 1 and increase by one per
    /// parallel run) and immediately before it calls work(). The helper counts as inside the run
    /// while the hook executes. Meant for diagnostics and tests (a test can stall a helper here);
    /// real-time context.
    void (*on_join)(unsigned worker_index, std::uint64_t run, void* user) noexcept = nullptr;
};

/// Which helpers run. Every helper has its own wake-up word. A run with max_helpers == K is offered
/// to helpers 1..K, always the lowest indices: run() writes the run into their words and leaves
/// every other helper alone, so helpers above K stay parked and cost nothing, and a plan that
/// uses one helper keeps using the same one (and its warm cache).
///
/// Wake-up cost. The audio thread publishes a run with a few atomic stores per chosen helper and
/// makes a wake-up system call (a futex wake or WakeByAddressSingle) only for a chosen helper that
/// is parked. A helper that has finished a run spins on its word for `spin_iterations` pause
/// instructions (polling with an exponential back-off capped at 64 pauses between polls) before it
/// parks in std::atomic::wait. So:
///   - while the chosen helpers are still spinning when the next run starts (back-to-back blocks,
///     or a spin window longer than the gap between blocks), the audio thread never enters the
///     kernel;
///   - each chosen helper that has parked costs the next run one wake-up call, so a run pays for
///     at most K of them, and a helper is woken once per park (runs that come while it is still
///     waking up do not call again).
/// Helpers that were not needed do not spin. A spinning helper that the latest run did not choose
/// (its index is above that run's K) stops spinning at its next poll and parks, so a plan that
/// needs fewer helpers than are spinning does not keep the rest burning their cores at real-time
/// priority. A helper that was woken from its park only after the run it was chosen for had closed
/// (counted by late_wakeups(): the caller finished the job before the helper got going) parks
/// again at once instead of spinning: coming out of the kernel takes longer than these jobs, and
/// the next run will wake it if it chooses it. A spinning helper that is late keeps spinning (the
/// job was just shorter than one poll interval).
///
/// Choose spin_iterations to cover the callback period to keep the audio thread out of the kernel
/// in steady state, at the price of the chosen helpers spinning on their cores between blocks.
/// notifies() counts the wake-up calls.
class PortableWorkerPool final : public IWorkerPool {
public:
    /// Not real-time. Starts `workers` helper threads with indices 1..workers. `grace_spins` bounds
    /// how long (in pause instructions, no kernel call) run() lets a helper that is still leaving
    /// the previous run finish before it gives up and runs the job on the caller alone.
    explicit PortableWorkerPool(unsigned workers, WorkerHooks hooks = {}, unsigned spin_iterations = 20000,
                                unsigned grace_spins = 256);
    /// Not real-time. Stops and joins every helper.
    ~PortableWorkerPool() override;
    PortableWorkerPool(const PortableWorkerPool&) = delete;
    PortableWorkerPool& operator=(const PortableWorkerPool&) = delete;
    PortableWorkerPool(PortableWorkerPool&&) = delete;
    PortableWorkerPool& operator=(PortableWorkerPool&&) = delete;

    [[nodiscard]] unsigned worker_count() const noexcept override { return static_cast<unsigned>(threads_.size()); }
    using IWorkerPool::run;
    void run(IWorkerJob& job, unsigned max_helpers) noexcept override;
    [[nodiscard]] bool helpers_idle() const noexcept override {
        return inside_.load(std::memory_order_seq_cst) == 0;
    }

    /// Statistics (relaxed snapshots).
    [[nodiscard]] std::uint64_t runs() const noexcept { return runs_.load(std::memory_order_relaxed); }
    /// Times a helper entered a job.
    [[nodiscard]] std::uint64_t helper_joins() const noexcept { return joins_.load(std::memory_order_relaxed); }
    /// Times a helper woke up after the run it was woken for had closed.
    [[nodiscard]] std::uint64_t late_wakeups() const noexcept { return late_.load(std::memory_order_relaxed); }
    /// Runs executed on the caller alone because a helper was still inside an earlier run.
    [[nodiscard]] std::uint64_t serial_runs() const noexcept { return serial_.load(std::memory_order_relaxed); }
    /// Wake-up system calls made by run(), one per chosen helper that was parked.
    [[nodiscard]] std::uint64_t notifies() const noexcept { return notifies_.load(std::memory_order_relaxed); }
    /// Helpers offered a run (the sum of min(max_helpers, worker_count()) over parallel runs).
    [[nodiscard]] std::uint64_t helpers_offered() const noexcept {
        return offered_.load(std::memory_order_relaxed);
    }
    /// Helpers currently parked in std::atomic::wait (snapshot).
    [[nodiscard]] unsigned parked() const noexcept { return parked_.load(std::memory_order_seq_cst); }

private:
    /// One per helper, on its own cache line: the audio thread writes it, one helper polls it.
    HP_RT_PADDING_WARNING_PUSH
    struct alignas(rt::kCacheLine) Wake {
        std::atomic<std::uint32_t> word{0};   // changes (by one) every time the helper is chosen
        std::atomic<std::uint64_t> parked{0}; // number of the current park (1, 2, ...), 0 when awake
        std::atomic<std::uint64_t> run{0};    // id of the latest run the helper was chosen for
        std::uint64_t parks = 0;              // helper only: parks so far (64 bits: never wraps)
        std::uint64_t notified = 0;           // audio thread only: the park it last woke
    };
    HP_RT_PADDING_WARNING_POP

    void helper_loop(unsigned index) noexcept;
    [[nodiscard]] std::uint32_t wait_for_wake(Wake& wake, unsigned index, std::uint32_t seen, bool spin,
                                              bool& was_parked) noexcept;
    void wake_all_for_stop() noexcept;

    WorkerHooks hooks_;
    unsigned spin_iterations_;
    unsigned grace_spins_;
    std::uint64_t next_run_ = 0; // audio thread only
    std::unique_ptr<Wake[]> wakes_; // index i - 1 belongs to helper i
    std::vector<std::thread> threads_;
    std::atomic<std::uint64_t> open_run_{0}; // id of the open run, 0 when none is open
    std::atomic<unsigned> width_{0};         // max_helpers of the latest parallel run (initially all)
    std::atomic<IWorkerJob*> job_{nullptr};
    std::atomic<bool> stopping_{false};
    std::atomic<unsigned> inside_{0};
    std::atomic<unsigned> parked_{0};
    std::atomic<std::uint64_t> runs_{0};
    std::atomic<std::uint64_t> joins_{0};
    std::atomic<std::uint64_t> late_{0};
    std::atomic<std::uint64_t> serial_{0};
    std::atomic<std::uint64_t> notifies_{0};
    std::atomic<std::uint64_t> offered_{0};
};

} // namespace hp::engine
