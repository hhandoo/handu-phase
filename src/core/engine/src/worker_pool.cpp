// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/worker_pool.hpp"

#include "hp/rt/cpu.hpp"

#include <algorithm>

namespace hp::engine {

// Synchronisation outline. Every operation on the wake records (word, parked, run), open_run_,
// job_, stopping_ and inside_ that takes part in the protocol is sequentially consistent, so they
// all share one total order.
//
//   run(job, K):  k = min(K, helpers); if k == 0: job.work(0) alone, return.
//                 if inside_ != 0 (after a bounded grace spin): job.work(0) alone, return.
//                 job.begin_parallel(); job_ = &job; open_run_ = id; width_ = k;
//                 for helpers 1..k: wake.run = id; ++wake.word;
//                 for helpers 1..k: p = wake.parked;
//                                   if p != 0 and p != wake.notified: notified = p; notify_one();
//                 job.work(0); open_run_ = 0; return            (no waiting for helpers)
//   helper i:     seen = wait until wake.word != seen  (spin with back-off, then park)
//                 a = wake.run; ++inside_; r = open_run_;
//                 if r != 0 and r == a and r != last: last = r; job_->work(i);
//                 --inside_
//
// Only chosen helpers join. A helper enters a run only if open_run_ names the run that its own
// wake record was given (a), so helpers above k never enter, and a helper that wakes late for an
// earlier run does not enter the next one, which may not have chosen it. Since a is read after
// the word change that announced it, and the run id is written before the word, a is at least as
// new as the wake-up being handled.
//
// Once per run. `last` remembers the run the helper entered; the word may change more than once
// before the helper reads a (it then handles the newest run once and finds nothing new when it
// notices the remaining change).
//
// Lifetime. A helper increments inside_ before it reads open_run_. run() starts a parallel run
// only after it saw inside_ == 0, so at that moment no helper is inside any earlier run, and a
// helper that increments inside_ later reads either 0 or a run other than its own (and touches
// nothing) or its own run. A helper that is inside a run keeps inside_ above zero until it has
// left that job, which is why run() does not let helpers into a later run (a later run's
// begin_parallel() would reset state that the helper may still read) and why helpers_idle() tells
// the owner of a job when the job may be destroyed. job_ cannot change while a helper is inside,
// for the same reason.
//
// Parking. A helper publishes a new park number in `parked` before it re-reads its word and
// waits; run() changes the word before it reads `parked`. In the total order either run() sees
// the park (and notifies, which wakes a wait that observed the old value) or the helper's re-read
// sees the new word and it does not wait. Either way no wake-up is lost, and run() makes a
// wake-up call only for a chosen helper that is or is about to be parked. Each word has one
// waiter, so notify_one() suffices. One call per park is enough: once notified after a word
// change, the waiter returns and re-reads the word, so it sees every later change as well; a run
// that comes while the helper is still waking up (same park number) skips the call.
//
// Spin cut-off. While it spins, a helper also reads width_ (relaxed: it only decides how soon the
// helper parks, never whether a run is seen) and parks at once when the latest run did not choose
// it. A helper that came out of a park late (its run had closed) skips the next spin altogether.
// Either way a later run that chooses it finds it parked and wakes it.

namespace {

constexpr unsigned kMaxPauseBatch = 64;

static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
              "PortableWorkerPool needs lock-free 64-bit atomics on the real-time path");

} // namespace

PortableWorkerPool::PortableWorkerPool(unsigned workers, WorkerHooks hooks, unsigned spin_iterations,
                                       unsigned grace_spins)
    : hooks_(hooks), spin_iterations_(spin_iterations), grace_spins_(grace_spins),
      wakes_(std::make_unique<Wake[]>(workers)), width_(workers) {
    threads_.reserve(workers);
    try {
        for (unsigned i = 0; i < workers; ++i) {
            threads_.emplace_back([this, i] { helper_loop(i + 1); });
        }
    } catch (...) {
        wake_all_for_stop();
        for (std::thread& t : threads_) {
            t.join();
        }
        throw;
    }
}

PortableWorkerPool::~PortableWorkerPool() {
    wake_all_for_stop();
    for (std::thread& t : threads_) {
        t.join();
    }
}

void PortableWorkerPool::wake_all_for_stop() noexcept {
    stopping_.store(true, std::memory_order_seq_cst);
    // Every wake record of a started thread is changed; records of threads that were never
    // started are harmless to touch (the array has one per requested helper).
    for (std::size_t i = 0; i < threads_.size(); ++i) {
        wakes_[i].word.fetch_add(1, std::memory_order_seq_cst);
        wakes_[i].word.notify_one();
    }
}

void PortableWorkerPool::run(IWorkerJob& job, unsigned max_helpers) noexcept {
    runs_.fetch_add(1, std::memory_order_relaxed);
    const auto count = static_cast<unsigned>(threads_.size());
    const unsigned k = std::min(max_helpers, count);
    if (k == 0) {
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
    const std::uint64_t id = ++next_run_; // 64 bits: never wraps in practice, never 0
    offered_.fetch_add(k, std::memory_order_relaxed);
    job_.store(&job, std::memory_order_seq_cst);
    open_run_.store(id, std::memory_order_seq_cst);
    width_.store(k, std::memory_order_seq_cst);
    for (unsigned i = 0; i < k; ++i) {
        Wake& wake = wakes_[i];
        wake.run.store(id, std::memory_order_seq_cst);
        wake.word.fetch_add(1, std::memory_order_seq_cst);
    }
    // All chosen helpers are announced before the first (comparatively slow) system call, so the
    // spinning ones start at once. At most k calls, and none for a helper that is spinning.
    for (unsigned i = 0; i < k; ++i) {
        Wake& wake = wakes_[i];
        const std::uint64_t park = wake.parked.load(std::memory_order_seq_cst);
        if (park != 0 && park != wake.notified) {
            wake.notified = park;
            notifies_.fetch_add(1, std::memory_order_relaxed);
            wake.word.notify_one();
        }
    }
    job.work(0);
    open_run_.store(0, std::memory_order_seq_cst);
}

std::uint32_t PortableWorkerPool::wait_for_wake(Wake& wake, unsigned index, std::uint32_t seen, bool spin,
                                                bool& was_parked) noexcept {
    was_parked = false;
    // Spin with an exponential back-off between polls, bounded by spin_iterations_ pauses, and cut
    // short when the latest run did not choose this helper.
    unsigned budget = spin ? spin_iterations_ : 0;
    unsigned batch = 1;
    while (budget > 0) {
        const std::uint32_t g = wake.word.load(std::memory_order_seq_cst);
        if (g != seen) {
            return g;
        }
        if (index > width_.load(std::memory_order_relaxed)) {
            break;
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
    was_parked = true;
    for (;;) {
        wake.parked.store(++wake.parks, std::memory_order_seq_cst);
        parked_.fetch_add(1, std::memory_order_seq_cst);
        std::uint32_t g = wake.word.load(std::memory_order_seq_cst);
        if (g == seen) {
            wake.word.wait(seen, std::memory_order_seq_cst);
            g = wake.word.load(std::memory_order_seq_cst);
        }
        parked_.fetch_sub(1, std::memory_order_seq_cst);
        wake.parked.store(0, std::memory_order_seq_cst);
        if (g != seen) {
            return g;
        }
    }
}

void PortableWorkerPool::helper_loop(unsigned index) noexcept {
    if (hooks_.on_start != nullptr) {
        hooks_.on_start(index, hooks_.user);
    }
    Wake& wake = wakes_[index - 1];
    // Start from the value the constructor left (no run() has happened before construction ends),
    // not from a load here: a run() that starts before this thread gets going must not be missed.
    std::uint32_t seen = 0;
    std::uint64_t last = 0; // id of the last run this helper entered
    bool spin = true;       // false after a late wake-up from a park
    for (;;) {
        bool was_parked = false;
        seen = wait_for_wake(wake, index, seen, spin, was_parked);
        if (stopping_.load(std::memory_order_seq_cst)) {
            break;
        }
        const std::uint64_t assigned = wake.run.load(std::memory_order_seq_cst);
        inside_.fetch_add(1, std::memory_order_seq_cst);
        const std::uint64_t open = open_run_.load(std::memory_order_seq_cst);
        spin = true;
        if (open != 0 && open == assigned && open != last) {
            IWorkerJob* job = job_.load(std::memory_order_seq_cst);
            last = open;
            joins_.fetch_add(1, std::memory_order_relaxed);
            if (hooks_.on_join != nullptr) {
                hooks_.on_join(index, open, hooks_.user);
            }
            job->work(index);
        } else if (open != assigned) {
            late_.fetch_add(1, std::memory_order_relaxed);
            spin = !was_parked;
        }
        inside_.fetch_sub(1, std::memory_order_seq_cst);
    }
    if (hooks_.on_stop != nullptr) {
        hooks_.on_stop(index, hooks_.user);
    }
}

} // namespace hp::engine
