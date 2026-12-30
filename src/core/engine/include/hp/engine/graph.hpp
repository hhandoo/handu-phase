// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: graph description (non-real-time) and the plan compiler.

#pragma once

#include "hp/engine/node.hpp"
#include "hp/engine/render_plan.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace hp::engine {

/// Largest block size a plan accepts.
inline constexpr std::uint32_t kMaxBlockLimit = 1u << 16;
/// Largest node count a plan accepts.
inline constexpr std::uint32_t kMaxNodes = 1u << 20;
/// Largest node count for which compile_plan() computes RenderPlan::parallelism() exactly; larger
/// graphs get a lower bound (see RenderPlan::parallelism()).
inline constexpr std::uint32_t kExactParallelismNodes = 1024;

/// Mutable description of a processing graph, edited off the real-time thread.
struct GraphDesc {
    struct Entry {
        NodeId id = 0;
        std::shared_ptr<Node> node;
        std::string name;
        Domain domain = Domain::Live;
    };

    std::uint32_t channels = 2;
    std::uint32_t max_block = 4096;
    NodeId output = 0; ///< node whose output is the plan's output
    std::uint64_t version = 0;
    std::vector<Entry> nodes;
    std::vector<std::pair<NodeId, NodeId>> edges; ///< (from, to): from's output is summed into to's input

    void add_node(NodeId id, std::shared_ptr<Node> node, std::string name, Domain domain = Domain::Live) {
        nodes.push_back(Entry{id, std::move(node), std::move(name), domain});
    }
    void connect(NodeId from, NodeId to) { edges.emplace_back(from, to); }
};

enum class CompileError : std::uint8_t {
    None = 0,
    InvalidFormat,  ///< channel count or block size out of range
    Empty,          ///< no nodes
    TooManyNodes,
    DuplicateNode,
    MissingProcessor,
    SharedProcessor, ///< one Node object is used by two entries (it would run on two threads)
    UnknownOutput,
    UnknownEndpoint, ///< an edge names a node that does not exist
    DuplicateEdge,
    Cycle,
    LatencyTooLarge, ///< compensation would exceed PlanOptions::max_compensation_samples
};

struct CompileResult {
    std::unique_ptr<RenderPlan> plan; ///< null on error
    CompileError error = CompileError::None;
    std::string message;       ///< human-readable; names the nodes involved
    std::vector<NodeId> cycle; ///< for CompileError::Cycle: the node ids of one cycle, in edge order

    explicit operator bool() const noexcept { return plan != nullptr; }
};

/// Not real-time. Validates the description, orders the nodes topologically (ties broken by
/// smallest NodeId), fixes the summation order of every node's inputs (ascending source NodeId),
/// computes latency compensation from Node::latency_samples() and the plan's parallelism, and
/// preallocates every buffer, queue and delay line the plan needs. Does not call
/// Node::prepare(). Throws std::bad_alloc if memory runs out; every other problem is reported in
/// the result.
[[nodiscard]] CompileResult compile_plan(const GraphDesc& graph, const PlanOptions& options = {});

} // namespace hp::engine
