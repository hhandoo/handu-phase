// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/render_plan.hpp"

#include "hp/rt/cpu.hpp"
#include "hp/rtcheck/rtcheck.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <limits>
#include <new>

namespace hp::engine {

void RenderPlan::AlignedFree::operator()(float* p) const noexcept {
    ::operator delete(p, std::align_val_t{rt::kCacheLine});
}

RenderPlan::~RenderPlan() = default;

std::uint32_t RenderPlan::slot_of(NodeId id) const noexcept {
    const auto it = std::lower_bound(id_to_slot_.begin(), id_to_slot_.end(), id,
                                     [](const std::pair<NodeId, std::uint32_t>& entry, NodeId value) {
                                         return entry.first < value;
                                     });
    if (it == id_to_slot_.end() || it->first != id) {
        return kNoSlot;
    }
    return it->second;
}

const float* RenderPlan::output(std::uint32_t channel) const noexcept {
    if (channel >= channels_) {
        return nullptr;
    }
    return slots_[output_slot_].out[channel];
}

const float* RenderPlan::node_output(NodeId id, std::uint32_t channel) const noexcept {
    const std::uint32_t slot = slot_of(id);
    if (slot == kNoSlot || channel >= channels_) {
        return nullptr;
    }
    return slots_[slot].out[channel];
}

std::uint32_t RenderPlan::node_latency(NodeId id) const noexcept {
    const std::uint32_t slot = slot_of(id);
    return slot == kNoSlot ? 0 : slots_[slot].output_latency;
}

std::int64_t RenderPlan::edge_delay(NodeId from, NodeId to) const noexcept {
    const std::uint32_t source = slot_of(from);
    const std::uint32_t target = slot_of(to);
    if (source == kNoSlot || target == kNoSlot) {
        return -1;
    }
    const Slot& t = slots_[target];
    for (std::uint32_t k = 0; k < t.input_count; ++k) {
        const Input& input = inputs_[t.first_input + k];
        if (input.source == source) {
            return input.delay == kNoDelay ? 0 : std::int64_t{delays_[input.delay].delay()};
        }
    }
    return -1;
}

std::vector<NodeId> RenderPlan::summation_order(NodeId id) const {
    std::vector<NodeId> order;
    const std::uint32_t slot = slot_of(id);
    if (slot == kNoSlot) {
        return order;
    }
    const Slot& s = slots_[slot];
    order.reserve(s.input_count);
    for (std::uint32_t k = 0; k < s.input_count; ++k) {
        order.push_back(slots_[inputs_[s.first_input + k].source].id);
    }
    return order;
}

std::string_view RenderPlan::node_name(NodeId id) const noexcept {
    const std::uint32_t slot = slot_of(id);
    return slot == kNoSlot ? std::string_view{} : std::string_view{names_[slot]};
}

Domain RenderPlan::node_domain(NodeId id) const noexcept {
    const std::uint32_t slot = slot_of(id);
    return slot == kNoSlot ? Domain::Live : slots_[slot].domain;
}

void RenderPlan::sum_inputs(const Slot& slot) noexcept {
    const std::uint32_t frames = ctx_.frames;
    const std::size_t bytes = sizeof(float) * frames;
    if (slot.input_count == 0) {
        for (std::uint32_t c = 0; c < channels_; ++c) {
            std::memset(slot.in[c], 0, bytes);
        }
        return;
    }
    // The first input initialises the buffer and the rest are added one at a time in the order the
    // compiler fixed, so the floating-point result never depends on the schedule.
    for (std::uint32_t k = 0; k < slot.input_count; ++k) {
        const Input& input = inputs_[slot.first_input + k];
        const Slot& source = slots_[input.source];
        if (input.delay != kNoDelay) {
            DelayLine& delay = delays_[input.delay];
            if (k == 0) {
                delay.process(source.out.data(), slot.in.data(), frames);
            } else {
                delay.accumulate(source.out.data(), slot.in.data(), frames);
            }
            continue;
        }
        for (std::uint32_t c = 0; c < channels_; ++c) {
            float* destination = slot.in[c];
            const float* addend = source.out[c];
            if (k == 0) {
                std::memcpy(destination, addend, bytes);
            } else {
                for (std::uint32_t f = 0; f < frames; ++f) {
                    destination[f] += addend[f];
                }
            }
        }
    }
}

void RenderPlan::run_node(std::uint32_t slot_index) noexcept {
    const Slot& slot = slots_[slot_index];
    sum_inputs(slot);
    slot.node->process(ctx_, slot.in.data(), slot.out.data(), channels_);
    if (options_.restore_fp_after_node && !rt::fp_control_equal(rt::fp_state_get(), job_fp_)) {
        rt::fp_state_set(job_fp_);
        fp_restores_.fetch_add(1, std::memory_order_relaxed);
    }
}

void RenderPlan::execute(const BlockContext& ctx, IWorkerPool* pool) noexcept {
    execute(ctx, pool, std::numeric_limits<unsigned>::max(), CostClock{});
}

void RenderPlan::execute(const BlockContext& ctx, IWorkerPool* pool, unsigned max_helpers,
                         const CostClock& clock) noexcept {
    const rtcheck::ScopedRealtime realtime;
    last_cost_ = 0;
    ctx_ = ctx;
    ctx_.frames = std::min(ctx.frames, max_block_);
    if (ctx_.frames == 0) {
        return;
    }
    clock_ = clock.now != nullptr ? clock : CostClock{};
    const bool measure = clock_.now != nullptr;

    const rt::FpState saved = rt::fp_state_get();
    job_fp_ = options_.flush_denormals ? rt::fp_with_flush(saved) : saved;
    rt::fp_state_set(job_fp_);

    parallel_ = false;
    const unsigned workers = pool != nullptr ? pool->worker_count() : 0;
    const unsigned helpers = parallelism_ < 2 ? 0u : std::min({parallelism_ - 1, workers, max_helpers});
    const std::uint64_t start = measure ? clock_.now(clock_.context) : 0;
    if (helpers == 0) {
        // A chain (or a single node), a cheap block or no pool: no helper is woken.
        for (const std::uint32_t slot_index : topo_) {
            run_node(slot_index);
        }
    } else {
        // The pool calls begin_parallel() only if helpers may join this block, and then work(0);
        // work(0) runs the nodes serially when begin_parallel() did not run. The caller is one of
        // the parallelism_ threads that can find work, so at most parallelism_ - 1 helpers are
        // asked for.
        pool->run(*this, helpers);
    }
    if (measure) {
        if (parallel_) {
            // Every node added its time before it decremented remaining_, and work(0) returned
            // only after reading remaining_ == 0 with acquire, so every addition is visible.
            last_cost_ = cost_.load(std::memory_order_relaxed);
        } else {
            const std::uint64_t end = clock_.now(clock_.context);
            last_cost_ = end > start ? end - start : 0;
        }
    }
    rt::fp_state_set(saved);
}

bool RenderPlan::begin_parallel() noexcept {
    // No helper is inside this plan's work() now (the pool guarantees it), so the per-block state
    // can be reset. The pool's sequentially consistent run publication makes these relaxed stores
    // visible to every helper that joins.
    const auto count = static_cast<std::uint32_t>(slots_.size());
    for (std::uint32_t i = 0; i < count; ++i) {
        pending_[i].store(slots_[i].input_count, std::memory_order_relaxed);
    }
    remaining_.store(count, std::memory_order_relaxed);
    cost_.store(0, std::memory_order_relaxed);
    for (const std::uint32_t root : roots_) {
        // The queue holds at least node_count() entries, every node is queued at most once per
        // block and every entry of the previous block has been popped, so this cannot fail.
        const bool queued = ready_->try_push(root);
        assert(queued && "ready queue refused a root node");
        if (!queued) {
            // Safe fallback: undo the partial set-up and render this block serially.
            std::uint32_t discarded = 0;
            while (ready_->try_pop(discarded)) {
            }
            remaining_.store(0, std::memory_order_relaxed);
            queue_fallbacks_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }
    parallel_ = true;
    return true;
}

void RenderPlan::release_dependents(std::uint32_t slot_index, std::uint32_t& local_head) noexcept {
    const Slot& slot = slots_[slot_index];
    for (std::uint32_t k = 0; k < slot.dependent_count; ++k) {
        const std::uint32_t dependent = dependents_[slot.first_dependent + k];
        if (pending_[dependent].fetch_sub(1, std::memory_order_acq_rel) != 1) {
            continue;
        }
        // Cannot fail for the same reason as in begin_parallel().
        const bool queued = ready_->try_push(dependent);
        assert(queued && "ready queue refused a node");
        if (!queued) {
            // Safe fallback: all inputs of `dependent` are complete, so this thread may run it.
            // It goes onto a list private to this thread; its counter reached zero here, so no
            // other thread can link it.
            overflow_next_[dependent] = local_head;
            local_head = dependent;
            queue_fallbacks_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void RenderPlan::work(unsigned worker_index) noexcept {
    const rtcheck::ScopedRealtime realtime;
    if (worker_index == 0 && !parallel_) {
        for (const std::uint32_t slot_index : topo_) {
            run_node(slot_index);
        }
        return;
    }
    // A helper adopts the job's floating-point state only after it has claimed a node. The node
    // was queued after ctx_ and job_fp_ were written for this block, and the block cannot finish
    // (so the caller cannot start writing them for the next one) before the node is done, so
    // these reads never race with the caller. A helper that arrives after the block has finished
    // claims nothing and reads neither.
    const bool helper = worker_index != 0;
    bool adopted = !helper;
    rt::FpState saved{};
    std::uint32_t local_head = kNoSlot;
    while (remaining_.load(std::memory_order_acquire) != 0) {
        std::uint32_t slot_index = 0;
        if (local_head != kNoSlot) {
            slot_index = local_head;
            local_head = overflow_next_[slot_index];
        } else if (!ready_->try_pop(slot_index)) {
            rt::cpu_relax();
            continue;
        }
        if (!adopted) {
            saved = rt::fp_state_get();
            rt::fp_state_set(job_fp_);
            adopted = true;
        }
        if (clock_.now != nullptr) {
            const std::uint64_t begin = clock_.now(clock_.context);
            run_node(slot_index);
            const std::uint64_t end = clock_.now(clock_.context);
            cost_.fetch_add(end > begin ? end - begin : 0, std::memory_order_relaxed);
        } else {
            run_node(slot_index);
        }
        release_dependents(slot_index, local_head);
        remaining_.fetch_sub(1, std::memory_order_acq_rel);
    }
    if (helper && adopted) {
        rt::fp_state_set(saved);
    }
}

} // namespace hp::engine
