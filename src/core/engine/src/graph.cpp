// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/graph.hpp"

#include "hp/rt/cpu.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <new>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace hp::engine {

/// Builds RenderPlan objects; a friend of RenderPlan so that the plan's members stay private.
struct PlanBuilder {
    static CompileResult build(const GraphDesc& graph, const PlanOptions& options);
};

namespace {

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

CompileResult failure(CompileError error, std::string message) {
    CompileResult result;
    result.error = error;
    result.message = std::move(message);
    return result;
}

/// "'name' (id 7)", used in every diagnostic so that users can find the node.
std::string describe(const GraphDesc::Entry& entry) {
    return "'" + entry.name + "' (id " + std::to_string(entry.id) + ")";
}

/// out = a * b; returns false (out unchanged) if the product does not fit in std::size_t.
bool checked_multiply(std::size_t a, std::size_t b, std::size_t& out) noexcept {
    if (a != 0 && b > std::numeric_limits<std::size_t>::max() / a) {
        return false;
    }
    out = a * b;
    return true;
}

/// Widest level of the graph when nodes are levelled by their longest path from a source (as
/// soon as possible) or to a sink (as late as possible). Every level is an antichain, so this is
/// a lower bound of the maximum antichain; it is exact for chains, fan-outs, fan-ins, diamonds and
/// other layered graphs, and it is 1 exactly when the graph is a chain. O(nodes + edges).
std::uint32_t widest_level(const std::vector<std::uint32_t>& topo, const std::vector<std::uint32_t>& dependent_begin,
                           const std::vector<std::uint32_t>& dependent_target) {
    const auto n = static_cast<std::uint32_t>(topo.size());
    std::vector<std::uint32_t> level(n, 0);
    std::vector<std::uint32_t> width(n, 0);
    std::uint32_t widest = 0;
    for (const std::uint32_t v : topo) { // longest path from a source
        for (std::uint32_t d = dependent_begin[v]; d < dependent_begin[std::size_t{v} + 1]; ++d) {
            level[dependent_target[d]] = std::max(level[dependent_target[d]], level[v] + 1);
        }
        widest = std::max(widest, ++width[level[v]]);
    }
    std::fill(width.begin(), width.end(), 0);
    for (auto it = topo.rbegin(); it != topo.rend(); ++it) { // longest path to a sink
        const std::uint32_t v = *it;
        std::uint32_t depth = 0;
        for (std::uint32_t d = dependent_begin[v]; d < dependent_begin[std::size_t{v} + 1]; ++d) {
            depth = std::max(depth, level[dependent_target[d]] + 1);
        }
        level[v] = depth; // level[] of the dependents already holds their distance to a sink
        widest = std::max(widest, ++width[depth]);
    }
    return widest;
}

/// Exact maximum antichain (Dilworth: nodes minus a maximum matching in the bipartite graph of
/// the transitive closure, which is the size of a minimum chain cover). Bit sets keep it at
/// O(nodes^3 / 64) time and O(nodes^2 / 8) bytes, which is why it is used for small graphs only.
std::uint32_t max_antichain(const std::vector<std::uint32_t>& topo, const std::vector<std::uint32_t>& dependent_begin,
                            const std::vector<std::uint32_t>& dependent_target) {
    const auto n = static_cast<std::uint32_t>(topo.size());
    const std::size_t words = (std::size_t{n} + 63) / 64;
    std::vector<std::uint64_t> reach(words * n, 0); // reach[v]: nodes reachable from v (not v)
    for (auto it = topo.rbegin(); it != topo.rend(); ++it) {
        const std::uint32_t v = *it;
        std::uint64_t* row = &reach[words * v];
        for (std::uint32_t d = dependent_begin[v]; d < dependent_begin[std::size_t{v} + 1]; ++d) {
            const std::uint32_t t = dependent_target[d];
            const std::uint64_t* from = &reach[words * t];
            for (std::size_t w = 0; w < words; ++w) {
                row[w] |= from[w];
            }
            row[t / 64] |= std::uint64_t{1} << (t % 64);
        }
    }
    // Kuhn's augmenting paths: left copy u -> right copy v for every v reachable from u.
    std::vector<std::uint32_t> match(n, kNone); // right v -> left u
    std::vector<std::uint64_t> visited(words, 0);
    struct Augment {
        const std::vector<std::uint64_t>& reach;
        std::vector<std::uint32_t>& match;
        std::vector<std::uint64_t>& visited;
        std::size_t words;
        bool operator()(std::uint32_t u) { // recursion depth is at most the node count
            const std::uint64_t* row = &reach[words * u];
            for (std::size_t w = 0; w < words; ++w) {
                for (std::uint64_t bits = row[w] & ~visited[w]; bits != 0; bits &= bits - 1) {
                    const auto v = static_cast<std::uint32_t>(w * 64 + static_cast<unsigned>(std::countr_zero(bits)));
                    const std::uint64_t mask = std::uint64_t{1} << (v % 64);
                    if ((visited[w] & mask) != 0) {
                        continue; // visited by a deeper call since `bits` was read
                    }
                    visited[w] |= mask;
                    if (match[v] == kNone || (*this)(match[v])) {
                        match[v] = u;
                        return true;
                    }
                }
            }
            return false;
        }
    } augment{reach, match, visited, words};
    std::uint32_t matched = 0;
    for (std::uint32_t u = 0; u < n; ++u) {
        std::fill(visited.begin(), visited.end(), 0);
        if (augment(u)) {
            ++matched;
        }
    }
    return n - matched;
}

} // namespace

CompileResult PlanBuilder::build(const GraphDesc& graph, const PlanOptions& options) {
    // ---- format ---------------------------------------------------------------------------------
    if (graph.channels == 0 || graph.channels > kMaxChannels) {
        return failure(CompileError::InvalidFormat, "channel count " + std::to_string(graph.channels) +
                                                        " is outside 1.." + std::to_string(kMaxChannels));
    }
    if (graph.max_block == 0 || graph.max_block > kMaxBlockLimit) {
        return failure(CompileError::InvalidFormat, "maximum block size " + std::to_string(graph.max_block) +
                                                        " is outside 1.." + std::to_string(kMaxBlockLimit));
    }
    if (graph.nodes.empty()) {
        return failure(CompileError::Empty, "the graph has no nodes");
    }
    if (graph.nodes.size() > kMaxNodes) {
        return failure(CompileError::TooManyNodes, "the graph has " + std::to_string(graph.nodes.size()) +
                                                       " nodes; the limit is " + std::to_string(kMaxNodes));
    }
    const auto n = static_cast<std::uint32_t>(graph.nodes.size());

    // ---- nodes ----------------------------------------------------------------------------------
    // Slot k holds the node with the k-th smallest id, so slot order equals id order and every
    // tie-break below ("smallest id first") is a comparison of slot indices.
    std::vector<std::uint32_t> entry_of_slot(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        entry_of_slot[i] = i;
    }
    std::sort(entry_of_slot.begin(), entry_of_slot.end(),
              [&](std::uint32_t a, std::uint32_t b) { return graph.nodes[a].id < graph.nodes[b].id; });
    const auto entry = [&](std::uint32_t slot) -> const GraphDesc::Entry& { return graph.nodes[entry_of_slot[slot]]; };

    for (std::uint32_t k = 1; k < n; ++k) {
        if (entry(k).id == entry(k - 1).id) {
            return failure(CompileError::DuplicateNode,
                           "nodes " + describe(entry(k - 1)) + " and " + describe(entry(k)) + " share an id");
        }
    }
    for (std::uint32_t k = 0; k < n; ++k) {
        if (!entry(k).node) {
            return failure(CompileError::MissingProcessor, "node " + describe(entry(k)) + " has no processor");
        }
    }
    {
        std::vector<std::uint32_t> by_pointer(n);
        for (std::uint32_t k = 0; k < n; ++k) {
            by_pointer[k] = k;
        }
        std::sort(by_pointer.begin(), by_pointer.end(), [&](std::uint32_t a, std::uint32_t b) {
            return std::less<const Node*>{}(entry(a).node.get(), entry(b).node.get());
        });
        for (std::uint32_t k = 1; k < n; ++k) {
            if (entry(by_pointer[k]).node == entry(by_pointer[k - 1]).node) {
                const std::uint32_t first = std::min(by_pointer[k - 1], by_pointer[k]);
                const std::uint32_t second = std::max(by_pointer[k - 1], by_pointer[k]);
                return failure(CompileError::SharedProcessor, "nodes " + describe(entry(first)) + " and " +
                                                                  describe(entry(second)) +
                                                                  " use the same processor object");
            }
        }
    }

    std::vector<std::pair<NodeId, std::uint32_t>> id_to_slot(n);
    for (std::uint32_t k = 0; k < n; ++k) {
        id_to_slot[k] = {entry(k).id, k};
    }
    const auto slot_of = [&](NodeId id) -> std::uint32_t {
        const auto it = std::lower_bound(
            id_to_slot.begin(), id_to_slot.end(), id,
            [](const std::pair<NodeId, std::uint32_t>& item, NodeId value) { return item.first < value; });
        return (it == id_to_slot.end() || it->first != id) ? kNone : it->second;
    };

    const std::uint32_t output_slot = slot_of(graph.output);
    if (output_slot == kNone) {
        return failure(CompileError::UnknownOutput,
                       "the output node id " + std::to_string(graph.output) + " is not in the graph");
    }

    // ---- edges ----------------------------------------------------------------------------------
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges; // (target slot, source slot)
    edges.reserve(graph.edges.size());
    for (const auto& [from, to] : graph.edges) {
        const std::uint32_t source = slot_of(from);
        const std::uint32_t target = slot_of(to);
        if (source == kNone || target == kNone) {
            return failure(CompileError::UnknownEndpoint, "the edge " + std::to_string(from) + " -> " +
                                                              std::to_string(to) + " names a node that does not exist");
        }
        if (source == target) {
            CompileResult result = failure(CompileError::Cycle, "cycle: node " + describe(entry(source)) +
                                                                    " feeds itself");
            result.cycle.push_back(entry(source).id);
            return result;
        }
        edges.emplace_back(target, source);
    }
    // Sorting by (target, source) groups every node's inputs together in ascending source id:
    // that is the fixed summation order.
    std::sort(edges.begin(), edges.end());
    for (std::size_t e = 1; e < edges.size(); ++e) {
        if (edges[e] == edges[e - 1]) {
            return failure(CompileError::DuplicateEdge, "the edge " + describe(entry(edges[e].second)) + " -> " +
                                                            describe(entry(edges[e].first)) + " appears twice");
        }
    }

    // Compressed adjacency: inputs (sources per target) and dependents (targets per source).
    std::vector<std::uint32_t> input_begin(std::size_t{n} + 1, 0);
    std::vector<std::uint32_t> input_source(edges.size());
    for (std::size_t e = 0; e < edges.size(); ++e) {
        ++input_begin[std::size_t{edges[e].first} + 1];
        input_source[e] = edges[e].second;
    }
    for (std::uint32_t k = 0; k < n; ++k) {
        input_begin[std::size_t{k} + 1] += input_begin[k];
    }
    std::vector<std::uint32_t> dependent_begin(std::size_t{n} + 1, 0);
    for (const auto& edge : edges) {
        ++dependent_begin[std::size_t{edge.second} + 1];
    }
    for (std::uint32_t k = 0; k < n; ++k) {
        dependent_begin[std::size_t{k} + 1] += dependent_begin[k];
    }
    std::vector<std::uint32_t> dependent_target(edges.size());
    {
        std::vector<std::uint32_t> fill(dependent_begin.begin(), dependent_begin.end() - 1);
        // edges is sorted by target, so each source's dependents come out in ascending order.
        for (const auto& edge : edges) {
            dependent_target[fill[edge.second]++] = edge.first;
        }
    }

    // ---- topological order (Kahn, smallest id first) --------------------------------------------
    std::vector<std::uint32_t> remaining_inputs(n);
    std::priority_queue<std::uint32_t, std::vector<std::uint32_t>, std::greater<>> ready;
    for (std::uint32_t k = 0; k < n; ++k) {
        remaining_inputs[k] = input_begin[std::size_t{k} + 1] - input_begin[k];
        if (remaining_inputs[k] == 0) {
            ready.push(k);
        }
    }
    std::vector<std::uint32_t> topo;
    topo.reserve(n);
    while (!ready.empty()) {
        const std::uint32_t v = ready.top();
        ready.pop();
        topo.push_back(v);
        for (std::uint32_t d = dependent_begin[v]; d < dependent_begin[std::size_t{v} + 1]; ++d) {
            if (--remaining_inputs[dependent_target[d]] == 0) {
                ready.push(dependent_target[d]);
            }
        }
    }

    if (topo.size() != n) {
        // Every node left over still has an unprocessed input from another left-over node, so
        // walking backwards along such inputs must eventually revisit a node: that loop is a cycle.
        std::vector<std::uint32_t> visit_index(n, kNone);
        std::vector<std::uint32_t> walk;
        std::uint32_t v = 0;
        while (remaining_inputs[v] == 0) {
            ++v;
        }
        while (visit_index[v] == kNone) {
            visit_index[v] = static_cast<std::uint32_t>(walk.size());
            walk.push_back(v);
            std::uint32_t next = kNone;
            for (std::uint32_t i = input_begin[v]; i < input_begin[std::size_t{v} + 1]; ++i) {
                if (remaining_inputs[input_source[i]] != 0) {
                    next = input_source[i];
                    break;
                }
            }
            v = next; // never kNone: see above
        }
        // walk[visit_index[v]..] is the cycle against the edge direction; reverse it and start at the
        // smallest id so that the message is stable.
        std::vector<std::uint32_t> cycle(walk.begin() + visit_index[v], walk.end());
        std::reverse(cycle.begin(), cycle.end());
        std::rotate(cycle.begin(), std::min_element(cycle.begin(), cycle.end()), cycle.end());
        std::string message = "cycle: ";
        CompileResult result;
        for (const std::uint32_t slot : cycle) {
            message += describe(entry(slot)) + " -> ";
            result.cycle.push_back(entry(slot).id);
        }
        message += describe(entry(cycle.front()));
        result.error = CompileError::Cycle;
        result.message = std::move(message);
        return result;
    }

    // ---- latency compensation -------------------------------------------------------------------
    // A node's inputs are aligned to the latest-arriving one: the edge from s to v is delayed by
    // input_latency(v) - output_latency(s).
    std::vector<std::uint64_t> output_latency(n, 0);
    std::vector<std::uint64_t> input_latency(n, 0);
    constexpr std::uint64_t kLatencyLimit = std::numeric_limits<std::uint32_t>::max();
    for (const std::uint32_t v : topo) {
        std::uint64_t latest = 0;
        for (std::uint32_t i = input_begin[v]; i < input_begin[std::size_t{v} + 1]; ++i) {
            latest = std::max(latest, output_latency[input_source[i]]);
        }
        input_latency[v] = latest;
        output_latency[v] = latest + std::uint64_t{entry(v).node->latency_samples()};
        if (output_latency[v] > kLatencyLimit) {
            return failure(CompileError::LatencyTooLarge,
                           "the latency up to node " + describe(entry(v)) + " does not fit in 32 bits");
        }
    }
    std::uint32_t delay_count = 0;
    for (std::uint32_t v = 0; v < n; ++v) {
        for (std::uint32_t i = input_begin[v]; i < input_begin[std::size_t{v} + 1]; ++i) {
            const std::uint64_t delay = input_latency[v] - output_latency[input_source[i]];
            if (delay > options.max_compensation_samples) {
                return failure(CompileError::LatencyTooLarge,
                               "the edge " + describe(entry(input_source[i])) + " -> " + describe(entry(v)) +
                                   " needs " + std::to_string(delay) + " samples of compensation; the limit is " +
                                   std::to_string(options.max_compensation_samples));
            }
            if (delay != 0) {
                ++delay_count;
            }
        }
    }

    // ---- allocation -----------------------------------------------------------------------------
    std::unique_ptr<RenderPlan> plan(new RenderPlan());
    plan->channels_ = graph.channels;
    plan->max_block_ = graph.max_block;
    plan->output_slot_ = output_slot;
    plan->version_ = graph.version;
    plan->options_ = options;
    plan->id_to_slot_ = std::move(id_to_slot);

    // Every channel row starts on a cache line so that two threads never write the same line.
    constexpr std::size_t kFloatsPerLine = rt::kCacheLine / sizeof(float);
    const std::size_t stride = (std::size_t{graph.max_block} + kFloatsPerLine - 1) / kFloatsPerLine * kFloatsPerLine;
    std::size_t per_slot = 0;
    std::size_t total = 0;
    std::size_t bytes = 0;
    if (!checked_multiply(stride, std::size_t{graph.channels} * 2, per_slot) ||
        !checked_multiply(per_slot, std::size_t{n}, total) || !checked_multiply(total, sizeof(float), bytes)) {
        throw std::bad_alloc();
    }
    plan->storage_.reset(static_cast<float*>(::operator new(bytes, std::align_val_t{rt::kCacheLine})));
    std::fill_n(plan->storage_.get(), total, 0.0f);

    plan->slots_.resize(n);
    plan->owners_.resize(n);
    plan->names_.resize(n);
    plan->inputs_.reserve(edges.size());
    plan->dependents_.assign(dependent_target.begin(), dependent_target.end());
    plan->delays_.reserve(delay_count);
    for (std::uint32_t k = 0; k < n; ++k) {
        const GraphDesc::Entry& e = entry(k);
        RenderPlan::Slot& slot = plan->slots_[k];
        plan->owners_[k] = e.node;
        plan->names_[k] = e.name;
        slot.node = e.node.get();
        slot.id = e.id;
        slot.domain = e.domain;
        slot.first_input = static_cast<std::uint32_t>(plan->inputs_.size());
        slot.input_count = input_begin[std::size_t{k} + 1] - input_begin[k];
        for (std::uint32_t i = input_begin[k]; i < input_begin[std::size_t{k} + 1]; ++i) {
            RenderPlan::Input input;
            input.source = input_source[i];
            const std::uint64_t delay = input_latency[k] - output_latency[input_source[i]];
            if (delay != 0) {
                input.delay = static_cast<std::uint32_t>(plan->delays_.size());
                plan->delays_.emplace_back(graph.channels, static_cast<std::uint32_t>(delay));
            }
            plan->inputs_.push_back(input);
        }
        slot.first_dependent = dependent_begin[k];
        slot.dependent_count = dependent_begin[std::size_t{k} + 1] - dependent_begin[k];
        slot.output_latency = static_cast<std::uint32_t>(output_latency[k]);
        if (slot.input_count == 0) {
            plan->roots_.push_back(k);
        }
        float* base = plan->storage_.get() + per_slot * k;
        for (std::uint32_t c = 0; c < graph.channels; ++c) {
            slot.in[c] = base + stride * c;
            slot.out[c] = base + stride * (std::size_t{graph.channels} + c);
        }
    }
    plan->parallelism_ = n <= kExactParallelismNodes ? max_antichain(topo, dependent_begin, dependent_target)
                                                      : widest_level(topo, dependent_begin, dependent_target);
    plan->topo_ = std::move(topo);
    plan->topo_ids_.reserve(n);
    for (const std::uint32_t v : plan->topo_) {
        plan->topo_ids_.push_back(plan->slots_[v].id);
    }
    plan->pending_ = std::make_unique<std::atomic<std::uint32_t>[]>(n);
    plan->ready_ = std::make_unique<rt::MpmcQueue<std::uint32_t>>(n);
    plan->overflow_next_ = std::make_unique<std::uint32_t[]>(n);

    CompileResult result;
    result.plan = std::move(plan);
    return result;
}

CompileResult compile_plan(const GraphDesc& graph, const PlanOptions& options) {
    return PlanBuilder::build(graph, options);
}

} // namespace hp::engine
