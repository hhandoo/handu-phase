// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/graph_controller.hpp"

#include <algorithm>
#include <cstring>

namespace hp::engine {

namespace {

/// Takes a restarting node's place in the plan: silent, with the node's latency so that the
/// compensation of the other paths does not move while the node is away.
class StandIn final : public Node {
public:
    explicit StandIn(std::uint32_t latency) noexcept : latency_(latency) {}
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override { return latency_; }
    void process(const BlockContext& ctx, const float* const*, float* const* out,
                 std::uint32_t channels) noexcept override {
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::memset(out[c], 0, sizeof(float) * ctx.frames);
        }
    }

private:
    std::uint32_t latency_;
};

/// A pointer to `node` whose control block is separate from the node's own: it expires when the
/// last plan (or the controller) lets go of it, whoever else holds the node.
std::shared_ptr<Node> make_lease(const std::shared_ptr<Node>& node) {
    return std::shared_ptr<Node>(node.get(), [keep = node](Node*) noexcept { (void)keep; });
}

} // namespace

GraphController::GraphController(Engine& engine, const GraphFormat& format, const PlanOptions& options)
    : engine_(engine), format_(format), options_(options) {}

GraphController::~GraphController() = default;

GraphController::Entry* GraphController::find(NodeId id) noexcept {
    const auto it = std::find_if(entries_.begin(), entries_.end(), [id](const Entry& e) { return e.id == id; });
    return it == entries_.end() ? nullptr : &*it;
}

const GraphController::Entry* GraphController::find(NodeId id) const noexcept {
    const auto it = std::find_if(entries_.begin(), entries_.end(), [id](const Entry& e) { return e.id == id; });
    return it == entries_.end() ? nullptr : &*it;
}

bool GraphController::in_a_plan(const Entry& entry) noexcept {
    return !entry.published.expired();
}

bool GraphController::add_node(NodeId id, std::shared_ptr<Node> node, std::string name, Domain domain) {
    if (node == nullptr || find(id) != nullptr) {
        return false;
    }
    node->prepare(format_.sample_rate, format_.max_block, format_.channels);
    Entry entry;
    entry.id = id;
    entry.node = std::move(node);
    entry.name = std::move(name);
    entry.domain = domain;
    entries_.push_back(std::move(entry));
    recompile_ = true;
    return true;
}

bool GraphController::remove_node(NodeId id) {
    const auto it = std::find_if(entries_.begin(), entries_.end(), [id](const Entry& e) { return e.id == id; });
    if (it == entries_.end()) {
        return false;
    }
    entries_.erase(it);
    std::erase_if(edges_, [id](const std::pair<NodeId, NodeId>& e) { return e.first == id || e.second == id; });
    std::erase(rejoined_, id);
    recompile_ = true;
    return true;
}

void GraphController::connect(NodeId from, NodeId to) {
    edges_.emplace_back(from, to);
    recompile_ = true;
}

bool GraphController::disconnect(NodeId from, NodeId to) {
    const auto it = std::find(edges_.begin(), edges_.end(), std::pair<NodeId, NodeId>{from, to});
    if (it == edges_.end()) {
        return false;
    }
    edges_.erase(it);
    recompile_ = true;
    return true;
}

CommitStatus GraphController::commit() {
    GraphDesc graph;
    graph.channels = format_.channels;
    graph.max_block = format_.max_block;
    graph.output = output_;
    graph.version = version_ + 1;
    graph.nodes.reserve(entries_.size());
    for (Entry& e : entries_) {
        if (e.phase != Phase::Detaching) {
            if (e.lease == nullptr) {
                e.lease = make_lease(e.node);
            }
            graph.add_node(e.id, e.lease, e.name, e.domain);
        } else {
            graph.add_node(e.id, e.stand_in, e.name, e.domain);
        }
    }
    graph.edges = edges_;

    CompileResult compiled = compile_plan(graph, options_);
    if (!compiled) {
        return CommitStatus{compiled.error, std::move(compiled.message)};
    }
    engine_.publish(std::move(compiled.plan));
    version_ = graph.version;
    for (Entry& e : entries_) {
        if (e.phase == Phase::Detaching) {
            e.stand_in_published = true;
            continue;
        }
        e.published = e.lease;
        if (e.phase == Phase::Rejoining) {
            // The node is back in the plan: its restart is finished.
            e.phase = Phase::Live;
            e.stand_in.reset();
            e.stand_in_published = false;
            rejoined_.push_back(e.id);
            ++restarts_completed_;
        }
    }
    recompile_ = false;
    return {};
}

bool GraphController::request_restart(NodeId id) {
    Entry* e = find(id);
    if (e == nullptr) {
        return false;
    }
    if (e->phase == Phase::Detaching) {
        return true;
    }
    if (e->phase == Phase::Rejoining) {
        // Prepared again but not back in a plan yet (no plan holds it): prepare it once more, as
        // part of the same restart.
        e->node->prepare(format_.sample_rate, format_.max_block, format_.channels);
        return true;
    }
    if (!in_a_plan(*e)) {
        // No plan holds the node (it was never published, or every plan that had it is freed):
        // nothing can be processing it.
        e->lease.reset();
        e->node->prepare(format_.sample_rate, format_.max_block, format_.channels);
        ++restarts_completed_;
        recompile_ = true; // its latency may have changed
        return true;
    }
    e->stand_in = std::make_shared<StandIn>(e->node->latency_samples());
    e->phase = Phase::Detaching;
    e->stand_in_published = false;
    // From now on only plans hold the lease; it expires when the last of them is freed.
    e->lease.reset();
    return true;
}

GraphTick GraphController::tick() {
    GraphTick result;
    result.freed_plans += engine_.collect();

    bool needs_commit = recompile_;
    for (const Entry& e : entries_) {
        if ((e.phase == Phase::Detaching && !e.stand_in_published) || e.phase == Phase::Rejoining) {
            needs_commit = true;
        }
    }
    if (needs_commit) {
        result.commit = commit();
        result.published = static_cast<bool>(result.commit);
        if (!result.commit) {
            recompile_ = false; // reported; retried with the next edit or request, not every tick
        }
        // With no callback running (or one that has already moved on), the old plans can be freed
        // at once, which lets a restart finish in this same tick.
        result.freed_plans += engine_.collect();
    }

    bool swapped = false;
    for (Entry& e : entries_) {
        if (e.phase != Phase::Detaching || !e.stand_in_published || in_a_plan(e)) {
            continue;
        }
        e.node->prepare(format_.sample_rate, format_.max_block, format_.channels);
        // Finished by the commit that puts the node back; the stand-in plays until then.
        e.phase = Phase::Rejoining;
        swapped = true;
    }
    if (swapped) {
        result.commit = commit();
        result.published = result.published || static_cast<bool>(result.commit);
    }
    result.restarted.insert(result.restarted.end(), rejoined_.begin(), rejoined_.end());
    rejoined_.clear();
    return result;
}

bool GraphController::restart_pending(NodeId id) const noexcept {
    const Entry* e = find(id);
    return e != nullptr && e->phase != Phase::Live;
}

std::size_t GraphController::restarts_pending() const noexcept {
    return static_cast<std::size_t>(
        std::count_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.phase != Phase::Live; }));
}

std::shared_ptr<Node> GraphController::node(NodeId id) const noexcept {
    const Entry* e = find(id);
    return e == nullptr ? nullptr : e->node;
}

} // namespace hp::engine
