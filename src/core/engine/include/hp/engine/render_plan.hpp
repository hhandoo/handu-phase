// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: compiled, immutable render plan.
//
// A plan is built off the real-time thread by compile_plan() (graph.hpp), published to the audio
// thread with an atomic pointer swap (Engine) and never changed afterwards, apart from per-block
// scratch state: dependency counters, sample buffers and latency-compensation delay lines.
//
// Parallelism. The compiler records how many nodes can usefully run at once (parallelism()). A
// plan whose parallelism is 1 (a chain, or a single node) always renders serially on the calling
// thread and never calls the worker pool; a wider plan asks the pool for at most
// parallelism() - 1 helpers, so a block wakes only helpers that can find work. The caller may
// lower that per block (execute() with max_helpers; the Engine's cost gate, parallel_gate.hpp,
// asks for none on a cheap block).
//
// Cost. Given a clock, execute() measures the block's serial-equivalent cost (last_block_cost()):
// the whole block when it runs serially, the sum of the per-node times when it runs in parallel.
//
// Scheduling. Every node has a counter of unfinished inputs. At the start of a block the counters
// are reset and the nodes without inputs are queued. Any participating thread pops a ready node,
// sums its inputs, runs it, then decrements the counters of the nodes it feeds and queues those
// that reach zero. The calling thread always participates, so a block completes even if no helper
// thread wakes up. The calling thread returns as soon as every node has run; it never waits for
// helpers to leave the block. A helper that is pre-empted while it runs a node still delays the
// block, because that node's output is needed; a helper that is pre-empted anywhere else does not.
// A helper that arrives after the block has finished finds no work and touches only the
// scheduler's atomics: it reads the block context and floating-point state only after it has
// claimed a node, so it never races with the caller preparing a later block.
//
// Determinism. A node's inputs are summed into its input buffer in a fixed order chosen by the
// compiler (ascending source NodeId), on whichever thread runs the node, and each node runs on one
// thread at a time. The output is therefore bit-identical for every worker count and schedule.
// It is also identical for every block size as long as the nodes themselves are block-size
// invariant.
//
// Floating-point environment. Each block runs with flush-to-zero / denormals-are-zero on (unless
// disabled in PlanOptions). After every node the control state is compared with the job state and
// restored if the node changed it; restores are counted.

#pragma once

#include "hp/engine/delay_line.hpp"
#include "hp/engine/node.hpp"
#include "hp/engine/parallel_gate.hpp"
#include "hp/engine/worker_pool.hpp"
#include "hp/rt/fpenv.hpp"
#include "hp/rt/mpsc_queue.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hp::engine {

struct PlanOptions {
    /// Run every block with FTZ/DAZ on.
    bool flush_denormals = true;
    /// Re-establish the job's floating-point control state after each node.
    bool restore_fp_after_node = true;
    /// Largest delay, in samples, that latency compensation may insert on one edge.
    std::uint32_t max_compensation_samples = 1u << 20;
};

class RenderPlan final : private IWorkerJob {
public:
    ~RenderPlan() override;
    RenderPlan(const RenderPlan&) = delete;
    RenderPlan& operator=(const RenderPlan&) = delete;
    RenderPlan(RenderPlan&&) = delete;
    RenderPlan& operator=(RenderPlan&&) = delete;

    [[nodiscard]] std::uint32_t node_count() const noexcept { return static_cast<std::uint32_t>(slots_.size()); }
    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
    [[nodiscard]] std::uint32_t max_block() const noexcept { return max_block_; }
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    [[nodiscard]] NodeId output_node() const noexcept { return slots_[output_slot_].id; }

    /// Most nodes that can be ready or running at the same time: the size of the largest set of
    /// nodes no two of which are connected by a path (a maximum antichain). The threads that can
    /// usefully work on a block, the caller included, number at most this. Exact for plans of up
    /// to kExactParallelismNodes nodes (graph.hpp); for larger plans it is the widest level of the
    /// plan's as-soon-as-possible or as-late-as-possible levelling, a lower bound that is exact
    /// for chains, fan-outs, fan-ins and layered graphs and is 1 only for a chain.
    [[nodiscard]] std::uint32_t parallelism() const noexcept { return parallelism_; }

    /// Real-time. Renders one block of min(ctx.frames, max_block()) frames. A null pool, a pool
    /// without helpers, a plan whose parallelism() is 1, or a run that the pool executes on the
    /// caller alone runs the nodes serially in topological order; only the first three skip the
    /// pool entirely. Otherwise the pool is asked for min(parallelism() - 1, worker_count())
    /// helpers. Never allocates or locks, and never waits for helpers to
    /// leave the block. With helpers, the plan must stay alive until pool->helpers_idle() is true
    /// or the pool is destroyed (Engine guarantees this).
    void execute(const BlockContext& ctx, IWorkerPool* pool) noexcept;

    /// Real-time. As execute(ctx, pool), but asks the pool for at most `max_helpers` helpers
    /// (max_helpers == 0 renders serially on the caller without calling the pool) and, if `clock`
    /// is valid, measures the block's serial-equivalent cost into last_block_cost(): the whole
    /// block (two clock reads) when it runs on the caller alone, otherwise the sum of each node's
    /// time on whichever thread ran it (two clock reads per node). The clock is read only by
    /// threads that have claimed a node, like the block context.
    void execute(const BlockContext& ctx, IWorkerPool* pool, unsigned max_helpers, const CostClock& clock) noexcept;

    /// After execute() with a clock: the serial-equivalent cost of the last block, in clock ticks
    /// (0 if it was not measured). Caller thread only.
    [[nodiscard]] std::uint64_t last_block_cost() const noexcept { return last_cost_; }

    /// After execute(): the output node's channel `channel` (frames of the last block), or null if
    /// `channel` is out of range.
    [[nodiscard]] const float* output(std::uint32_t channel) const noexcept;
    /// After execute(): any node's output channel, or null if the node or channel is unknown.
    [[nodiscard]] const float* node_output(NodeId id, std::uint32_t channel) const noexcept;

    /// Latency, in samples, from the plan's sources to the output of the output node.
    [[nodiscard]] std::uint32_t output_latency() const noexcept { return slots_[output_slot_].output_latency; }
    /// Latency from the sources to the output of `id` (0 if unknown).
    [[nodiscard]] std::uint32_t node_latency(NodeId id) const noexcept;
    /// Compensation delay inserted on the edge from -> to, or -1 if there is no such edge.
    [[nodiscard]] std::int64_t edge_delay(NodeId from, NodeId to) const noexcept;

    /// Serial execution order (node ids).
    [[nodiscard]] const std::vector<NodeId>& topological_order() const noexcept { return topo_ids_; }
    /// Order in which the inputs of `id` are summed (node ids). Not real-time.
    [[nodiscard]] std::vector<NodeId> summation_order(NodeId id) const;
    [[nodiscard]] std::string_view node_name(NodeId id) const noexcept;
    [[nodiscard]] Domain node_domain(NodeId id) const noexcept;

    /// Number of times a node left the floating-point control state changed and the plan restored
    /// it.
    [[nodiscard]] std::uint64_t fp_restores() const noexcept { return fp_restores_.load(std::memory_order_relaxed); }

    /// Number of times the ready queue refused a node and the fallback ran it on the thread that
    /// made it ready. The queue is sized so that this cannot happen; a non-zero value is a bug
    /// (debug builds assert).
    [[nodiscard]] std::uint64_t queue_fallbacks() const noexcept {
        return queue_fallbacks_.load(std::memory_order_relaxed);
    }

private:
    friend struct PlanBuilder;
    RenderPlan() = default;

    static constexpr std::uint32_t kNoSlot = 0xFFFF'FFFFu;
    static constexpr std::uint32_t kNoDelay = 0xFFFF'FFFFu;

    struct Input {
        std::uint32_t source = 0;      // slot index
        std::uint32_t delay = kNoDelay; // index into delays_, or kNoDelay
    };

    struct Slot {
        Node* node = nullptr;
        NodeId id = 0;
        Domain domain = Domain::Live;
        std::uint32_t first_input = 0;
        std::uint32_t input_count = 0;
        std::uint32_t first_dependent = 0;
        std::uint32_t dependent_count = 0;
        std::uint32_t output_latency = 0;
        std::array<float*, kMaxChannels> in{};
        std::array<float*, kMaxChannels> out{};
    };

    struct AlignedFree {
        void operator()(float* p) const noexcept;
    };

    bool begin_parallel() noexcept override;
    void work(unsigned worker_index) noexcept override;
    void run_node(std::uint32_t slot_index) noexcept;
    void release_dependents(std::uint32_t slot_index, std::uint32_t& local_head) noexcept;
    void sum_inputs(const Slot& slot) noexcept;
    [[nodiscard]] std::uint32_t slot_of(NodeId id) const noexcept;

    // Immutable after compilation.
    std::vector<std::shared_ptr<Node>> owners_;
    std::vector<std::string> names_;
    std::vector<Slot> slots_;
    std::vector<Input> inputs_;
    std::vector<std::uint32_t> dependents_;
    std::vector<std::uint32_t> topo_;
    std::vector<NodeId> topo_ids_;
    std::vector<std::uint32_t> roots_;
    std::vector<std::pair<NodeId, std::uint32_t>> id_to_slot_; // sorted by id
    std::unique_ptr<float, AlignedFree> storage_;
    std::uint32_t channels_ = 0;
    std::uint32_t max_block_ = 0;
    std::uint32_t output_slot_ = 0;
    std::uint32_t parallelism_ = 1;
    std::uint64_t version_ = 0;
    PlanOptions options_{};

    // Per-block state.
    std::vector<DelayLine> delays_;
    std::unique_ptr<std::atomic<std::uint32_t>[]> pending_;
    std::unique_ptr<rt::MpmcQueue<std::uint32_t>> ready_;
    // Fallback chain links, one per node: a node that the ready queue refused is linked into a
    // list private to the thread that made it ready, and that thread runs it. Each node becomes
    // ready once per block, so its link is written by one thread per block.
    std::unique_ptr<std::uint32_t[]> overflow_next_;
    std::atomic<std::uint32_t> remaining_{0};
    BlockContext ctx_{};
    rt::FpState job_fp_{};
    bool parallel_ = false; // caller thread only: begin_parallel() ran for the current block
    // Cost measurement of the current block. clock_ is written by the caller before the block and
    // read by helpers only after they have claimed a node (as ctx_ is).
    CostClock clock_{};
    std::atomic<std::uint64_t> cost_{0}; // sum of node times of a parallel block
    std::uint64_t last_cost_ = 0;        // caller thread only
    std::atomic<std::uint64_t> fp_restores_{0};
    std::atomic<std::uint64_t> queue_fallbacks_{0};
};

} // namespace hp::engine
