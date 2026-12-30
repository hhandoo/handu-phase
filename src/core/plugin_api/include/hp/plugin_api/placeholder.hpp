// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_plugin_api: placeholders for plugins that cannot be instantiated (ADR 0004 item 4).
//
// A placeholder stands in for a plugin that is missing, failed to load, was marked as crashing
// or hanging by the scanner, is disabled, or is held back by safe start. It keeps the saved state
// bytes and the audio layout of the plugin it replaces, outputs silence, reports zero latency and
// gives back exactly the bytes it was given when the project is saved. Wrapped in a PluginNode it
// is the placeholder node of the audio graph.

#pragma once

#include "hp/plugin_api/instance.hpp"
#include "hp/plugin_api/types.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace hp::plugin {

/// What a project stores about one plugin instance.
struct PluginReference {
    Format format = Format::Unknown;
    PluginDescriptor descriptor; ///< at least the id; the rest is for display
    AudioLayout layout;
    std::vector<std::byte> state;
};

enum class PlaceholderReason : std::uint8_t {
    Missing = 0,       ///< no installed module provides the plugin id
    LoadFailed = 1,    ///< the module or the instance could not be created
    ScanFailed = 2,    ///< the scanner marked the module as crashing, hanging or broken
    Disabled = 3,      ///< the user disabled the plugin
    SafeMode = 4,      ///< third-party plugins are disabled for this session
    StateRejected = 5, ///< the plugin refused the saved state; the original bytes are kept
};

/// Short lower-case name of a reason ("missing", "load-failed", ...). Never null.
[[nodiscard]] const char* reason_name(PlaceholderReason reason) noexcept;

class PlaceholderPlugin final : public PluginInstance {
public:
    /// Throws std::length_error if the state is larger than kMaxStateBytes.
    PlaceholderPlugin(PluginReference reference, PlaceholderReason reason, std::string message = {});

    [[nodiscard]] Format format() const noexcept override { return reference_.format; }
    [[nodiscard]] const PluginDescriptor& descriptor() const noexcept override { return reference_.descriptor; }
    [[nodiscard]] AudioLayout audio_layout() const override { return reference_.layout; }

    bool activate(double sample_rate, std::uint32_t min_frames, std::uint32_t max_frames) override;
    void deactivate() override { active_ = false; }
    [[nodiscard]] bool is_active() const noexcept override { return active_; }
    bool start_processing() noexcept override;
    void stop_processing() noexcept override { processing_ = false; }
    [[nodiscard]] bool is_processing() const noexcept override { return processing_; }
    void reset() noexcept override {}
    /// Writes silence to every output channel and ignores every event.
    ProcessStatus process(const ProcessContext& context) noexcept override;

    [[nodiscard]] std::uint32_t latency() const override { return 0; }
    [[nodiscard]] std::uint32_t tail() const override { return 0; }

    /// Returns the stored bytes unchanged.
    bool save_state(std::vector<std::byte>& out) override;
    /// Stores `state` verbatim (fails only if it is larger than kMaxStateBytes).
    bool load_state(std::span<const std::byte> state) override;

    [[nodiscard]] std::uint32_t param_count() const override { return 0; }
    [[nodiscard]] std::optional<ParamInfo> param_info(std::uint32_t) const override { return std::nullopt; }
    [[nodiscard]] std::optional<double> param_value(std::uint32_t) const override { return std::nullopt; }

    [[nodiscard]] PlaceholderReason reason() const noexcept { return reason_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }
    [[nodiscard]] const PluginReference& reference() const noexcept { return reference_; }

private:
    PluginReference reference_;
    PlaceholderReason reason_;
    std::string message_;
    bool active_ = false;
    bool processing_ = false;
};

/// Creates a real instance for a reference. Returns null and sets `error` when that is not
/// possible. Must not load the reference's state (instantiate() does that).
using PluginResolver =
    std::function<std::unique_ptr<PluginInstance>(const PluginReference& reference, PlaceholderReason& reason,
                                                  std::string& error)>;

struct Instantiation {
    /// Null only when the reference itself cannot be kept: its state is larger than
    /// kMaxStateBytes (then `reason` is StateRejected and `message` says why).
    std::unique_ptr<PluginInstance> instance;
    bool placeholder = false;
    PlaceholderReason reason = PlaceholderReason::Missing;
    std::string message;
};

/// Main thread. Instantiates `reference` through `resolver` and loads its saved state. Falls back
/// to a placeholder that keeps the reference (state bytes and layout included) when the resolver
/// is empty, fails or throws (LoadFailed), or when the plugin rejects the state. The resolver sets
/// the reason it failed (Missing by default). A reference whose state is over kMaxStateBytes is
/// refused without calling the resolver: the result then has no instance.
[[nodiscard]] Instantiation instantiate(const PluginReference& reference, const PluginResolver& resolver);

/// Main thread. The reference to store for `instance` when the project is saved: for a
/// placeholder, exactly what it was created with; otherwise the plugin's current state and
/// layout. Returns false if the plugin fails to save its state.
bool make_reference(PluginInstance& instance, PluginReference& out);

} // namespace hp::plugin
