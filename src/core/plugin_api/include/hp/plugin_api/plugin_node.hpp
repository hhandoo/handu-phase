// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_plugin_api: an audio-graph node that runs a PluginInstance.
//
// The node maps the graph's channels onto the plugin's main ports: the first channels of the
// node's input go to the main input port, the main output port goes to the first channels of the
// node's output, and the rest of the output is silent. Inputs are copied to node-owned buffers
// first, so a plugin that writes to its inputs cannot change the graph's buffers.
//
// Output that contains a non-finite sample, and output of a process call that reports an error,
// is replaced by silence and counted (ADR 0013 rule 5).
//
// Parameter changes from the control thread travel through a bounded single-producer queue and
// reach the plugin as events at offset 0 of the next block.
//
// The plugin's requests (restart, latency, parameter rescan, dirty state) are collected by
// main_thread_tick() and carried out by PluginHost (plugin_host.hpp) with a GraphController.

#pragma once

#include "hp/engine/node.hpp"
#include "hp/plugin_api/events.hpp"
#include "hp/plugin_api/instance.hpp"
#include "hp/rt/spsc_ring.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace hp::plugin {

struct PluginNodeOptions {
    std::size_t param_queue_capacity = 256; ///< pending control-thread parameter changes
    std::size_t input_event_capacity = 1024; ///< events per block
    std::size_t output_event_capacity = 1024;
};

class PluginNode final : public engine::Node {
public:
    /// Not real-time. `instance` must not be null and must not be active.
    explicit PluginNode(std::unique_ptr<PluginInstance> instance, const PluginNodeOptions& options = {});
    /// Not real-time. The node must be in no live plan. Stops and deactivates the instance.
    ~PluginNode() override;
    PluginNode(const PluginNode&) = delete;
    PluginNode& operator=(const PluginNode&) = delete;
    PluginNode(PluginNode&&) = delete;
    PluginNode& operator=(PluginNode&&) = delete;

    /// Not real-time. (Re)activates the plugin for the new format and preallocates the buffers.
    void prepare(double sample_rate, std::uint32_t max_block, std::uint32_t channels) override;
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override { return latency_; }
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override;

    /// Control thread (one producer). Queues a parameter change for the next block; returns false
    /// (and counts it) when the queue is full.
    bool set_param(std::uint32_t id, double value) noexcept;

    /// Main thread, also while the node is in a live plan: lets the instance service the plugin's
    /// requests and returns the kHostRequest* bits the host must act on
    /// (PluginInstance::main_thread_tick()).
    std::uint32_t main_thread_tick() { return instance_->main_thread_tick(); }
    /// Main thread, also while the node is in a live plan. Reads the plugin's latency again;
    /// returns true if latency_samples() changed (the plan must then be compiled again).
    bool refresh_latency();
    /// Main thread, also while the node is in a live plan. Reads the parameter list again.
    void refresh_params();
    /// Main thread. Parameter list as of the last prepare() or refresh_params().
    [[nodiscard]] const std::vector<ParamInfo>& params() const noexcept { return param_infos_; }

    /// Not real-time; the node must be in no live plan.
    [[nodiscard]] PluginInstance& instance() noexcept { return *instance_; }
    [[nodiscard]] const PluginInstance& instance() const noexcept { return *instance_; }
    /// True if prepare() activated the plugin.
    [[nodiscard]] bool active() const noexcept { return instance_->is_active(); }

    /// Counters (relaxed snapshots, any thread).
    [[nodiscard]] std::uint64_t non_finite_blocks() const noexcept { return non_finite_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t error_blocks() const noexcept { return errors_.load(std::memory_order_relaxed); }
    /// Changes refused by set_param() plus changes that did not fit in a block's event list.
    [[nodiscard]] std::uint64_t dropped_param_changes() const noexcept {
        return dropped_params_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint64_t dropped_output_events() const noexcept {
        return dropped_out_events_.load(std::memory_order_relaxed);
    }

private:
    struct ParamChange {
        std::uint32_t id = 0;
        double value = 0.0;
    };

    void release() noexcept;

    std::unique_ptr<PluginInstance> instance_;
    std::unique_ptr<rt::SpscRing<ParamChange>> params_; // held by pointer: the ring is over-aligned
    EventBuffer in_events_;
    EventBuffer out_events_;

    // Buffers sized by prepare().
    std::uint32_t max_block_ = 0;
    std::vector<std::vector<float>> input_storage_;  // one per input channel of every port
    std::vector<std::vector<float>> output_storage_; // one per output channel of every port
    std::vector<float*> input_pointers_;
    std::vector<float*> output_pointers_;
    std::vector<AudioBus> input_buses_;
    std::vector<AudioBus> output_buses_;
    std::uint32_t main_inputs_ = 0;
    std::uint32_t main_outputs_ = 0;
    std::uint32_t latency_ = 0; // main thread only (read by the plan compiler)
    std::int64_t steady_time_ = 0;
    std::vector<ParamInfo> param_infos_; // main thread only

    std::atomic<std::uint64_t> non_finite_{0};
    std::atomic<std::uint64_t> errors_{0};
    std::atomic<std::uint64_t> dropped_params_{0};
    std::atomic<std::uint64_t> dropped_out_events_{0}; // out_events_.dropped(), published per block
};

} // namespace hp::plugin
