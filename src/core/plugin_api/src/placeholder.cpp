// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/plugin_api/placeholder.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace hp::plugin {

const char* reason_name(PlaceholderReason reason) noexcept {
    switch (reason) {
    case PlaceholderReason::Missing:
        return "missing";
    case PlaceholderReason::LoadFailed:
        return "load-failed";
    case PlaceholderReason::ScanFailed:
        return "scan-failed";
    case PlaceholderReason::Disabled:
        return "disabled";
    case PlaceholderReason::SafeMode:
        return "safe-mode";
    case PlaceholderReason::StateRejected:
        return "state-rejected";
    }
    return "unknown";
}

PlaceholderPlugin::PlaceholderPlugin(PluginReference reference, PlaceholderReason reason, std::string message)
    : reference_(std::move(reference)), reason_(reason), message_(std::move(message)) {
    if (reference_.state.size() > kMaxStateBytes) {
        throw std::length_error("plugin state is larger than kMaxStateBytes");
    }
}

bool PlaceholderPlugin::activate(double sample_rate, std::uint32_t min_frames, std::uint32_t max_frames) {
    if (!(sample_rate > 0.0) || min_frames > max_frames || max_frames == 0) {
        return false;
    }
    active_ = true;
    return true;
}

bool PlaceholderPlugin::start_processing() noexcept {
    if (!active_) {
        return false;
    }
    processing_ = true;
    return true;
}

ProcessStatus PlaceholderPlugin::process(const ProcessContext& context) noexcept {
    for (const AudioBus& bus : context.outputs) {
        for (std::uint32_t c = 0; c < bus.channel_count; ++c) {
            float* channel = bus.channels[c];
            if (channel != nullptr) {
                std::fill(channel, channel + context.frames, 0.0f);
            }
        }
    }
    return ProcessStatus::Sleep;
}

bool PlaceholderPlugin::save_state(std::vector<std::byte>& out) {
    out = reference_.state;
    return true;
}

bool PlaceholderPlugin::load_state(std::span<const std::byte> state) {
    if (state.size() > kMaxStateBytes) {
        return false;
    }
    reference_.state.assign(state.begin(), state.end());
    return true;
}

Instantiation instantiate(const PluginReference& reference, const PluginResolver& resolver) {
    Instantiation result;
    PlaceholderReason reason = PlaceholderReason::Missing;
    std::string error;
    std::unique_ptr<PluginInstance> instance;
    if (resolver) {
        instance = resolver(reference, reason, error);
    } else {
        error = "no plugin resolver";
    }
    if (instance != nullptr) {
        if (reference.state.empty() || instance->load_state(reference.state)) {
            result.instance = std::move(instance);
            return result;
        }
        reason = PlaceholderReason::StateRejected;
        error = "the plugin rejected its saved state";
        instance.reset();
    }
    if (error.empty()) {
        error = reason_name(reason);
    }
    result.placeholder = true;
    result.reason = reason;
    result.message = error;
    result.instance = std::make_unique<PlaceholderPlugin>(reference, reason, std::move(error));
    return result;
}

bool make_reference(PluginInstance& instance, PluginReference& out) {
    if (auto* placeholder = dynamic_cast<PlaceholderPlugin*>(&instance); placeholder != nullptr) {
        out = placeholder->reference();
        return true;
    }
    PluginReference reference;
    reference.format = instance.format();
    reference.descriptor = instance.descriptor();
    reference.layout = instance.audio_layout();
    if (!instance.save_state(reference.state) || reference.state.size() > kMaxStateBytes) {
        return false;
    }
    out = std::move(reference);
    return true;
}

} // namespace hp::plugin
