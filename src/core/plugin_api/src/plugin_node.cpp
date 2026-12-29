// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/plugin_api/plugin_node.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <utility>

namespace hp::plugin {

PluginNode::PluginNode(std::unique_ptr<PluginInstance> instance, const PluginNodeOptions& options)
    : instance_(std::move(instance)),
      params_(std::make_unique<rt::SpscRing<ParamChange>>(std::max<std::size_t>(options.param_queue_capacity, 1))),
      in_events_(std::max<std::size_t>(options.input_event_capacity, 1)),
      out_events_(std::max<std::size_t>(options.output_event_capacity, 1)) {
    if (instance_ == nullptr) {
        throw std::invalid_argument("PluginNode: instance is null");
    }
    if (instance_->is_active()) {
        throw std::invalid_argument("PluginNode: instance is already active");
    }
}

PluginNode::~PluginNode() {
    release();
}

void PluginNode::release() noexcept {
    // The node is in no live plan, so this thread may act as the audio thread for the stop.
    if (instance_->is_processing()) {
        instance_->stop_processing();
    }
    if (instance_->is_active()) {
        instance_->deactivate();
    }
}

void PluginNode::prepare(double sample_rate, std::uint32_t max_block, std::uint32_t channels) {
    (void)channels;
    release();

    const AudioLayout layout = instance_->audio_layout();
    const auto port_channels = [](const std::vector<std::uint32_t>& ports) {
        std::uint32_t total = 0;
        for (const std::uint32_t c : ports) {
            total += std::min(c, kMaxPortChannels);
        }
        return total;
    };
    const std::size_t input_ports = std::min<std::size_t>(layout.inputs.size(), kMaxPorts);
    const std::size_t output_ports = std::min<std::size_t>(layout.outputs.size(), kMaxPorts);
    const std::uint32_t input_channels = port_channels(layout.inputs);
    const std::uint32_t output_channels = port_channels(layout.outputs);

    max_block_ = max_block;
    input_storage_.assign(input_channels, std::vector<float>(max_block, 0.0f));
    output_storage_.assign(output_channels, std::vector<float>(max_block, 0.0f));
    input_pointers_.resize(input_channels);
    output_pointers_.resize(output_channels);
    for (std::uint32_t c = 0; c < input_channels; ++c) {
        input_pointers_[c] = input_storage_[c].data();
    }
    for (std::uint32_t c = 0; c < output_channels; ++c) {
        output_pointers_[c] = output_storage_[c].data();
    }
    input_buses_.clear();
    output_buses_.clear();
    std::uint32_t offset = 0;
    for (std::size_t p = 0; p < input_ports; ++p) {
        const std::uint32_t count = std::min(layout.inputs[p], kMaxPortChannels);
        input_buses_.push_back(AudioBus{input_pointers_.data() + offset, count});
        offset += count;
    }
    offset = 0;
    for (std::size_t p = 0; p < output_ports; ++p) {
        const std::uint32_t count = std::min(layout.outputs[p], kMaxPortChannels);
        output_buses_.push_back(AudioBus{output_pointers_.data() + offset, count});
        offset += count;
    }
    main_inputs_ = input_buses_.empty() ? 0 : input_buses_.front().channel_count;
    main_outputs_ = output_buses_.empty() ? 0 : output_buses_.front().channel_count;

    latency_ = 0;
    if (instance_->activate(sample_rate, 1, max_block)) {
        latency_ = instance_->latency();
    }
    steady_time_ = 0;
    refresh_params();
}

bool PluginNode::refresh_latency() {
    const std::uint32_t latency = instance_->is_active() ? instance_->latency() : 0;
    if (latency == latency_) {
        return false;
    }
    latency_ = latency;
    return true;
}

void PluginNode::refresh_params() {
    const std::uint32_t count = std::min(instance_->param_count(), kMaxParams);
    std::vector<ParamInfo> infos;
    infos.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (std::optional<ParamInfo> info = instance_->param_info(i)) {
            infos.push_back(std::move(*info));
        }
    }
    param_infos_ = std::move(infos);
}

bool PluginNode::set_param(std::uint32_t id, double value) noexcept {
    if (params_->try_push(ParamChange{id, value})) {
        return true;
    }
    dropped_params_.fetch_add(1, std::memory_order_relaxed);
    return false;
}

void PluginNode::process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                         std::uint32_t channels) noexcept {
    const std::uint32_t frames = std::min(ctx.frames, max_block_);
    const auto silence = [&] {
        for (std::uint32_t c = 0; c < channels; ++c) {
            std::fill(out[c], out[c] + ctx.frames, 0.0f);
        }
    };
    if (frames != ctx.frames || !instance_->is_active()) {
        silence();
        return;
    }
    if (!instance_->is_processing() && !instance_->start_processing()) {
        silence();
        return;
    }

    // Inputs: the node's channels go to the main input port; everything else is silent.
    std::size_t channel_index = 0;
    for (std::size_t p = 0; p < input_buses_.size(); ++p) {
        for (std::uint32_t c = 0; c < input_buses_[p].channel_count; ++c, ++channel_index) {
            float* dest = input_pointers_[channel_index];
            if (p == 0 && c < channels) {
                std::copy(in[c], in[c] + frames, dest);
            } else {
                std::fill(dest, dest + frames, 0.0f);
            }
        }
    }

    in_events_.clear();
    ParamChange change;
    while (params_->try_pop(change)) {
        if (!in_events_.push(Event::param(0, change.id, change.value))) {
            dropped_params_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    out_events_.clear();

    ProcessContext context;
    context.frames = frames;
    context.steady_time = steady_time_;
    context.inputs = input_buses_;
    context.outputs = output_buses_;
    context.in_events = in_events_.events();
    context.out_events = &out_events_;
    const ProcessStatus status = instance_->process(context);
    steady_time_ += frames;
    dropped_out_events_.store(out_events_.dropped(), std::memory_order_relaxed);

    if (status == ProcessStatus::Error) {
        errors_.fetch_add(1, std::memory_order_relaxed);
        silence();
        return;
    }

    const std::uint32_t copied = std::min(main_outputs_, channels);
    bool finite = true;
    for (std::uint32_t c = 0; c < copied && finite; ++c) {
        const float* source = output_pointers_[c];
        for (std::uint32_t i = 0; i < frames; ++i) {
            if (!std::isfinite(source[i])) {
                finite = false;
                break;
            }
        }
    }
    if (!finite) {
        non_finite_.fetch_add(1, std::memory_order_relaxed);
        silence();
        return;
    }
    for (std::uint32_t c = 0; c < copied; ++c) {
        std::copy(output_pointers_[c], output_pointers_[c] + frames, out[c]);
    }
    for (std::uint32_t c = copied; c < channels; ++c) {
        std::fill(out[c], out[c] + frames, 0.0f);
    }
}

} // namespace hp::plugin
