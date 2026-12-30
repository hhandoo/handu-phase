// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/plugin_clap/clap.hpp"

#include "hp/rt/cpu.hpp"

#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>
#include <utility>

namespace hp::plugin_clap {

namespace {

constexpr char kHostName[] = "handuPHASE";
constexpr char kHostVendor[] = "The handuPHASE contributors";
constexpr char kHostUrl[] = "";
constexpr char kHostVersion[] = "0.0.0";

/// Depth of process() and thread-pool calls on this thread, for the thread-check extension.
thread_local int t_audio_depth = 0;

class AudioScope {
public:
    AudioScope() noexcept { ++t_audio_depth; }
    ~AudioScope() { --t_audio_depth; }
    AudioScope(const AudioScope&) = delete;
    AudioScope& operator=(const AudioScope&) = delete;
    AudioScope(AudioScope&&) = delete;
    AudioScope& operator=(AudioScope&&) = delete;
};

const clap_plugin_factory_t* as_factory(const void* factory) noexcept {
    return static_cast<const clap_plugin_factory_t*>(factory);
}

plugin::PluginDescriptor copy_descriptor(const clap_plugin_descriptor_t& d) {
    plugin::PluginDescriptor out;
    out.id = plugin::bounded_utf8(d.id, plugin::kMaxIdBytes);
    out.name = plugin::bounded_utf8(d.name, plugin::kMaxNameBytes);
    out.vendor = plugin::bounded_utf8(d.vendor, plugin::kMaxVendorBytes);
    out.version = plugin::bounded_utf8(d.version, plugin::kMaxVersionBytes);
    out.description = plugin::bounded_utf8(d.description, plugin::kMaxDescriptionBytes);
    if (d.features != nullptr) {
        for (std::size_t i = 0; i < plugin::kMaxFeatures && d.features[i] != nullptr; ++i) {
            out.features.push_back(plugin::bounded_utf8(d.features[i], plugin::kMaxFeatureBytes));
        }
    }
    return out;
}

plugin::AudioLayout read_layout(const clap_plugin_t* plugin, const clap_plugin_audio_ports_t* ports) {
    plugin::AudioLayout layout;
    if (ports == nullptr || ports->count == nullptr || ports->get == nullptr) {
        return layout;
    }
    for (const bool is_input : {true, false}) {
        std::vector<std::uint32_t>& list = is_input ? layout.inputs : layout.outputs;
        const std::uint32_t count = std::min(ports->count(plugin, is_input), plugin::kMaxPorts);
        for (std::uint32_t i = 0; i < count; ++i) {
            clap_audio_port_info_t info{};
            if (!ports->get(plugin, i, is_input, &info)) {
                break;
            }
            list.push_back(std::min(info.channel_count, plugin::kMaxPortChannels));
        }
    }
    return layout;
}

const char* window_api_name(plugin::WindowApi api) noexcept {
    switch (api) {
    case plugin::WindowApi::Win32:
        return CLAP_WINDOW_API_WIN32;
    case plugin::WindowApi::Cocoa:
        return CLAP_WINDOW_API_COCOA;
    case plugin::WindowApi::X11:
        return CLAP_WINDOW_API_X11;
    case plugin::WindowApi::Wayland:
        return CLAP_WINDOW_API_WAYLAND;
    }
    return CLAP_WINDOW_API_WIN32;
}

// ---- host used while describing a module --------------------------------------------------------

const void* CLAP_ABI describe_get_extension(const clap_host_t*, const char*) {
    return nullptr;
}
void CLAP_ABI describe_request(const clap_host_t*) {}

clap_host_t make_describe_host() noexcept {
    clap_host_t host{};
    host.clap_version = CLAP_VERSION;
    host.host_data = nullptr;
    host.name = kHostName;
    host.vendor = kHostVendor;
    host.url = kHostUrl;
    host.version = kHostVersion;
    host.get_extension = &describe_get_extension;
    host.request_restart = &describe_request;
    host.request_process = &describe_request;
    host.request_callback = &describe_request;
    return host;
}

// ---- editor -------------------------------------------------------------------------------------

class ClapEditor final : public plugin::IEditor {
public:
    ClapEditor(const clap_plugin_t* plugin, const clap_plugin_gui_t* gui) noexcept : plugin_(plugin), gui_(gui) {}
    ~ClapEditor() override { destroy(); }
    ClapEditor(const ClapEditor&) = delete;
    ClapEditor& operator=(const ClapEditor&) = delete;
    ClapEditor(ClapEditor&&) = delete;
    ClapEditor& operator=(ClapEditor&&) = delete;

    [[nodiscard]] bool supports(plugin::WindowApi api, bool floating) const override {
        return gui_->is_api_supported != nullptr && gui_->is_api_supported(plugin_, window_api_name(api), floating);
    }
    bool create(plugin::WindowApi api, bool floating) override {
        if (created_ || gui_->create == nullptr || !gui_->create(plugin_, window_api_name(api), floating)) {
            return false;
        }
        created_ = true;
        api_ = api;
        return true;
    }
    void destroy() override {
        if (created_ && gui_->destroy != nullptr) {
            gui_->destroy(plugin_);
        }
        created_ = false;
    }
    bool attach(const plugin::NativeWindow& parent) override {
        if (!created_ || parent.api != api_ || gui_->set_parent == nullptr) {
            return false;
        }
        clap_window_t window{};
        window.api = window_api_name(parent.api);
        window.ptr = reinterpret_cast<void*>(parent.handle);
        return gui_->set_parent(plugin_, &window);
    }
    bool set_scale(double scale) override {
        return created_ && gui_->set_scale != nullptr && gui_->set_scale(plugin_, scale);
    }
    [[nodiscard]] bool size(std::uint32_t& width, std::uint32_t& height) const override {
        return created_ && gui_->get_size != nullptr && gui_->get_size(plugin_, &width, &height);
    }
    bool set_size(std::uint32_t width, std::uint32_t height) override {
        return created_ && gui_->set_size != nullptr && gui_->set_size(plugin_, width, height);
    }
    bool show() override { return created_ && gui_->show != nullptr && gui_->show(plugin_); }
    bool hide() override { return created_ && gui_->hide != nullptr && gui_->hide(plugin_); }

private:
    const clap_plugin_t* plugin_;
    const clap_plugin_gui_t* gui_;
    plugin::WindowApi api_ = plugin::WindowApi::Win32;
    bool created_ = false;
};

// ---- instance -----------------------------------------------------------------------------------

union ClapEvent {
    clap_event_header_t header;
    clap_event_note_t note;
    clap_event_note_expression_t expression;
    clap_event_param_value_t param;
    clap_event_midi_t midi;
};

clap_beattime to_beattime(double beats) noexcept {
    return static_cast<clap_beattime>(beats * static_cast<double>(CLAP_BEATTIME_FACTOR));
}
clap_sectime to_sectime(double seconds) noexcept {
    return static_cast<clap_sectime>(seconds * static_cast<double>(CLAP_SECTIME_FACTOR));
}

/// Note ids for one instance (audio thread, real-time: fixed capacity, no allocation).
///
/// Every note-on reaches the plugin with a concrete note id: the source's id if it gave one,
/// otherwise one generated here from the upper half of the id range (kFirstGeneratedId and up,
/// skipping ids of sounding voices). A note-off, choke or expression addressed with wildcards
/// (-1 for id, port, channel or key) is sent once per tracked voice it matches, with that voice's
/// concrete id, port, channel and key; one that matches no tracked voice is passed on unchanged.
/// A NOTE_END from the plugin is translated back to the source's id (-1 if the source gave none)
/// and the voice's concrete port, channel and key, and ends the voice.
///
/// A voice is tracked from its note-on until the plugin ends it (NOTE_END) or the host chokes it.
/// A plugin that never sends NOTE_END would fill the table, so a full table makes room by
/// forgetting the oldest released voice, or else the oldest voice. The last kRetiredCapacity
/// voices forgotten that way (or choked) are still known by id, so the NOTE_END a plugin sends
/// for them is translated too. A NOTE_END with a generated id that is not known any more goes
/// back with id -1, never with an id the host made up.
class NoteTracker {
public:
    static constexpr std::size_t kCapacity = 256;
    static constexpr std::size_t kRetiredCapacity = 64;
    static constexpr std::int32_t kFirstGeneratedId = 0x4000'0000;

    struct Voice {
        std::int32_t clap_id = -1;
        std::int32_t source_id = -1;
        std::int16_t port = 0;
        std::int16_t channel = 0;
        std::int16_t key = 0;
        bool released = false;
        std::uint64_t age = 0;
    };

    void clear() noexcept {
        count_ = 0;
        for (Voice& v : retired_) {
            v.clap_id = -1;
        }
    }
    [[nodiscard]] std::size_t size() const noexcept { return count_; }

    /// A note-on with concrete port, channel and key. Returns the id to send to the plugin.
    std::int32_t note_on(const plugin::Event& event) noexcept {
        std::int32_t id = event.note_id;
        if (id >= 0) {
            // A reused source id names a new voice; forget the old one.
            for (std::size_t i = 0; i < count_;) {
                if (voices_[i].clap_id == id) {
                    erase(i);
                } else {
                    ++i;
                }
            }
        } else {
            id = generate();
        }
        if (count_ == kCapacity) {
            retire(eviction_candidate());
        }
        Voice& v = voices_[count_++];
        v.clap_id = id;
        v.source_id = event.note_id;
        v.port = event.port;
        v.channel = event.channel;
        v.key = event.key;
        v.released = false;
        v.age = ++clock_;
        return id;
    }

    /// Calls emit(voice) for every tracked voice that `event` addresses (see matches()). Note-offs
    /// skip voices already released and mark the others released; chokes end them. Returns the
    /// number of voices matched.
    template <class Emit>
    std::size_t address(const plugin::Event& event, Emit&& emit) noexcept {
        std::size_t matched = 0;
        for (std::size_t i = 0; i < count_;) {
            Voice& v = voices_[i];
            if (!matches(v, event) || (event.type == plugin::EventType::NoteOff && v.released)) {
                ++i;
                continue;
            }
            ++matched;
            emit(static_cast<const Voice&>(v));
            if (event.type == plugin::EventType::NoteOff) {
                v.released = true;
            }
            if (event.type == plugin::EventType::NoteChoke) {
                retire(i);
            } else {
                ++i;
            }
        }
        return matched;
    }

    /// A NOTE_END from the plugin. Copies the voice it ends into `out`, forgets it and returns
    /// true; false if no tracked voice matches.
    bool note_end(std::int32_t clap_id, std::int16_t port, std::int16_t channel, std::int16_t key,
                  Voice& out) noexcept {
        std::size_t best = count_;
        for (std::size_t i = 0; i < count_; ++i) {
            const Voice& v = voices_[i];
            if (clap_id >= 0) {
                if (v.clap_id == clap_id) {
                    best = i;
                    break;
                }
                continue;
            }
            // No id: the oldest voice on that key, released ones first.
            if ((port >= 0 && v.port != port) || (channel >= 0 && v.channel != channel) || (key >= 0 && v.key != key)) {
                continue;
            }
            if (best == count_ || (v.released && !voices_[best].released) ||
                (v.released == voices_[best].released && v.age < voices_[best].age)) {
                best = i;
            }
        }
        if (best == count_) {
            // A voice the host forgot (choked or evicted) that the plugin is ending now.
            for (Voice& v : retired_) {
                if (clap_id >= 0 && v.clap_id == clap_id) {
                    out = v;
                    v.clap_id = -1;
                    return true;
                }
            }
            return false;
        }
        out = voices_[best];
        erase(best);
        return true;
    }

private:
    /// CLAP matching: every field that is not a wildcard must be equal. The event's note id is
    /// the source's, so it is compared with the voice's source id.
    static bool matches(const Voice& v, const plugin::Event& e) noexcept {
        return (e.note_id < 0 || v.source_id == e.note_id) && (e.port < 0 || v.port == e.port) &&
               (e.channel < 0 || v.channel == e.channel) && (e.key < 0 || v.key == e.key);
    }

    std::int32_t generate() noexcept {
        for (;;) {
            const std::int32_t id = next_;
            next_ = next_ == std::numeric_limits<std::int32_t>::max() ? kFirstGeneratedId : next_ + 1;
            bool used = false;
            for (std::size_t i = 0; i < count_ && !used; ++i) {
                used = voices_[i].clap_id == id;
            }
            if (!used) {
                return id; // at most kCapacity ids are in use, so this ends
            }
        }
    }

    [[nodiscard]] std::size_t eviction_candidate() const noexcept {
        std::size_t best = 0;
        for (std::size_t i = 1; i < count_; ++i) {
            const Voice& v = voices_[i];
            const Voice& b = voices_[best];
            if ((v.released && !b.released) || (v.released == b.released && v.age < b.age)) {
                best = i;
            }
        }
        return best;
    }

    void erase(std::size_t index) noexcept { voices_[index] = voices_[--count_]; }
    /// Forgets a voice the plugin has not ended yet, keeping its id for a later NOTE_END.
    void retire(std::size_t index) noexcept {
        retired_[retired_next_] = voices_[index];
        retired_next_ = (retired_next_ + 1) % kRetiredCapacity;
        erase(index);
    }

    std::array<Voice, kCapacity> voices_{};
    std::array<Voice, kRetiredCapacity> retired_{}; // clap_id -1: free
    std::size_t retired_next_ = 0;
    std::size_t count_ = 0;
    std::int32_t next_ = kFirstGeneratedId;
    std::uint64_t clock_ = 0;
};

class ClapInstance final : public plugin::PluginInstance {
public:
    ClapInstance(std::shared_ptr<ClapModule> module, plugin::PluginDescriptor descriptor, const HostOptions& options)
        : module_(std::move(module)), descriptor_(std::move(descriptor)), options_(options),
          main_thread_(std::this_thread::get_id()) {
        host_.clap_version = CLAP_VERSION;
        host_.host_data = this;
        host_.name = kHostName;
        host_.vendor = kHostVendor;
        host_.url = kHostUrl;
        host_.version = kHostVersion;
        host_.get_extension = &ClapInstance::host_get_extension;
        host_.request_restart = &ClapInstance::host_request_restart;
        host_.request_process = &ClapInstance::host_request_process;
        host_.request_callback = &ClapInstance::host_request_callback;
        in_events_.resize(std::max<std::uint32_t>(options.input_event_capacity, 1));
    }

    ~ClapInstance() override {
        // A pool helper may still be leaving pool_job_.work() after the last request_exec()
        // returned (the pool does not wait for helpers, see hp/engine/worker_pool.hpp); the job
        // must outlive it.
        if (options_.task_pool != nullptr) {
            while (!options_.task_pool->helpers_idle()) {
                std::this_thread::yield();
            }
        }
        if (plugin_ == nullptr) {
            return;
        }
        if (processing_) {
            stop_processing();
        }
        if (active_) {
            deactivate();
        }
        editor_.reset();
        plugin_->destroy(plugin_);
        plugin_ = nullptr;
    }
    ClapInstance(const ClapInstance&) = delete;
    ClapInstance& operator=(const ClapInstance&) = delete;
    ClapInstance(ClapInstance&&) = delete;
    ClapInstance& operator=(ClapInstance&&) = delete;

    bool init(const clap_plugin_factory_t* factory, std::string& error) {
        if (factory == nullptr || factory->create_plugin == nullptr) {
            error = "the module has no plugin factory";
            return false;
        }
        const clap_plugin_t* created = factory->create_plugin(factory, &host_, descriptor_.id.c_str());
        if (created == nullptr) {
            error = "the factory did not create the plugin";
            return false;
        }
        if (created->init == nullptr || created->destroy == nullptr || created->process == nullptr ||
            created->activate == nullptr || created->deactivate == nullptr || created->get_extension == nullptr) {
            if (created->destroy != nullptr) {
                created->destroy(created);
            }
            error = "the plugin object is incomplete";
            return false;
        }
        if (!created->init(created)) {
            created->destroy(created);
            error = "the plugin failed to initialise";
            return false;
        }
        plugin_ = created;
        audio_ports_ = extension<clap_plugin_audio_ports_t>(CLAP_EXT_AUDIO_PORTS);
        params_ = extension<clap_plugin_params_t>(CLAP_EXT_PARAMS);
        state_ = extension<clap_plugin_state_t>(CLAP_EXT_STATE);
        latency_ = extension<clap_plugin_latency_t>(CLAP_EXT_LATENCY);
        tail_ = extension<clap_plugin_tail_t>(CLAP_EXT_TAIL);
        thread_pool_ = extension<clap_plugin_thread_pool_t>(CLAP_EXT_THREAD_POOL);
        if (const auto* gui = extension<clap_plugin_gui_t>(CLAP_EXT_GUI); gui != nullptr) {
            editor_ = std::make_unique<ClapEditor>(plugin_, gui);
        }
        return true;
    }

    [[nodiscard]] plugin::Format format() const noexcept override { return plugin::Format::Clap; }
    [[nodiscard]] const plugin::PluginDescriptor& descriptor() const noexcept override { return descriptor_; }
    [[nodiscard]] plugin::AudioLayout audio_layout() const override { return read_layout(plugin_, audio_ports_); }

    bool activate(double sample_rate, std::uint32_t min_frames, std::uint32_t max_frames) override {
        if (active_ || !(sample_rate > 0.0) || max_frames == 0 || min_frames > max_frames) {
            return false;
        }
        const plugin::AudioLayout layout = audio_layout();
        prepare_port_buffers(layout.inputs, in_ports_, in_buffers_, in_pointers_, in_scratch_, max_frames);
        prepare_port_buffers(layout.outputs, out_ports_, out_buffers_, out_pointers_, out_scratch_, max_frames);
        // This activation is the restart an earlier request asked for; a request the plugin
        // makes during activate() stays.
        restart_requested_.store(false, std::memory_order_relaxed);
        notes_.clear();
        if (!plugin_->activate(plugin_, sample_rate, std::max<std::uint32_t>(min_frames, 1), max_frames)) {
            return false;
        }
        max_frames_ = max_frames;
        active_ = true;
        return true;
    }

    void deactivate() override {
        if (!active_) {
            return;
        }
        plugin_->deactivate(plugin_);
        active_ = false;
        notes_.clear();
    }
    [[nodiscard]] bool is_active() const noexcept override { return active_; }

    bool start_processing() noexcept override {
        if (!active_ || processing_) {
            return processing_;
        }
        const AudioScope audio;
        processing_ = plugin_->start_processing == nullptr || plugin_->start_processing(plugin_);
        return processing_;
    }
    void stop_processing() noexcept override {
        if (!processing_) {
            return;
        }
        const AudioScope audio;
        if (plugin_->stop_processing != nullptr) {
            plugin_->stop_processing(plugin_);
        }
        processing_ = false;
    }
    [[nodiscard]] bool is_processing() const noexcept override { return processing_; }
    void reset() noexcept override {
        if (active_ && plugin_->reset != nullptr) {
            const AudioScope audio;
            plugin_->reset(plugin_);
        }
        notes_.clear(); // the plugin has no voices left
    }

    plugin::ProcessStatus process(const plugin::ProcessContext& context) noexcept override {
        if (!processing_ || context.frames == 0 || context.frames > max_frames_) {
            return plugin::ProcessStatus::Error;
        }
        const AudioScope audio;
        in_process_ = true;
        bind_buses(context.inputs, in_ports_, in_buffers_, in_pointers_, in_scratch_, context.frames, true);
        bind_buses(context.outputs, out_ports_, out_buffers_, out_pointers_, out_scratch_, context.frames, false);

        in_event_count_ = 0;
        for (const plugin::Event& event : context.in_events) {
            convert_input(event, context.frames);
        }
        out_target_ = context.out_events;

        clap_event_transport_t transport{};
        if (context.transport != nullptr) {
            const plugin::Transport& t = *context.transport;
            transport.header.size = static_cast<std::uint32_t>(sizeof transport);
            transport.header.type = CLAP_EVENT_TRANSPORT;
            transport.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            transport.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE |
                              CLAP_TRANSPORT_HAS_SECONDS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
            if (t.playing) {
                transport.flags |= CLAP_TRANSPORT_IS_PLAYING;
            }
            if (t.recording) {
                transport.flags |= CLAP_TRANSPORT_IS_RECORDING;
            }
            if (t.looping) {
                transport.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
            }
            transport.song_pos_beats = to_beattime(t.song_position_beats);
            transport.song_pos_seconds = to_sectime(t.song_position_seconds);
            transport.tempo = t.tempo_bpm;
            transport.bar_start = to_beattime(t.bar_start_beats);
            transport.bar_number = t.bar_number;
            transport.tsig_num = t.time_signature_numerator;
            transport.tsig_denom = t.time_signature_denominator;
        }

        const clap_input_events_t in_events{this, &ClapInstance::in_size, &ClapInstance::in_get};
        const clap_output_events_t out_events{this, &ClapInstance::out_try_push};
        clap_process_t process{};
        process.steady_time = context.steady_time;
        process.frames_count = context.frames;
        process.transport = context.transport != nullptr ? &transport : nullptr;
        process.audio_inputs = in_buffers_.data();
        process.audio_outputs = out_buffers_.data();
        process.audio_inputs_count = static_cast<std::uint32_t>(in_buffers_.size());
        process.audio_outputs_count = static_cast<std::uint32_t>(out_buffers_.size());
        process.in_events = &in_events;
        process.out_events = &out_events;
        const clap_process_status status = plugin_->process(plugin_, &process);
        out_target_ = nullptr;
        in_process_ = false;
        switch (status) {
        case CLAP_PROCESS_CONTINUE:
            return plugin::ProcessStatus::Continue;
        case CLAP_PROCESS_CONTINUE_IF_NOT_QUIET:
            return plugin::ProcessStatus::ContinueIfNotQuiet;
        case CLAP_PROCESS_TAIL:
            return plugin::ProcessStatus::Tail;
        case CLAP_PROCESS_SLEEP:
            return plugin::ProcessStatus::Sleep;
        default:
            return plugin::ProcessStatus::Error;
        }
    }

    [[nodiscard]] std::uint32_t latency() const override {
        return active_ && latency_ != nullptr && latency_->get != nullptr ? latency_->get(plugin_) : 0;
    }
    [[nodiscard]] std::uint32_t tail() const override {
        return tail_ != nullptr && tail_->get != nullptr ? tail_->get(plugin_) : 0;
    }

    bool save_state(std::vector<std::byte>& out) override {
        if (state_ == nullptr || state_->save == nullptr) {
            out.clear();
            return true; // no state: nothing to keep
        }
        StateWriter writer;
        const clap_ostream_t stream{&writer, &ClapInstance::stream_write};
        if (!state_->save(plugin_, &stream) || writer.overflow) {
            return false;
        }
        out = std::move(writer.data);
        return true;
    }

    bool load_state(std::span<const std::byte> state) override {
        if (state.size() > plugin::kMaxStateBytes) {
            return false;
        }
        if (state_ == nullptr || state_->load == nullptr) {
            return state.empty();
        }
        StateReader reader{state, 0};
        const clap_istream_t stream{&reader, &ClapInstance::stream_read};
        return state_->load(plugin_, &stream);
    }

    [[nodiscard]] std::uint32_t param_count() const override {
        if (params_ == nullptr || params_->count == nullptr) {
            return 0;
        }
        return std::min(params_->count(plugin_), plugin::kMaxParams);
    }
    [[nodiscard]] std::optional<plugin::ParamInfo> param_info(std::uint32_t index) const override {
        if (index >= param_count() || params_->get_info == nullptr) {
            return std::nullopt;
        }
        clap_param_info_t info{};
        if (!params_->get_info(plugin_, index, &info)) {
            return std::nullopt;
        }
        plugin::ParamInfo out;
        out.id = info.id;
        out.name = plugin::bounded_utf8(info.name, std::min(sizeof info.name, plugin::kMaxNameBytes));
        out.module = plugin::bounded_utf8(info.module, std::min(sizeof info.module, plugin::kMaxModuleBytes));
        out.min_value = info.min_value;
        out.max_value = info.max_value;
        out.default_value = info.default_value;
        if ((info.flags & CLAP_PARAM_IS_AUTOMATABLE) != 0) {
            out.flags |= plugin::kParamAutomatable;
        }
        if ((info.flags & CLAP_PARAM_IS_STEPPED) != 0) {
            out.flags |= plugin::kParamStepped;
        }
        if ((info.flags & CLAP_PARAM_IS_HIDDEN) != 0) {
            out.flags |= plugin::kParamHidden;
        }
        if ((info.flags & CLAP_PARAM_IS_READONLY) != 0) {
            out.flags |= plugin::kParamReadOnly;
        }
        if ((info.flags & CLAP_PARAM_IS_BYPASS) != 0) {
            out.flags |= plugin::kParamBypass;
        }
        return out;
    }
    [[nodiscard]] std::optional<double> param_value(std::uint32_t id) const override {
        double value = 0.0;
        if (params_ == nullptr || params_->get_value == nullptr || !params_->get_value(plugin_, id, &value)) {
            return std::nullopt;
        }
        return value;
    }

    std::uint32_t main_thread_tick() override {
        if (callback_requested_.exchange(false, std::memory_order_acq_rel) && plugin_->on_main_thread != nullptr) {
            plugin_->on_main_thread(plugin_);
        }
        std::uint32_t requests = 0;
        if (flush_requested_.exchange(false, std::memory_order_acq_rel)) {
            // clap_plugin_params.flush() is [active ? audio-thread : main-thread]: an inactive
            // plugin is flushed here, an active one needs a process() call (which flushes).
            if (!active_) {
                requests |= flush_on_main_thread();
            } else {
                requests |= plugin::kHostRequestProcess;
            }
        }
        // Restarting means stopping the audio thread's processing first, which only the host
        // can do. An inactive plugin is reported too: its activation failed or has not happened,
        // and the host's restart is the activation it asks for (activate() clears the request,
        // so one still pending when the host activates the plugin is not reported again).
        if (restart_requested_.exchange(false, std::memory_order_acq_rel)) {
            requests |= plugin::kHostRequestRestart;
        }
        if (process_requested_.exchange(false, std::memory_order_acq_rel)) {
            requests |= plugin::kHostRequestProcess;
        }
        if (latency_changed_.exchange(false, std::memory_order_acq_rel)) {
            requests |= plugin::kHostRequestLatency;
        }
        if (params_rescan_.exchange(false, std::memory_order_acq_rel)) {
            requests |= plugin::kHostRequestParamsRescan;
        }
        if (state_dirty_.exchange(false, std::memory_order_acq_rel)) {
            requests |= plugin::kHostRequestStateDirty;
        }
        return requests;
    }

    [[nodiscard]] plugin::IEditor* editor() noexcept override { return editor_.get(); }

    // Diagnostics for tests and the plugin manager.
    [[nodiscard]] std::uint64_t dropped_input_events() const noexcept { return dropped_in_events_; }
    [[nodiscard]] std::size_t tracked_notes() const noexcept { return notes_.size(); }

private:
    struct StateWriter {
        std::vector<std::byte> data;
        bool overflow = false;
    };
    struct StateReader {
        std::span<const std::byte> data;
        std::size_t position = 0;
    };

    // Runs the tasks of one request_exec() call on the task pool. The pool returns from run() as
    // soon as work(0) returns, without waiting for helpers, so work(0) only claims tasks and
    // wait_complete() waits for the tasks that helpers have claimed to finish (request_exec() must
    // not return before every task is done). A helper can still be inside work() after that, so
    // the job is a member of the instance and reset() is only called while the pool's helpers
    // are idle.
    class PoolJob final : public engine::IWorkerJob {
    public:
        void bind(const clap_plugin_t* plugin, const clap_plugin_thread_pool_t* pool) noexcept {
            plugin_ = plugin;
            pool_ = pool;
        }
        /// Only while no helper is inside work() (IWorkerPool::helpers_idle()).
        void reset(std::uint32_t tasks) noexcept {
            tasks_ = tasks;
            next_.store(0, std::memory_order_relaxed);
            done_.store(0, std::memory_order_relaxed);
        }
        void work(unsigned) noexcept override {
            const AudioScope audio;
            for (std::uint64_t task = next_.fetch_add(1, std::memory_order_relaxed); task < tasks_;
                 task = next_.fetch_add(1, std::memory_order_relaxed)) {
                pool_->exec(plugin_, static_cast<std::uint32_t>(task));
                done_.fetch_add(1, std::memory_order_release);
            }
        }
        /// Caller of run(), after run() returned: waits until every claimed task has finished.
        void wait_complete() const noexcept {
            while (done_.load(std::memory_order_acquire) < tasks_) {
                rt::cpu_relax();
            }
        }

    private:
        const clap_plugin_t* plugin_ = nullptr;
        const clap_plugin_thread_pool_t* pool_ = nullptr;
        std::uint32_t tasks_ = 0;
        std::atomic<std::uint64_t> next_{0}; // 64 bits: claims past tasks_ never wrap around
        std::atomic<std::uint32_t> done_{0};
    };

    /// Main thread, inactive plugin: lets the plugin apply parameter changes outside process().
    /// The host sends no events; parameter values the plugin reports back mean its values changed.
    std::uint32_t flush_on_main_thread() noexcept {
        if (params_ == nullptr || params_->flush == nullptr) {
            return 0;
        }
        bool values_changed = false;
        const clap_input_events_t in{nullptr, &ClapInstance::empty_size, &ClapInstance::empty_get};
        const clap_output_events_t out{&values_changed, &ClapInstance::flush_try_push};
        params_->flush(plugin_, &in, &out);
        return values_changed ? plugin::kHostRequestParamsRescan : 0u;
    }
    static std::uint32_t CLAP_ABI empty_size(const clap_input_events_t*) { return 0; }
    static const clap_event_header_t* CLAP_ABI empty_get(const clap_input_events_t*, std::uint32_t) {
        return nullptr;
    }
    static bool CLAP_ABI flush_try_push(const clap_output_events_t* list, const clap_event_header_t* event) {
        if (event != nullptr && event->space_id == CLAP_CORE_EVENT_SPACE_ID && event->type == CLAP_EVENT_PARAM_VALUE) {
            *static_cast<bool*>(list->ctx) = true;
        }
        return true;
    }

    template <class T>
    const T* extension(const char* id) const noexcept {
        return static_cast<const T*>(plugin_->get_extension(plugin_, id));
    }

    static ClapInstance* self(const clap_host_t* host) noexcept {
        return static_cast<ClapInstance*>(host->host_data);
    }

    static void prepare_port_buffers(const std::vector<std::uint32_t>& layout, std::vector<std::uint32_t>& ports,
                                     std::vector<clap_audio_buffer_t>& buffers, std::vector<float*>& pointers,
                                     std::vector<std::vector<float>>& scratch, std::uint32_t max_frames) {
        ports = layout;
        std::size_t total = 0;
        for (const std::uint32_t channels : ports) {
            total += channels;
        }
        buffers.assign(ports.size(), clap_audio_buffer_t{});
        pointers.assign(total, nullptr);
        scratch.assign(total, std::vector<float>(max_frames, 0.0f));
    }

    /// Points the CLAP buffers at the host's channels; channels the host did not supply use the
    /// instance's scratch buffers (silent for inputs, discarded for outputs).
    static void bind_buses(std::span<const plugin::AudioBus> buses, const std::vector<std::uint32_t>& ports,
                           std::vector<clap_audio_buffer_t>& buffers, std::vector<float*>& pointers,
                           std::vector<std::vector<float>>& scratch, std::uint32_t frames, bool silence_scratch) {
        std::size_t offset = 0;
        for (std::size_t p = 0; p < ports.size(); ++p) {
            const plugin::AudioBus* bus = p < buses.size() ? &buses[p] : nullptr;
            for (std::uint32_t c = 0; c < ports[p]; ++c) {
                float* channel = nullptr;
                if (bus != nullptr && c < bus->channel_count) {
                    channel = bus->channels[c];
                }
                if (channel == nullptr) {
                    channel = scratch[offset + c].data();
                    if (silence_scratch) {
                        std::fill(channel, channel + frames, 0.0f);
                    }
                }
                pointers[offset + c] = channel;
            }
            clap_audio_buffer_t& buffer = buffers[p];
            buffer.data32 = pointers.data() + offset;
            buffer.data64 = nullptr;
            buffer.channel_count = ports[p];
            buffer.latency = 0;
            buffer.constant_mask = 0;
            offset += ports[p];
        }
    }

    /// Audio thread. Appends one converted event to the process call's input list.
    void push_input(const ClapEvent& event) noexcept {
        if (in_event_count_ == in_events_.size()) {
            ++dropped_in_events_;
            return;
        }
        in_events_[in_event_count_++] = event;
    }

    /// Audio thread. Converts one host event into one or more CLAP events, with note ids made
    /// concrete by the note tracker (see NoteTracker). Parameter and MIDI events pass unchanged.
    void convert_input(const plugin::Event& event, std::uint32_t frames) noexcept {
        ClapEvent out;
        if (!convert_event(event, frames, out)) {
            return;
        }
        switch (event.type) {
        case plugin::EventType::NoteOn:
            if (in_event_count_ == in_events_.size()) {
                ++dropped_in_events_; // not sent, so not tracked either
                return;
            }
            out.note.note_id = notes_.note_on(event);
            push_input(out);
            return;
        case plugin::EventType::NoteOff:
        case plugin::EventType::NoteChoke:
        case plugin::EventType::NoteExpression: {
            const bool expression = event.type == plugin::EventType::NoteExpression;
            const std::size_t matched = notes_.address(event, [&](const NoteTracker::Voice& voice) {
                ClapEvent concrete = out;
                if (expression) {
                    concrete.expression.note_id = voice.clap_id;
                    concrete.expression.port_index = voice.port;
                    concrete.expression.channel = voice.channel;
                    concrete.expression.key = voice.key;
                } else {
                    concrete.note.note_id = voice.clap_id;
                    concrete.note.port_index = voice.port;
                    concrete.note.channel = voice.channel;
                    concrete.note.key = voice.key;
                }
                push_input(concrete);
            });
            if (matched == 0) {
                push_input(out); // no tracked voice: the plugin matches the wildcards itself
            }
            return;
        }
        case plugin::EventType::NoteEnd:
        case plugin::EventType::ParamValue:
        case plugin::EventType::Midi:
            push_input(out);
            return;
        }
    }

    static bool convert_event(const plugin::Event& event, std::uint32_t frames, ClapEvent& out) noexcept {
        out = ClapEvent{};
        clap_event_header_t& header = out.header;
        header.time = std::min(event.time, frames - 1);
        header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        header.flags = 0;
        switch (event.type) {
        case plugin::EventType::NoteOn:
        case plugin::EventType::NoteOff:
        case plugin::EventType::NoteChoke:
        case plugin::EventType::NoteEnd:
            // CLAP addresses notes by (port, channel, key, note_id), where -1 is a wildcard. A
            // note-on must name a concrete port, channel (0..15) and key (0..127): one without is
            // invalid, and some plugins misbehave on it, so it is not passed on. Off, choke and
            // expression events may use wildcards ("every voice on channel 3"); convert_input()
            // replaces them with the concrete values of the voices they address.
            if (event.type == plugin::EventType::NoteOn &&
                (event.port < 0 || event.channel < 0 || event.channel > 15 || event.key < 0 || event.key > 127)) {
                return false;
            }
            header.size = static_cast<std::uint32_t>(sizeof(clap_event_note_t));
            header.type = static_cast<std::uint16_t>(event.type == plugin::EventType::NoteOn    ? CLAP_EVENT_NOTE_ON
                                                     : event.type == plugin::EventType::NoteOff ? CLAP_EVENT_NOTE_OFF
                                                     : event.type == plugin::EventType::NoteChoke
                                                         ? CLAP_EVENT_NOTE_CHOKE
                                                         : CLAP_EVENT_NOTE_END);
            out.note.note_id = event.note_id;
            out.note.port_index = event.port;
            out.note.channel = event.channel;
            out.note.key = event.key;
            out.note.velocity = event.value;
            return true;
        case plugin::EventType::NoteExpression:
            header.size = static_cast<std::uint32_t>(sizeof(clap_event_note_expression_t));
            header.type = CLAP_EVENT_NOTE_EXPRESSION;
            out.expression.expression_id = static_cast<clap_note_expression>(event.expression);
            out.expression.note_id = event.note_id;
            out.expression.port_index = event.port;
            out.expression.channel = event.channel;
            out.expression.key = event.key;
            out.expression.value = event.value;
            return true;
        case plugin::EventType::ParamValue:
            header.size = static_cast<std::uint32_t>(sizeof(clap_event_param_value_t));
            header.type = CLAP_EVENT_PARAM_VALUE;
            out.param.param_id = event.param_id;
            out.param.cookie = nullptr;
            out.param.note_id = event.note_id;
            out.param.port_index = event.port;
            out.param.channel = event.channel;
            out.param.key = event.key;
            out.param.value = event.value;
            return true;
        case plugin::EventType::Midi:
            header.size = static_cast<std::uint32_t>(sizeof(clap_event_midi_t));
            header.type = CLAP_EVENT_MIDI;
            out.midi.port_index = static_cast<std::uint16_t>(event.port < 0 ? 0 : event.port);
            std::memcpy(out.midi.data, event.midi, sizeof out.midi.data);
            return true;
        }
        return false;
    }

    // -- input and output event lists --

    static std::uint32_t CLAP_ABI in_size(const clap_input_events_t* list) {
        return static_cast<std::uint32_t>(static_cast<const ClapInstance*>(list->ctx)->in_event_count_);
    }
    static const clap_event_header_t* CLAP_ABI in_get(const clap_input_events_t* list, std::uint32_t index) {
        const auto* instance = static_cast<const ClapInstance*>(list->ctx);
        if (index >= instance->in_event_count_) {
            return nullptr;
        }
        return &instance->in_events_[index].header;
    }
    static bool CLAP_ABI out_try_push(const clap_output_events_t* list, const clap_event_header_t* event) {
        auto* instance = static_cast<ClapInstance*>(list->ctx);
        if (event == nullptr || event->space_id != CLAP_CORE_EVENT_SPACE_ID) {
            return false;
        }
        plugin::EventBuffer* target = instance->out_target_;
        plugin::Event out;
        out.time = event->time;
        if ((event->type == CLAP_EVENT_PARAM_VALUE) && event->size >= sizeof(clap_event_param_value_t)) {
            const auto* p = reinterpret_cast<const clap_event_param_value_t*>(event);
            if (!std::isfinite(p->value)) {
                return false;
            }
            out = plugin::Event::param(event->time, p->param_id, p->value);
        } else if ((event->type == CLAP_EVENT_NOTE_END || event->type == CLAP_EVENT_NOTE_ON ||
                    event->type == CLAP_EVENT_NOTE_OFF || event->type == CLAP_EVENT_NOTE_CHOKE) &&
                   event->size >= sizeof(clap_event_note_t)) {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(event);
            out.type = event->type == CLAP_EVENT_NOTE_END    ? plugin::EventType::NoteEnd
                       : event->type == CLAP_EVENT_NOTE_ON  ? plugin::EventType::NoteOn
                       : event->type == CLAP_EVENT_NOTE_OFF ? plugin::EventType::NoteOff
                                                            : plugin::EventType::NoteChoke;
            out.note_id = n->note_id;
            out.port = n->port_index;
            out.channel = n->channel;
            out.key = n->key;
            out.value = std::isfinite(n->velocity) ? n->velocity : 0.0;
            NoteTracker::Voice voice;
            if (event->type == CLAP_EVENT_NOTE_END) {
                if (instance->notes_.note_end(n->note_id, n->port_index, n->channel, n->key, voice)) {
                    // Report the voice the way the source addressed it: its own id (or none) and
                    // the concrete port, channel and key.
                    out.note_id = voice.source_id;
                    out.port = voice.port;
                    out.channel = voice.channel;
                    out.key = voice.key;
                } else if (n->note_id >= NoteTracker::kFirstGeneratedId) {
                    // Possibly an id made up here for a voice no longer known: the source never
                    // saw it, so the voice goes back addressed by port, channel and key only.
                    out.note_id = -1;
                }
            }
        } else if (event->type == CLAP_EVENT_MIDI && event->size >= sizeof(clap_event_midi_t)) {
            const auto* m = reinterpret_cast<const clap_event_midi_t*>(event);
            out.type = plugin::EventType::Midi;
            out.port = static_cast<std::int16_t>(std::min<std::uint16_t>(m->port_index, 0x7FFF));
            std::memcpy(out.midi, m->data, sizeof out.midi);
        } else {
            // Gestures, modulation and other event kinds are accepted and not forwarded yet.
            return true;
        }
        return target == nullptr || target->push(out);
    }

    // -- state streams --

    static std::int64_t CLAP_ABI stream_write(const clap_ostream_t* stream, const void* buffer, std::uint64_t size) {
        auto* writer = static_cast<StateWriter*>(stream->ctx);
        if (buffer == nullptr || size > plugin::kMaxStateBytes - writer->data.size()) {
            writer->overflow = true;
            return -1;
        }
        const auto* bytes = static_cast<const std::byte*>(buffer);
        try {
            writer->data.insert(writer->data.end(), bytes, bytes + size);
        } catch (...) {
            // No exception may cross the plugin's C frames.
            writer->overflow = true;
            return -1;
        }
        return static_cast<std::int64_t>(size);
    }
    static std::int64_t CLAP_ABI stream_read(const clap_istream_t* stream, void* buffer, std::uint64_t size) {
        auto* reader = static_cast<StateReader*>(stream->ctx);
        if (buffer == nullptr) {
            return -1;
        }
        const std::size_t left = reader->data.size() - reader->position;
        const std::size_t take = std::min<std::size_t>(size, left);
        if (take != 0) {
            std::memcpy(buffer, reader->data.data() + reader->position, take);
        }
        reader->position += take;
        return static_cast<std::int64_t>(take);
    }

    // -- host interface --

    static const void* CLAP_ABI host_get_extension(const clap_host_t*, const char* id) {
        if (id == nullptr) {
            return nullptr;
        }
        if (std::strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) {
            return &kThreadCheck;
        }
        if (std::strcmp(id, CLAP_EXT_THREAD_POOL) == 0) {
            return &kThreadPool;
        }
        if (std::strcmp(id, CLAP_EXT_LOG) == 0) {
            return &kLog;
        }
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
            return &kParams;
        }
        if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
            return &kState;
        }
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
            return &kLatency;
        }
        if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
            return &kAudioPorts;
        }
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0) {
            return &kTail;
        }
        return nullptr;
    }
    // Requests may come from any thread, the audio thread included: each one only sets a flag,
    // and main_thread_tick() acts on it.
    static void CLAP_ABI host_request_restart(const clap_host_t* host) {
        self(host)->restart_requested_.store(true, std::memory_order_release);
    }
    static void CLAP_ABI host_request_process(const clap_host_t* host) {
        self(host)->process_requested_.store(true, std::memory_order_release);
    }
    static void CLAP_ABI host_request_callback(const clap_host_t* host) {
        self(host)->callback_requested_.store(true, std::memory_order_release);
    }

    static bool CLAP_ABI is_main_thread(const clap_host_t* host) {
        return std::this_thread::get_id() == self(host)->main_thread_;
    }
    static bool CLAP_ABI is_audio_thread(const clap_host_t*) { return t_audio_depth > 0; }

    static bool CLAP_ABI request_exec(const clap_host_t* host, std::uint32_t tasks) {
        ClapInstance* instance = self(host);
        if (!instance->in_process_ || t_audio_depth <= 0 || instance->thread_pool_ == nullptr ||
            instance->thread_pool_->exec == nullptr) {
            return false;
        }
        engine::IWorkerPool* pool = instance->options_.task_pool;
        // The pool serves one caller at a time; when another instance holds it, or a helper is
        // still leaving an earlier job (the pool never waits for it), run serially.
        if (pool != nullptr && !pool_busy().test_and_set(std::memory_order_acquire)) {
            if (pool->helpers_idle()) {
                PoolJob& job = instance->pool_job_;
                job.bind(instance->plugin_, instance->thread_pool_);
                job.reset(tasks);
                // The caller takes one task, so a request never needs more than tasks - 1 helpers
                // (the pool caps this at its size); one task runs on the caller alone.
                pool->run(job, tasks > 1 ? tasks - 1 : 0u);
                job.wait_complete();
                pool_busy().clear(std::memory_order_release);
                return true;
            }
            pool_busy().clear(std::memory_order_release);
        }
        for (std::uint32_t task = 0; task < tasks; ++task) {
            instance->thread_pool_->exec(instance->plugin_, task);
        }
        return true;
    }
    static std::atomic_flag& pool_busy() noexcept {
        static std::atomic_flag busy;
        return busy;
    }

    static void CLAP_ABI host_log(const clap_host_t* host, clap_log_severity severity, const char* message) {
        const ClapInstance* instance = self(host);
        if (instance->options_.log != nullptr) {
            instance->options_.log(instance->options_.log_user, severity,
                                   message != nullptr ? message : "");
        }
    }
    static void CLAP_ABI params_rescan(const clap_host_t* host, clap_param_rescan_flags) {
        self(host)->params_rescan_.store(true, std::memory_order_release);
    }
    // The host keeps no references to individual parameters (automation, modulation) yet, so
    // there is nothing to clear.
    static void CLAP_ABI params_clear(const clap_host_t*, clap_id, clap_param_clear_flags) {}
    static void CLAP_ABI params_request_flush(const clap_host_t* host) {
        self(host)->flush_requested_.store(true, std::memory_order_release);
    }
    static void CLAP_ABI state_mark_dirty(const clap_host_t* host) {
        self(host)->state_dirty_.store(true, std::memory_order_release);
    }
    // CLAP allows a latency change only inside activate() (otherwise the plugin requests a
    // restart first); the host reads latency() again when told.
    static void CLAP_ABI latency_changed(const clap_host_t* host) {
        self(host)->latency_changed_.store(true, std::memory_order_release);
    }
    static bool CLAP_ABI ports_rescan_supported(const clap_host_t*, std::uint32_t) { return false; }
    static void CLAP_ABI ports_rescan(const clap_host_t* host, std::uint32_t) {
        self(host)->restart_requested_.store(true, std::memory_order_release);
    }
    // tail() asks the plugin each time, so a change needs no bookkeeping.
    static void CLAP_ABI tail_changed(const clap_host_t*) {}

    static constexpr clap_host_thread_check_t kThreadCheck{&ClapInstance::is_main_thread,
                                                           &ClapInstance::is_audio_thread};
    static constexpr clap_host_thread_pool_t kThreadPool{&ClapInstance::request_exec};
    static constexpr clap_host_log_t kLog{&ClapInstance::host_log};
    static constexpr clap_host_params_t kParams{&ClapInstance::params_rescan, &ClapInstance::params_clear,
                                                &ClapInstance::params_request_flush};
    static constexpr clap_host_state_t kState{&ClapInstance::state_mark_dirty};
    static constexpr clap_host_latency_t kLatency{&ClapInstance::latency_changed};
    static constexpr clap_host_audio_ports_t kAudioPorts{&ClapInstance::ports_rescan_supported,
                                                         &ClapInstance::ports_rescan};
    static constexpr clap_host_tail_t kTail{&ClapInstance::tail_changed};

    std::shared_ptr<ClapModule> module_;
    plugin::PluginDescriptor descriptor_;
    HostOptions options_;
    std::thread::id main_thread_;
    clap_host_t host_{};
    const clap_plugin_t* plugin_ = nullptr;
    const clap_plugin_audio_ports_t* audio_ports_ = nullptr;
    const clap_plugin_params_t* params_ = nullptr;
    const clap_plugin_state_t* state_ = nullptr;
    const clap_plugin_latency_t* latency_ = nullptr;
    const clap_plugin_tail_t* tail_ = nullptr;
    const clap_plugin_thread_pool_t* thread_pool_ = nullptr;
    PoolJob pool_job_;
    std::unique_ptr<ClapEditor> editor_;

    bool active_ = false;
    bool processing_ = false;
    bool in_process_ = false;
    std::uint32_t max_frames_ = 0;

    std::vector<std::uint32_t> in_ports_;
    std::vector<std::uint32_t> out_ports_;
    std::vector<clap_audio_buffer_t> in_buffers_;
    std::vector<clap_audio_buffer_t> out_buffers_;
    std::vector<float*> in_pointers_;
    std::vector<float*> out_pointers_;
    std::vector<std::vector<float>> in_scratch_;
    std::vector<std::vector<float>> out_scratch_;

    std::vector<ClapEvent> in_events_;
    std::size_t in_event_count_ = 0;
    plugin::EventBuffer* out_target_ = nullptr;
    std::uint64_t dropped_in_events_ = 0;
    NoteTracker notes_; // audio thread while processing; cleared on (de)activation and reset

    std::atomic<bool> callback_requested_{false};
    std::atomic<bool> restart_requested_{false};
    std::atomic<bool> process_requested_{false};
    std::atomic<bool> flush_requested_{false};
    std::atomic<bool> latency_changed_{false};
    std::atomic<bool> params_rescan_{false};
    std::atomic<bool> state_dirty_{false};
};

} // namespace

// ---- module -------------------------------------------------------------------------------------

ClapModule::ClapModule(Token, const clap_plugin_entry* entry, std::string path, std::shared_ptr<void> keep_alive)
    : entry_(entry), path_(std::move(path)), keep_alive_(std::move(keep_alive)) {}

ClapModule::~ClapModule() {
    if (entry_ != nullptr && entry_->deinit != nullptr) {
        entry_->deinit();
    }
}

std::shared_ptr<ClapModule> ClapModule::open(const clap_plugin_entry* entry, const std::string& path_utf8,
                                             std::shared_ptr<void> keep_alive, std::string& error) {
    if (entry == nullptr) {
        error = "the module has no CLAP entry point";
        return nullptr;
    }
    if (!clap_version_is_compatible(entry->clap_version)) {
        error = "the module was built for an unsupported CLAP version";
        return nullptr;
    }
    if (entry->init == nullptr || entry->deinit == nullptr || entry->get_factory == nullptr) {
        error = "the module's entry point is incomplete";
        return nullptr;
    }
    if (!entry->init(path_utf8.c_str())) {
        error = "the module failed to initialise";
        return nullptr;
    }
    auto module = std::make_shared<ClapModule>(Token{}, entry, path_utf8, std::move(keep_alive));
    const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (factory == nullptr || factory->get_plugin_count == nullptr || factory->get_plugin_descriptor == nullptr) {
        error = "the module offers no plugin factory";
        return nullptr; // the module's destructor deinitialises the entry
    }
    module->factory_ = factory;
    const std::uint32_t count = std::min(factory->get_plugin_count(factory), scan::kMaxPluginsPerModule);
    for (std::uint32_t i = 0; i < count; ++i) {
        const clap_plugin_descriptor_t* descriptor = factory->get_plugin_descriptor(factory, i);
        if (descriptor == nullptr || descriptor->id == nullptr) {
            continue;
        }
        plugin::PluginDescriptor copy = copy_descriptor(*descriptor);
        if (!copy.id.empty()) {
            module->descriptors_.push_back(std::move(copy));
        }
    }
    return module;
}

std::unique_ptr<plugin::PluginInstance> ClapModule::create(std::string_view id, const HostOptions& options,
                                                           std::string& error) {
    const auto it = std::find_if(descriptors_.begin(), descriptors_.end(),
                                 [&](const plugin::PluginDescriptor& d) { return d.id == id; });
    if (it == descriptors_.end()) {
        error = "the module does not offer a plugin with this id";
        return nullptr;
    }
    auto instance = std::make_unique<ClapInstance>(shared_from_this(), *it, options);
    if (!instance->init(as_factory(factory_), error)) {
        return nullptr;
    }
    return instance;
}

// ---- describe -----------------------------------------------------------------------------------

DescribeResult describe_entry(const clap_plugin_entry* entry, const std::string& path_utf8, bool instantiate) {
    DescribeResult result;
    if (entry == nullptr) {
        result.result = scan::ProbeResult::NoEntry;
        return result;
    }
    if (!clap_version_is_compatible(entry->clap_version)) {
        result.result = scan::ProbeResult::IncompatibleVersion;
        result.detail = "CLAP " + std::to_string(entry->clap_version.major) + "." +
                        std::to_string(entry->clap_version.minor) + "." + std::to_string(entry->clap_version.revision);
        return result;
    }
    if (entry->init == nullptr || entry->deinit == nullptr || entry->get_factory == nullptr) {
        result.result = scan::ProbeResult::NoEntry;
        result.detail = "the entry point is incomplete";
        return result;
    }
    if (!entry->init(path_utf8.c_str())) {
        result.result = scan::ProbeResult::InitFailed;
        return result;
    }
    const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (factory == nullptr || factory->get_plugin_count == nullptr || factory->get_plugin_descriptor == nullptr) {
        entry->deinit();
        result.result = scan::ProbeResult::NoFactory;
        return result;
    }
    const std::uint32_t count = factory->get_plugin_count(factory);
    if (count > scan::kMaxPluginsPerModule) {
        entry->deinit();
        result.result = scan::ProbeResult::TooManyPlugins;
        result.detail = std::to_string(count) + " plugins";
        return result;
    }
    const clap_host_t host = make_describe_host();
    for (std::uint32_t i = 0; i < count; ++i) {
        const clap_plugin_descriptor_t* descriptor = factory->get_plugin_descriptor(factory, i);
        if (descriptor == nullptr || descriptor->id == nullptr) {
            continue;
        }
        scan::PluginInfo info;
        info.descriptor = copy_descriptor(*descriptor);
        if (info.descriptor.id.empty()) {
            continue;
        }
        info.format_major = descriptor->clap_version.major;
        info.format_minor = descriptor->clap_version.minor;
        info.format_revision = descriptor->clap_version.revision;
        if (instantiate && factory->create_plugin != nullptr) {
            const clap_plugin_t* p = factory->create_plugin(factory, &host, descriptor->id);
            if (p != nullptr && p->init != nullptr && p->destroy != nullptr && p->get_extension != nullptr) {
                if (p->init(p)) {
                    const auto ext = [&](const char* id) { return p->get_extension(p, id); };
                    info.layout =
                        read_layout(p, static_cast<const clap_plugin_audio_ports_t*>(ext(CLAP_EXT_AUDIO_PORTS)));
                    info.flags |= scan::kInfoInstantiated;
                    if (ext(CLAP_EXT_GUI) != nullptr) {
                        info.flags |= scan::kInfoHasEditor;
                    }
                    if (ext(CLAP_EXT_STATE) != nullptr) {
                        info.flags |= scan::kInfoHasState;
                    }
                    if (ext(CLAP_EXT_PARAMS) != nullptr) {
                        info.flags |= scan::kInfoHasParams;
                    }
                    if (ext(CLAP_EXT_NOTE_PORTS) != nullptr) {
                        info.flags |= scan::kInfoHasNotePorts;
                    }
                }
                p->destroy(p);
            } else if (p != nullptr && p->destroy != nullptr) {
                p->destroy(p);
            }
        }
        result.plugins.push_back(std::move(info));
    }
    entry->deinit();
    return result;
}

} // namespace hp::plugin_clap
