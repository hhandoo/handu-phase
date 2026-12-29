// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_plugin_api: the format-neutral plugin instance interface (ADR 0004 item 1).
//
// The interface is modelled on CLAP. Format adapters implement it for plugins loaded from
// modules; the placeholder implements it for plugins that are missing or failed to load; built-in
// processors will implement it directly.
//
// Threads
//   "main"   the thread that created the instance (the host's main or control thread)
//   "audio"  any engine thread that calls process(); one at a time
// Each member says which thread may call it. start_processing(), stop_processing(), reset() and
// process() are real-time: implementations must not allocate, lock, wait or perform I/O.

#pragma once

#include "hp/plugin_api/events.hpp"
#include "hp/plugin_api/types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace hp::plugin {

/// One audio port's buffers for one process call: `channel_count` pointers to `frames` samples.
struct AudioBus {
    float* const* channels = nullptr;
    std::uint32_t channel_count = 0;
};

/// Musical transport state at the start of the block.
struct Transport {
    bool playing = false;
    bool recording = false;
    bool looping = false;
    double tempo_bpm = 120.0;
    double song_position_beats = 0.0;
    double song_position_seconds = 0.0;
    double bar_start_beats = 0.0;
    std::int32_t bar_number = 0;
    std::uint16_t time_signature_numerator = 4;
    std::uint16_t time_signature_denominator = 4;
};

/// Arguments of one process call. Buffers and event lists stay valid for the duration of the call
/// only. Input events are sorted by time.
struct ProcessContext {
    std::uint32_t frames = 0;
    std::int64_t steady_time = -1; ///< running sample counter, -1 when not available
    std::span<const AudioBus> inputs;
    std::span<const AudioBus> outputs;
    std::span<const Event> in_events;
    EventBuffer* out_events = nullptr; ///< may be null: output events are then discarded
    const Transport* transport = nullptr; ///< null when there is no transport (free running)
};

enum class ProcessStatus : std::uint8_t {
    Error = 0,              ///< the output is not valid; the host outputs silence
    Continue = 1,
    ContinueIfNotQuiet = 2,
    Tail = 3,
    Sleep = 4,
};

/// Native window types an editor can attach to.
enum class WindowApi : std::uint8_t {
    Win32 = 0,
    Cocoa = 1,
    X11 = 2,
    Wayland = 3,
};

struct NativeWindow {
    WindowApi api = WindowApi::Win32;
    std::uintptr_t handle = 0; ///< HWND, NSView*, X11 window id or wl_surface*
};

/// Plugin editor. All members run on the main thread.
class IEditor {
public:
    IEditor() = default;
    virtual ~IEditor() = default;
    IEditor(const IEditor&) = delete;
    IEditor& operator=(const IEditor&) = delete;
    IEditor(IEditor&&) = delete;
    IEditor& operator=(IEditor&&) = delete;

    [[nodiscard]] virtual bool supports(WindowApi api, bool floating) const = 0;
    /// Creates the editor, embedded (floating == false, then call attach()) or as its own window.
    virtual bool create(WindowApi api, bool floating) = 0;
    virtual void destroy() = 0;
    virtual bool attach(const NativeWindow& parent) = 0;
    virtual bool set_scale(double scale) = 0;
    [[nodiscard]] virtual bool size(std::uint32_t& width, std::uint32_t& height) const = 0;
    virtual bool set_size(std::uint32_t width, std::uint32_t height) = 0;
    virtual bool show() = 0;
    virtual bool hide() = 0;
};

/// Requests a plugin makes of its host, returned by PluginInstance::main_thread_tick(). The
/// instance cannot carry these out itself because they involve the audio thread or the project.
enum HostRequest : std::uint32_t {
    /// Stop processing, deactivate and activate again (for example after PluginNode::prepare()
    /// once the node is out of the live plan). Reported while the instance is active.
    kHostRequestRestart = 1u << 0,
    /// The plugin wants process() calls (it was asleep, or has work for an idle instance).
    kHostRequestProcess = 1u << 1,
    /// latency() changed; read it again and update delay compensation.
    kHostRequestLatency = 1u << 2,
    /// Parameter information or values changed; read them again.
    kHostRequestParamsRescan = 1u << 3,
    /// The plugin's state changed: the project has unsaved changes.
    kHostRequestStateDirty = 1u << 4,
};

class PluginInstance {
public:
    PluginInstance() = default;
    virtual ~PluginInstance() = default;
    PluginInstance(const PluginInstance&) = delete;
    PluginInstance& operator=(const PluginInstance&) = delete;
    PluginInstance(PluginInstance&&) = delete;
    PluginInstance& operator=(PluginInstance&&) = delete;

    [[nodiscard]] virtual Format format() const noexcept = 0;
    /// Any thread. Stays valid for the lifetime of the instance.
    [[nodiscard]] virtual const PluginDescriptor& descriptor() const noexcept = 0;

    /// Main thread. Audio ports; may change only while the instance is not active.
    [[nodiscard]] virtual AudioLayout audio_layout() const = 0;

    /// Main thread. Prepares for processing at `sample_rate` with blocks of `min_frames` to
    /// `max_frames` frames; allocates what processing needs.
    virtual bool activate(double sample_rate, std::uint32_t min_frames, std::uint32_t max_frames) = 0;
    /// Main thread. The instance must not be processing.
    virtual void deactivate() = 0;
    [[nodiscard]] virtual bool is_active() const noexcept = 0;

    /// Audio thread, real-time, active instance only.
    virtual bool start_processing() noexcept = 0;
    virtual void stop_processing() noexcept = 0;
    [[nodiscard]] virtual bool is_processing() const noexcept = 0;
    /// Audio thread, real-time. Clears voices, delay lines and other internal buffers.
    virtual void reset() noexcept = 0;
    /// Audio thread, real-time, processing instance only.
    virtual ProcessStatus process(const ProcessContext& context) noexcept = 0;

    /// Main thread. Latency in samples (valid while active).
    [[nodiscard]] virtual std::uint32_t latency() const = 0;
    /// Main thread. Tail length in samples; UINT32_MAX means infinite.
    [[nodiscard]] virtual std::uint32_t tail() const = 0;

    /// Main thread. Opaque state; at most kMaxStateBytes.
    virtual bool save_state(std::vector<std::byte>& out) = 0;
    virtual bool load_state(std::span<const std::byte> state) = 0;

    /// Main thread. Parameter metadata and current values.
    [[nodiscard]] virtual std::uint32_t param_count() const = 0;
    [[nodiscard]] virtual std::optional<ParamInfo> param_info(std::uint32_t index) const = 0;
    [[nodiscard]] virtual std::optional<double> param_value(std::uint32_t id) const = 0;

    /// Main thread. Lets the instance handle requests the plugin made from any thread (for example
    /// a main-thread callback) and returns, once each, the kHostRequest* bits of the requests only
    /// the host can carry out. A bit is cleared when it is returned, so the caller must act on
    /// every bit it gets or keep it until it can. Meant to be called periodically by the host's
    /// main loop; no host loop in this tree calls it yet (only the tests do), so until one does,
    /// the requests are reported but not carried out.
    virtual std::uint32_t main_thread_tick() { return 0; }

    /// Main thread. Null when the plugin has no editor.
    [[nodiscard]] virtual IEditor* editor() noexcept { return nullptr; }
};

} // namespace hp::plugin
