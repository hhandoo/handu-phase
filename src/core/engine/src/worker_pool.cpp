// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/worker_pool.hpp"

#include "hp/rt/cpu.hpp"

namespace hp::engine {

// Synchronisation outline (all operations on generation_, job_, open_, stopping_ and inside_ are
// sequentially consistent):
//   run():    job_ = job; open_ = true; ++generation_ and wake helpers; job.work(0);
//             open_ = false; spin until inside_ == 0.
//   helper:   wait for generation_ to change; ++inside_; if open_ then job_->work(i); --inside_.
// A helper increments inside_ before it reads open_. If it saw open_ == true, run() has not yet
// finished its final spin (open_ is cleared before that spin starts), so run() waits for the
// helper to leave. If it saw open_ == false it does nothing. Either way no helper is inside a job
// after run() returns, and a helper only ever enters the job of a run() that is still waiting.

PortableWorkerPool::PortableWorkerPool(unsigned workers, WorkerHooks hooks, unsigned spin_iterations)
    : hooks_(hooks), spin_iterations_(spin_iterations) {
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
    job_.store(&job, std::memory_order_seq_cst);
    open_.store(true, std::memory_order_seq_cst);
    generation_.fetch_add(1, std::memory_order_seq_cst);
    generation_.notify_all();
    job.work(0);
    open_.store(false, std::memory_order_seq_cst);
    while (inside_.load(std::memory_order_seq_cst) != 0) {
        rt::cpu_relax();
    }
}

void PortableWorkerPool::helper_loop(unsigned index) noexcept {
    if (hooks_.on_start != nullptr) {
        hooks_.on_start(index, hooks_.user);
    }
    // Start from the value the constructor left (no run() has happened before construction ends),
    // not from a load here: a run() that starts before this thread gets going must not be missed.
    std::uint32_t seen = 0;
    for (;;) {
        for (unsigned spins = 0; spins < spin_iterations_; ++spins) {
            if (generation_.load(std::memory_order_acquire) != seen) {
                break;
            }
            rt::cpu_relax();
        }
        generation_.wait(seen, std::memory_order_acquire);
        if (stopping_.load(std::memory_order_seq_cst)) {
            break;
        }
        inside_.fetch_add(1, std::memory_order_seq_cst);
        const std::uint32_t current = generation_.load(std::memory_order_seq_cst);
        if (open_.load(std::memory_order_seq_cst)) {
            IWorkerJob* job = job_.load(std::memory_order_seq_cst);
            joins_.fetch_add(1, std::memory_order_relaxed);
            job->work(index);
        } else {
            late_.fetch_add(1, std::memory_order_relaxed);
        }
        inside_.fetch_sub(1, std::memory_order_seq_cst);
        seen = current;
    }
    if (hooks_.on_stop != nullptr) {
        hooks_.on_stop(index, hooks_.user);
    }
}

} // namespace hp::engine
