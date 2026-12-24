// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: worker-pool interface used by the render-plan scheduler.
//
// The scheduler only needs "run this job on the calling thread and on as many helper threads as
// are available, and return when all of them have left it". Platform layers provide pools with
// real-time thread priorities; core provides two portable ones:
//   InlineWorkerPool    no helper threads (offline render, tests)
//   PortableWorkerPool  std::thread helpers; per-thread start/stop hooks let a platform layer add
//                       priority, naming or scheduling-class changes without re-implementing the
//                       synchronisation.

#pragma once

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace hp::engine {

class IWorkerJob {
public:
    /// Called at the same time on every participating thread; index 0 is the thread that called
    /// IWorkerPool::run(). Must return once the job is complete. Real-time context.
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

    /// Real-time. Runs job.work(0) on the caller and job.work(i) on every helper that wakes in
    /// time. Returns after the caller's work() has returned and no helper is inside work() any
    /// more. A helper that wakes after the job has closed does not enter it. Must not be called
    /// from two threads at the same time.
    virtual void run(IWorkerJob& job) noexcept = 0;
};

class InlineWorkerPool final : public IWorkerPool {
public:
    [[nodiscard]] unsigned worker_count() const noexcept override { return 0; }
    void run(IWorkerJob& job) noexcept override { job.work(0); }
};

/// Per-thread hooks of PortableWorkerPool. Both run on the helper thread itself.
struct WorkerHooks {
    void (*on_start)(unsigned worker_index, void* user) noexcept = nullptr; ///< before the first job
    void (*on_stop)(unsigned worker_index, void* user) noexcept = nullptr;  ///< before the thread exits
    void* user = nullptr;
};

class PortableWorkerPool final : public IWorkerPool {
public:
    /// Not real-time. Starts `workers` helper threads with indices 1..workers. After finishing a
    /// job a helper spins for `spin_iterations` pause instructions before it blocks in
    /// std::atomic::wait, so back-to-back blocks do not pay for a wake-up.
    explicit PortableWorkerPool(unsigned workers, WorkerHooks hooks = {}, unsigned spin_iterations = 20000);
    /// Not real-time. Stops and joins every helper.
    ~PortableWorkerPool() override;
    PortableWorkerPool(const PortableWorkerPool&) = delete;
    PortableWorkerPool& operator=(const PortableWorkerPool&) = delete;
    PortableWorkerPool(PortableWorkerPool&&) = delete;
    PortableWorkerPool& operator=(PortableWorkerPool&&) = delete;

    [[nodiscard]] unsigned worker_count() const noexcept override { return static_cast<unsigned>(threads_.size()); }
    void run(IWorkerJob& job) noexcept override;

    /// Statistics (relaxed snapshots).
    [[nodiscard]] std::uint64_t runs() const noexcept { return runs_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t helper_joins() const noexcept { return joins_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t late_wakeups() const noexcept { return late_.load(std::memory_order_relaxed); }

private:
    void helper_loop(unsigned index) noexcept;

    WorkerHooks hooks_;
    unsigned spin_iterations_;
    std::vector<std::thread> threads_;
    std::atomic<std::uint32_t> generation_{0};
    std::atomic<IWorkerJob*> job_{nullptr};
    std::atomic<bool> open_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<int> inside_{0};
    std::atomic<std::uint64_t> runs_{0};
    std::atomic<std::uint64_t> joins_{0};
    std::atomic<std::uint64_t> late_{0};
};

} // namespace hp::engine
