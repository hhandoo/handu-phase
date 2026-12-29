// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: the graph owner on the main (control) thread.
//
// GraphController keeps the description of the processing graph, prepares its nodes, compiles
// plans and publishes them to an Engine. It also carries out the requests that need a node to be
// out of the live plan, without ever making the audio thread wait:
//
//   restart    request_restart(id) puts a silent stand-in with the same connections and latency in
//              the node's place and publishes that plan. tick() then frees retired plans; once no
//              plan that the audio thread could still be rendering refers to the node, tick()
//              calls Node::prepare() on it (for a plugin: deactivate and activate again) and
//              publishes a plan with the node back in place. The restart therefore takes at least
//              one audio callback after the stand-in plan was published (none if no callback is
//              running), and the main thread never blocks for it. It finishes (tick() reports it
//              and restart_pending() turns false) only once the plan with the node back is
//              published; while that plan fails to compile, the stand-in keeps playing and every
//              tick() tries again.
//   recompile  request_recompile() compiles a new plan on the next tick(), for example after a
//              node's latency changed; latency compensation is computed again from
//              Node::latency_samples().
//
// "Out of the live plan" is tracked exactly: every plan refers to a node through a lease (a
// shared pointer whose last owner is a plan or the controller), so the node is out once its lease
// has expired, whatever other references to the node exist.
//
// Threads: every member is main-thread only, and the controller must be the only publisher to its
// engine. Plans are freed by tick() (Engine::collect()), on the main thread.

#pragma once

#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/engine/node.hpp"
#include "hp/engine/render_plan.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace hp::engine {

/// Processing format the controller prepares its nodes for.
struct GraphFormat {
    double sample_rate = 48000.0;
    std::uint32_t max_block = 4096;
    std::uint32_t channels = 2;
};

/// Result of compiling and publishing a plan.
struct CommitStatus {
    CompileError error = CompileError::None;
    std::string message;

    explicit operator bool() const noexcept { return error == CompileError::None; }
};

/// What one tick() did.
struct GraphTick {
    std::vector<NodeId> restarted; ///< nodes whose restart finished in this tick (prepared again)
    bool published = false;        ///< a new plan was published
    CommitStatus commit;           ///< result of the last compile in this tick, if any
    std::size_t freed_plans = 0;   ///< retired plans freed
};

class GraphController {
public:
    /// Main thread. `engine` must outlive the controller; nothing else may publish to it.
    GraphController(Engine& engine, const GraphFormat& format, const PlanOptions& options = {});
    ~GraphController();
    GraphController(const GraphController&) = delete;
    GraphController& operator=(const GraphController&) = delete;
    GraphController(GraphController&&) = delete;
    GraphController& operator=(GraphController&&) = delete;

    [[nodiscard]] const GraphFormat& format() const noexcept { return format_; }

    // ---- editing; changes reach the audio thread at the next commit() or tick() ----
    // (each edit asks the next tick() for a commit; call commit() to publish a batch at once)

    /// Prepares `node` for the controller's format and adds it. Returns false (and adds nothing)
    /// for a null node or an id that is already used.
    bool add_node(NodeId id, std::shared_ptr<Node> node, std::string name, Domain domain = Domain::Live);
    /// Removes the node and every edge that touches it. Returns false for an unknown id.
    bool remove_node(NodeId id);
    void connect(NodeId from, NodeId to);
    /// Removes the edge from -> to; returns false if there is none.
    bool disconnect(NodeId from, NodeId to);
    void set_output(NodeId id) noexcept {
        output_ = id;
        recompile_ = true;
    }

    /// Compiles the current description and publishes it. On failure nothing is published and
    /// the previous plan keeps playing. Nodes that are being restarted are represented by their
    /// stand-ins; a restarted node that is prepared again and waiting to rejoin is put back, and
    /// its restart finishes (it is reported by the next tick()) only when this plan is published.
    CommitStatus commit();

    // ---- host requests ----

    /// Asks for `id` to be prepared again outside the live plan (see the file comment). A node that
    /// is in no plan yet is prepared at once. Returns false for an unknown id. Several requests
    /// before the restart finishes are one restart.
    bool request_restart(NodeId id);
    /// Asks for a new plan on the next tick(); compensation is computed from the nodes' current
    /// latencies.
    void request_recompile() noexcept { recompile_ = true; }

    /// Main thread, periodically. Frees retired plans and advances pending restarts and
    /// recompiles.
    GraphTick tick();

    [[nodiscard]] bool restart_pending(NodeId id) const noexcept;
    [[nodiscard]] std::size_t restarts_pending() const noexcept;
    [[nodiscard]] std::shared_ptr<Node> node(NodeId id) const noexcept;
    /// Version of the last published plan (0 before the first).
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    /// Restarts finished since construction.
    [[nodiscard]] std::uint64_t restarts_completed() const noexcept { return restarts_completed_; }

private:
    enum class Phase : std::uint8_t {
        Live,      // the node itself is in the description
        Detaching, // a stand-in replaces it; waiting for every plan holding the node to be freed
        Rejoining, // prepared again; the stand-in plays until a plan with the node is published
    };

    struct Entry {
        NodeId id = 0;
        std::shared_ptr<Node> node;
        std::string name;
        Domain domain = Domain::Live;
        Phase phase = Phase::Live;
        std::shared_ptr<Node> lease;   // what plans hold; owned here too while the node is live
        std::weak_ptr<Node> published; // the lease of the last plan that contained the node
        std::shared_ptr<Node> stand_in;
        bool stand_in_published = false; // a plan without the node has been published
    };

    [[nodiscard]] Entry* find(NodeId id) noexcept;
    [[nodiscard]] const Entry* find(NodeId id) const noexcept;
    [[nodiscard]] static bool in_a_plan(const Entry& entry) noexcept;

    Engine& engine_;
    GraphFormat format_;
    PlanOptions options_;
    std::vector<Entry> entries_;
    std::vector<std::pair<NodeId, NodeId>> edges_;
    NodeId output_ = 0;
    std::uint64_t version_ = 0;
    std::uint64_t restarts_completed_ = 0;
    std::vector<NodeId> rejoined_; // restarts finished by commit(), reported by the next tick()
    bool recompile_ = false;
};

} // namespace hp::engine
