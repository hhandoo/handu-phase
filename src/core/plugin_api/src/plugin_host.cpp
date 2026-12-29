// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/plugin_api/plugin_host.hpp"

#include <algorithm>
#include <utility>

namespace hp::plugin {

PluginHost::Plugin* PluginHost::find(engine::NodeId id) noexcept {
    const auto it = std::find_if(plugins_.begin(), plugins_.end(), [id](const Plugin& p) { return p.id == id; });
    return it == plugins_.end() ? nullptr : &*it;
}

bool PluginHost::add_plugin(engine::NodeId id, std::shared_ptr<PluginNode> node, std::string name) {
    if (node == nullptr || find(id) != nullptr) {
        return false;
    }
    if (!graph_.add_node(id, node, std::move(name))) {
        return false;
    }
    const std::uint32_t latency = node->latency_samples();
    plugins_.push_back(Plugin{id, std::move(node), latency});
    return true;
}

bool PluginHost::remove_plugin(engine::NodeId id) {
    const auto it = std::find_if(plugins_.begin(), plugins_.end(), [id](const Plugin& p) { return p.id == id; });
    if (it == plugins_.end()) {
        return false;
    }
    plugins_.erase(it);
    (void)graph_.remove_node(id);
    return true;
}

void PluginHost::handle(Plugin& plugin, std::uint32_t requests) {
    PluginNode& node = *plugin.node;
    const bool restarting = graph_.restart_pending(plugin.id);
    if ((requests & kHostRequestRestart) != 0) {
        ++stats_.restarts_requested;
        (void)graph_.request_restart(plugin.id);
    }
    if ((requests & kHostRequestProcess) != 0) {
        ++stats_.process_requests;
        // An active node is processed every block. An inactive one (its activation failed, or it
        // was deactivated) has to be activated, which needs it out of the live plan.
        if (!node.active() && !restarting && (requests & kHostRequestRestart) == 0) {
            ++stats_.restarts_requested;
            (void)graph_.request_restart(plugin.id);
        }
    }
    if ((requests & kHostRequestLatency) != 0 && node.refresh_latency()) {
        ++stats_.latency_changes;
        plugin.latency = node.latency_samples();
        graph_.request_recompile();
        if (listener_ != nullptr) {
            listener_->plugin_latency_changed(plugin.id, plugin.latency);
        }
    }
    if ((requests & kHostRequestParamsRescan) != 0) {
        ++stats_.params_rescans;
        node.refresh_params();
        if (listener_ != nullptr) {
            listener_->plugin_params_changed(plugin.id);
        }
    }
    if ((requests & kHostRequestStateDirty) != 0) {
        ++stats_.state_dirty;
        if (listener_ != nullptr) {
            listener_->plugin_state_dirty(plugin.id);
        }
    }
}

engine::GraphTick PluginHost::tick() {
    for (Plugin& plugin : plugins_) {
        const std::uint32_t requests = plugin.node->main_thread_tick();
        if (requests != 0) {
            handle(plugin, requests);
        }
    }
    engine::GraphTick result = graph_.tick();
    for (const engine::NodeId id : result.restarted) {
        Plugin* plugin = find(id);
        if (plugin == nullptr) {
            continue;
        }
        ++stats_.restarts_completed;
        // prepare() read the latency and the parameter list again; the controller compiled the
        // plan that brings the node back with the new latency.
        const std::uint32_t latency = plugin->node->latency_samples();
        const bool latency_changed = latency != plugin->latency;
        plugin->latency = latency;
        if (listener_ != nullptr) {
            listener_->plugin_restarted(id, plugin->node->active());
            if (latency_changed) {
                listener_->plugin_latency_changed(id, latency);
            }
        }
        if (latency_changed) {
            ++stats_.latency_changes;
        }
    }
    return result;
}

} // namespace hp::plugin
