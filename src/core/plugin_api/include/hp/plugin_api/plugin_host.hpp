// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_plugin_api: the host side of plugin requests.
//
// PluginHost keeps the plugin nodes of one graph and, on every tick() from the main loop, collects
// each plugin's requests (PluginNode::main_thread_tick()) and carries them out:
//
//   callback        the instance runs the plugin's main-thread callback inside main_thread_tick()
//   restart         GraphController::request_restart(): the node leaves the live plan through the
//                   plan swap, is deactivated and activated again (PluginNode::prepare()) on the
//                   main thread and is swapped back; the audio thread never waits
//   process         the node processes every block while it is in the plan, so an active plugin
//                   (whose pending parameter flush then happens in its next process() call) needs
//                   nothing more; an inactive one is activated through a restart
//   latency         the latency is read again and, if it changed, the plan is compiled again with
//                   new delay compensation
//   params rescan   the node's parameter list is read again
//   state dirty     the listener is told, so the project that owns the plugin can mark itself as
//                   having unsaved changes
//
// Main thread only. The host and the controller must be ticked from the same thread that creates
// the plugin instances (the plugins' main thread).

#pragma once

#include "hp/engine/graph_controller.hpp"
#include "hp/engine/node.hpp"
#include "hp/plugin_api/plugin_node.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hp::plugin {

/// Implemented by the owner of the plugins (the project layer) to hear about requests that
/// concern it. Every member runs on the main thread, inside PluginHost::tick().
class IPluginHostListener {
public:
    IPluginHostListener() = default;
    virtual ~IPluginHostListener() = default;
    IPluginHostListener(const IPluginHostListener&) = delete;
    IPluginHostListener& operator=(const IPluginHostListener&) = delete;
    IPluginHostListener(IPluginHostListener&&) = delete;
    IPluginHostListener& operator=(IPluginHostListener&&) = delete;

    /// The plugin's state changed: the document that owns it has unsaved changes.
    virtual void plugin_state_dirty(engine::NodeId id) = 0;
    /// The plugin's parameter list or values changed; PluginNode::params() is up to date.
    virtual void plugin_params_changed(engine::NodeId id) { (void)id; }
    /// The plugin's latency changed and a plan with new compensation was requested.
    virtual void plugin_latency_changed(engine::NodeId id, std::uint32_t samples) {
        (void)id;
        (void)samples;
    }
    /// A restart finished; `active` is false if the plugin failed to activate again.
    virtual void plugin_restarted(engine::NodeId id, bool active) {
        (void)id;
        (void)active;
    }
};

/// Counters of the requests a host has carried out.
struct PluginHostStats {
    std::uint64_t restarts_requested = 0;
    std::uint64_t restarts_completed = 0;
    std::uint64_t process_requests = 0;
    std::uint64_t latency_changes = 0;
    std::uint64_t params_rescans = 0;
    std::uint64_t state_dirty = 0;
};

class PluginHost {
public:
    /// `graph` and `listener` (may be null) must outlive the host.
    explicit PluginHost(engine::GraphController& graph, IPluginHostListener* listener = nullptr) noexcept
        : graph_(graph), listener_(listener) {}

    /// Adds `node` to the graph (GraphController::add_node(), which prepares it) and services its
    /// requests from now on. Returns false if the controller refused it.
    bool add_plugin(engine::NodeId id, std::shared_ptr<PluginNode> node, std::string name);
    /// Removes the plugin from the graph and stops servicing it. Returns false for an unknown id.
    bool remove_plugin(engine::NodeId id);

    /// Main thread, periodically (for example every 10 to 30 ms from the main loop). Services every
    /// plugin's requests, then ticks the controller.
    engine::GraphTick tick();

    [[nodiscard]] const PluginHostStats& stats() const noexcept { return stats_; }
    [[nodiscard]] std::size_t plugin_count() const noexcept { return plugins_.size(); }

private:
    struct Plugin {
        engine::NodeId id = 0;
        std::shared_ptr<PluginNode> node;
        std::uint32_t latency = 0; // as last reported to the listener
    };

    void handle(Plugin& plugin, std::uint32_t requests);
    Plugin* find(engine::NodeId id) noexcept;

    engine::GraphController& graph_;
    IPluginHostListener* listener_;
    std::vector<Plugin> plugins_;
    PluginHostStats stats_;
};

} // namespace hp::plugin
