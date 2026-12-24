// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/worker_pool.hpp"

#include "hp/rt/cpu.hpp"

namespace hp::engine {

// Synchronisation outline. Every operation on generation_, open_run_, job_, stopping_, inside_
// and parked_ that takes part in the protocol is sequentially consistent, so they all share one
// total order.
//
//   run():   if inside_ != 0 (after a bounded grace spin): job.work(0) alone, return.
//            job.begin_parallel(); job_ = &job; open_run_ = id; generation_ = id;
//            if parked_ != 0: generation_.notify_all();
//            job.work(0); open_run_ = 0; return            (no waiting for helpers)
//   helper:  g = wait until generation_ != seen  (spin with back-off, then park)
//            ++inside_; r = open_run_;
//            if r != 0 and r != last: last = r; job_->work(i);
//            --inside_; seen = (joined ? r : g)
//
// Once per run. A helper enters a run only if open_run_ names it and it has not entered that run
// before (`last`), so a helper that read a stale generation and then found the next run open
// enters that run once and does not enter it again when it notices the newer generation.
//
// Lifetime. A helper increments inside_ before it reads open_run_. run() starts a parallel run
// only after it saw inside_ == 0, so at that moment no helper is inside any earlier run, and a
// helper that increments inside_ later reads either 0 (and touches nothing) or the new run. A
// helper that is inside a run keeps inside_ above zero until it has left that job, which is why
// run() does not let helpers into a later run (a later run's begin_parallel() would reset state
// that the helper may still read) and why helpers_idle() tells the owner of a job when the job
// may be destroyed. job_ cannot change while a helper is inside, for the same reason.
//
// Parking. A helper announces itself in parked_ before it re-reads generation_ and waits; run()
// stores generation_ before it reads parked_. In the total order either run() sees the helper
// parked (and notifies, which wakes a wait that observed the old value) or the helper's re-read
// sees the new generation and it does not wait. Either way no wake-up is lost, and run() calls
// notify_all() only when a helper is or is about to be parked.

namespace {

constexpr unsigned kMaxPauseBatch = 64;

} // namespace

PortableWorkerPool::PortableWorkerPool(unsigned workers, WorkerHooks hooks, unsigned spin_iterations,
                                       unsigned grace_spins)
    : hooks_(hooks), spin_iterations_(spin_iterations), grace_spins_(grace_spins) {
    threads_.reserve(workers);
    try {
        for (unsigned i = 0; i < workers; ++i) {
            threads_.emplace_back([this, i] { helper_loop(i + 1); });
        }
    } catch (...) {
        stopping_.store(true, std::memory_order_seq_cst);
        generation_.fetch_add(1, std::memory_order_seq_cst);
        generation_.notify_all();
        for (std::thread& t : threads_) {
            t.join();
        }
        throw;
    }
}

PortableWorkerPool::~PortableWorkerPool() {
    stopping_.store(true, std::memory_order_seq_cst);
    generation_.fetch_add(1, std::memory_order_seq_cst);
    generation_.notify_all();
    for (std::thread& t : threads_) {
        t.join();
    }
}

void PortableWorkerPool::run(IWorkerJob& job) noexcept {
    runs_.fetch_add(1, std::memory_order_relaxed);
    if (threads_.empty()) {
        job.work(0);
        return;
    }
    if (!helpers_idle()) {
        // A helper is still leaving an earlier run (normally within a few hundred nanoseconds of
        // that run's completion). Give it a short, bounded chance; never wait for it.
        for (unsigned spins = 0; spins < grace_spins_ && !helpers_idle(); ++spins) {
            rt::cpu_relax();
        }
        if (!helpers_idle()) {
            serial_.fetch_add(1, std::memory_order_relaxed);
            job.work(0);
            return;
        }
    }
    if (!job.begin_parallel()) {
        job.work(0);
        return;
    }
    if (++next_run_ == 0) {
        next_run_ = 1; // 0 means "no run open"
    }
    const std::uint32_t id = next_run_;
    job_.store(&job, std::memory_order_seq_cst);
    open_run_.store(id, std::memory_order_seq_cst);
    generation_.store(id, std::memory_order_seq_cst);
    if (parked_.load(std::memory_order_seq_cst) != 0) {
        // The only kernel call on the audio thread, and only when a helper has parked.
        notifies_.fetch_add(1, std::memory_order_relaxed);
        generation_.notify_all();
    }
    job.work(0);
    open_run_.store(0, std::memory_order_seq_cst);
}

std::uint32_t PortableWorkerPool::wait_for_run(std::uint32_t seen) noexcept {
    // Spin with an exponential back-off between polls, bounded by spin_iterations_ pauses.
    unsigned budget = spin_iterations_;
    unsigned batch = 1;
    while (budget > 0) {
        const std::uint32_t g = generation_.load(std::memory_order_seq_cst);
        if (g != seen) {
            return g;
        }
        const unsigned n = batch < budget ? batch : budget;
        for (unsigned i = 0; i < n; ++i) {
            rt::cpu_relax();
        }
        budget -= n;
        if (batch < kMaxPauseBatch) {
            batch *= 2;
        }
    }
    for (;;) {
        parked_.fetch_add(1, std::memory_order_seq_cst);
        std::uint32_t g = generation_.load(std::memory_order_seq_cst);
        if (g == seen) {
            generation_.wait(seen, std::memory_order_seq_cst);
            g = generation_.load(std::memory_order_seq_cst);
        }
        parked_.fetch_sub(1, std::memory_order_seq_cst);
        if (g != seen) {
            return g;
        }
    }
}

void PortableWorkerPool::helper_loop(unsigned index) noexcept {
    if (hooks_.on_start != nullptr) {
        hooks_.on_start(index, hooks_.user);
    }
    // Start from the value the constructor left (no run() has happened before construction ends),
    // not from a load here: a run() that starts before this thread gets going must not be missed.
    std::uint32_t seen = 0;
    std::uint32_t last = 0; // id of the last run this helper entered
    for (;;) {
        const std::uint32_t g = wait_for_run(seen);
        if (stopping_.load(std::memory_order_seq_cst)) {
            break;
        }
        inside_.fetch_add(1, std::memory_order_seq_cst);
        const std::uint32_t open = open_run_.load(std::memory_order_seq_cst);
        bool joined = false;
        if (open != 0 && open != last) {
            IWorkerJob* job = job_.load(std::memory_order_seq_cst);
            last = open;
            joined = true;
            joins_.fetch_add(1, std::memory_order_relaxed);
            if (hooks_.on_join != nullptr) {
                hooks_.on_join(index, open, hooks_.user);
            }
            job->work(index);
        } else if (open == 0) {
            late_.fetch_add(1, std::memory_order_relaxed);
        }
        inside_.fetch_sub(1, std::memory_order_seq_cst);
        // The run just entered is at least as new as g, so waiting for a change from it cannot
        // miss a later run and does not wake again for the same one.
        seen = joined ? open : g;
    }
    if (hooks_.on_stop != nullptr) {
        hooks_.on_stop(index, hooks_.user);
    }
}

} // namespace hp::engine
