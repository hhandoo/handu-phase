// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Test CLAP plugins written for the handuPHASE test suite. One source, built in several variants
// selected by HP_TEST_VARIANT:
//
//   1 good         two plugins: a stereo gain effect with a sample-accurate parameter, state,
//                  thread-check use and thread-pool tasks; and a note-driven test instrument
//   2 crash        crashes (access violation) when the host asks for the plugin count
//   3 hang         never returns from the entry point's init
//   4 slow         sleeps 1.5 s in init, then behaves like a single gain plugin
//   5 badversion   reports CLAP version 0.9.0, which hosts must refuse
//   6 initfail     the entry point's init returns false
//   7 needsdep     a gain plugin that imports a function from hp_test_dep.dll and puts its answer
//                  in the plugin description (used by the planted-library tests)
//   8 requests     a gain plugin that makes host requests (restart, process, callback, parameter
//                  rescan and flush, state dirty, latency) when a test tells it to, through the
//                  hp_test_requests_* functions; static builds only
//
// With HP_TEST_STATIC the entry point is an ordinary symbol named by HP_TEST_ENTRY_NAME, so a test
// can link the plugin in directly instead of loading it from a file. The static good variant also
// records the note events its synth receives (hp_test_good_seen_*), so tests can check the note
// ids and addresses the host sends.

#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifndef HP_TEST_VARIANT
#error "HP_TEST_VARIANT must be defined"
#endif

#define HP_VARIANT_GOOD 1
#define HP_VARIANT_CRASH 2
#define HP_VARIANT_HANG 3
#define HP_VARIANT_SLOW 4
#define HP_VARIANT_BADVERSION 5
#define HP_VARIANT_INITFAIL 6
#define HP_VARIANT_NEEDSDEP 7
#define HP_VARIANT_REQUESTS 8

#if HP_TEST_VARIANT == HP_VARIANT_NEEDSDEP
extern "C" __declspec(dllimport) const char* hp_test_dep_marker(void);
#endif

namespace {

// ---- shared helpers -----------------------------------------------------------------------------

constexpr std::uint32_t kGainParam = 1;
constexpr std::uint32_t kThreadErrorsParam = 2;
constexpr std::uint32_t kStateMagic = 0x47545048u; // "HPTG"
constexpr std::uint32_t kStateVersion = 1;

std::atomic<int> g_init_count{0};

void copy_name(char* out, std::size_t size, const char* text) {
    std::size_t i = 0;
    for (; i + 1 < size && text[i] != '\0'; ++i) {
        out[i] = text[i];
    }
    out[i] = '\0';
}

struct Plugin {
    clap_plugin_t clap{};
    const clap_host_t* host = nullptr;
    const clap_host_thread_check_t* thread_check = nullptr;
    const clap_host_thread_pool_t* thread_pool = nullptr;
    const clap_host_params_t* host_params = nullptr;
    const clap_host_state_t* host_state = nullptr;
    const clap_host_latency_t* host_latency = nullptr;
    bool instrument = false;
    bool active = false;
    std::uint32_t latency = 0;
    double sample_rate = 0.0;
    std::uint32_t max_frames = 0;
    double gain = 1.0;
    std::atomic<std::uint32_t> thread_errors{0};

    // Per-block data for thread-pool tasks.
    std::vector<float> gains;
    const clap_process_t* process = nullptr;

    // Instrument voice.
    std::int16_t key = -1;
    std::int32_t note_id = -1;
    float level = 0.0f;

    void expect_main() {
        if (thread_check != nullptr && !thread_check->is_main_thread(host)) {
            thread_errors.fetch_add(1);
        }
    }
    void expect_audio() {
        if (thread_check != nullptr && !thread_check->is_audio_thread(host)) {
            thread_errors.fetch_add(1);
        }
    }
};

Plugin* self(const clap_plugin_t* plugin) {
    return static_cast<Plugin*>(plugin->plugin_data);
}

// ---- host requests (requests variant) -----------------------------------------------------------

[[maybe_unused]] constexpr unsigned kSendRestart = 1u << 0;
[[maybe_unused]] constexpr unsigned kSendProcess = 1u << 1;
[[maybe_unused]] constexpr unsigned kSendCallback = 1u << 2;
[[maybe_unused]] constexpr unsigned kSendParamsRescan = 1u << 3;
[[maybe_unused]] constexpr unsigned kSendParamsFlush = 1u << 4;
[[maybe_unused]] constexpr unsigned kSendStateDirty = 1u << 5;
[[maybe_unused]] constexpr unsigned kSendLatencyChanged = 1u << 6;

#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
std::atomic<Plugin*> g_last{nullptr};          // the most recently created plugin
std::atomic<unsigned> g_send_from_process{0};  // requests the next process() call makes
std::atomic<std::uint32_t> g_wanted_latency{0}; // reported from the next activate() on
std::atomic<unsigned> g_counts[4] = {};          // activations, flushes, main-thread callbacks, deactivations

void send_requests(Plugin* p, unsigned bits) {
    const clap_host_t* host = p->host;
    if ((bits & kSendRestart) != 0) {
        host->request_restart(host);
    }
    if ((bits & kSendProcess) != 0) {
        host->request_process(host);
    }
    if ((bits & kSendCallback) != 0) {
        host->request_callback(host);
    }
    if ((bits & kSendParamsRescan) != 0 && p->host_params != nullptr) {
        p->host_params->rescan(host, CLAP_PARAM_RESCAN_VALUES);
    }
    if ((bits & kSendParamsFlush) != 0 && p->host_params != nullptr) {
        p->host_params->request_flush(host);
    }
    if ((bits & kSendStateDirty) != 0 && p->host_state != nullptr) {
        p->host_state->mark_dirty(host);
    }
    if ((bits & kSendLatencyChanged) != 0 && p->host_latency != nullptr) {
        p->host_latency->changed(host);
    }
}
#endif

// ---- received note events (static good variant) -------------------------------------------------

#if HP_TEST_VARIANT == HP_VARIANT_GOOD && defined(HP_TEST_STATIC)
#define HP_TEST_RECORD_NOTES 1
struct SeenNote {
    std::uint16_t type;
    std::int32_t note_id;
    std::int16_t port;
    std::int16_t channel;
    std::int16_t key;
};
// Written on the audio thread, read by the test after joining it.
std::array<SeenNote, 64> g_seen{};
std::atomic<unsigned> g_seen_count{0};

void record_note(const clap_event_header_t* event) {
    const unsigned index = g_seen_count.load();
    if (index >= g_seen.size()) {
        return;
    }
    SeenNote seen{event->type, -1, -1, -1, -1};
    if (event->type == CLAP_EVENT_NOTE_EXPRESSION) {
        const auto* e = reinterpret_cast<const clap_event_note_expression_t*>(event);
        seen = {event->type, e->note_id, e->port_index, e->channel, e->key};
    } else {
        const auto* n = reinterpret_cast<const clap_event_note_t*>(event);
        seen = {event->type, n->note_id, n->port_index, n->channel, n->key};
    }
    g_seen[index] = seen;
    g_seen_count.store(index + 1);
}
#endif

// ---- descriptors --------------------------------------------------------------------------------

const char* const kEffectFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO, nullptr};
[[maybe_unused]] const char* const kInstrumentFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_STEREO, nullptr};

#if HP_TEST_VARIANT == HP_VARIANT_NEEDSDEP
std::string g_description;
#endif

clap_plugin_descriptor_t make_descriptor(const char* id, const char* name, const char* description,
                                         const char* const* features) {
    clap_plugin_descriptor_t d{};
    d.clap_version = CLAP_VERSION;
    d.id = id;
    d.name = name;
    d.vendor = "handuPHASE tests";
    d.url = "";
    d.manual_url = "";
    d.support_url = "";
    d.version = "1.0.0";
    d.description = description;
    d.features = features;
    return d;
}

#if HP_TEST_VARIANT == HP_VARIANT_GOOD
const clap_plugin_descriptor_t kDescriptors[] = {
    make_descriptor("org.handuphase.test.gain", "Test Gain", "Stereo gain with a sample-accurate parameter",
                    kEffectFeatures),
    make_descriptor("org.handuphase.test.synth", "Test Synth", "Outputs the velocity of the held note",
                    kInstrumentFeatures),
};
#elif HP_TEST_VARIANT == HP_VARIANT_SLOW
const clap_plugin_descriptor_t kDescriptors[] = {
    make_descriptor("org.handuphase.test.slow", "Test Slow", "Takes a while to initialise", kEffectFeatures),
};
#elif HP_TEST_VARIANT == HP_VARIANT_NEEDSDEP
clap_plugin_descriptor_t kDescriptors[] = {
    make_descriptor("org.handuphase.test.needsdep", "Test Needs Dependency", "", kEffectFeatures),
};
#elif HP_TEST_VARIANT == HP_VARIANT_REQUESTS
const clap_plugin_descriptor_t kDescriptors[] = {
    make_descriptor("org.handuphase.test.requests", "Test Requests", "Makes host requests on demand", kEffectFeatures),
};
#else
const clap_plugin_descriptor_t kDescriptors[] = {
    make_descriptor("org.handuphase.test.misbehaving", "Test Misbehaving", "Fails on purpose", kEffectFeatures),
};
#endif
constexpr std::uint32_t kDescriptorCount = static_cast<std::uint32_t>(sizeof kDescriptors / sizeof kDescriptors[0]);

// ---- audio ports --------------------------------------------------------------------------------

std::uint32_t CLAP_ABI ports_count(const clap_plugin_t* plugin, bool is_input) {
    return (is_input && self(plugin)->instrument) ? 0u : 1u;
}

bool CLAP_ABI ports_get(const clap_plugin_t* plugin, std::uint32_t index, bool is_input, clap_audio_port_info_t* info) {
    if (index != 0 || (is_input && self(plugin)->instrument)) {
        return false;
    }
    info->id = is_input ? 0 : 1;
    copy_name(info->name, sizeof info->name, is_input ? "Input" : "Output");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = self(plugin)->instrument ? CLAP_INVALID_ID : (is_input ? 1u : 0u);
    return true;
}

const clap_plugin_audio_ports_t kAudioPorts = {&ports_count, &ports_get};

// ---- note ports (instrument) --------------------------------------------------------------------

std::uint32_t CLAP_ABI note_ports_count(const clap_plugin_t*, bool is_input) {
    return is_input ? 1u : 0u;
}

bool CLAP_ABI note_ports_get(const clap_plugin_t*, std::uint32_t index, bool is_input, clap_note_port_info_t* info) {
    if (index != 0 || !is_input) {
        return false;
    }
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    copy_name(info->name, sizeof info->name, "Notes");
    return true;
}

const clap_plugin_note_ports_t kNotePorts = {&note_ports_count, &note_ports_get};

// ---- parameters ---------------------------------------------------------------------------------

std::uint32_t CLAP_ABI params_count(const clap_plugin_t* plugin) {
    return self(plugin)->instrument ? 0u : 2u;
}

bool CLAP_ABI params_get_info(const clap_plugin_t* plugin, std::uint32_t index, clap_param_info_t* info) {
    if (self(plugin)->instrument || index > 1) {
        return false;
    }
    std::memset(info, 0, sizeof *info);
    if (index == 0) {
        info->id = kGainParam;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        copy_name(info->name, sizeof info->name, "Gain");
        copy_name(info->module, sizeof info->module, "Main");
        info->min_value = 0.0;
        info->max_value = 4.0;
        info->default_value = 1.0;
    } else {
        info->id = kThreadErrorsParam;
        info->flags = CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN;
        copy_name(info->name, sizeof info->name, "Thread errors");
        copy_name(info->module, sizeof info->module, "Diagnostics");
        info->min_value = 0.0;
        info->max_value = 1e9;
        info->default_value = 0.0;
    }
    return true;
}

bool CLAP_ABI params_get_value(const clap_plugin_t* plugin, clap_id id, double* value) {
    Plugin* p = self(plugin);
    if (id == kGainParam) {
        *value = p->gain;
        return true;
    }
    if (id == kThreadErrorsParam) {
        *value = static_cast<double>(p->thread_errors.load());
        return true;
    }
    return false;
}

bool CLAP_ABI params_value_to_text(const clap_plugin_t*, clap_id, double, char* out, std::uint32_t size) {
    if (size == 0) {
        return false;
    }
    out[0] = '\0';
    return false;
}

bool CLAP_ABI params_text_to_value(const clap_plugin_t*, clap_id, const char*, double*) {
    return false;
}

void CLAP_ABI params_flush(const clap_plugin_t* plugin, const clap_input_events_t* in,
                           [[maybe_unused]] const clap_output_events_t* out) {
    Plugin* p = self(plugin);
#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
    // [active ? audio-thread : main-thread]
    if (p->active) {
        p->expect_audio();
    } else {
        p->expect_main();
    }
    g_counts[1].fetch_add(1);
    // Report the current value, as a plugin does after a change of its own.
    clap_event_param_value_t value{};
    value.header.size = sizeof value;
    value.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    value.header.type = CLAP_EVENT_PARAM_VALUE;
    value.param_id = kGainParam;
    value.note_id = -1;
    value.port_index = -1;
    value.channel = -1;
    value.key = -1;
    value.value = p->gain;
    (void)out->try_push(out, &value.header);
#endif
    const std::uint32_t count = in->size(in);
    for (std::uint32_t i = 0; i < count; ++i) {
        const clap_event_header_t* event = in->get(in, i);
        if (event->space_id == CLAP_CORE_EVENT_SPACE_ID && event->type == CLAP_EVENT_PARAM_VALUE) {
            const auto* param = reinterpret_cast<const clap_event_param_value_t*>(event);
            if (param->param_id == kGainParam) {
                p->gain = param->value;
            }
        }
    }
}

const clap_plugin_params_t kParams = {&params_count,         &params_get_info,      &params_get_value,
                                      &params_value_to_text, &params_text_to_value, &params_flush};

// ---- state --------------------------------------------------------------------------------------

bool CLAP_ABI state_save(const clap_plugin_t* plugin, const clap_ostream_t* stream) {
    std::array<std::uint8_t, 16> bytes{};
    std::memcpy(bytes.data(), &kStateMagic, 4);
    std::memcpy(bytes.data() + 4, &kStateVersion, 4);
    std::memcpy(bytes.data() + 8, &self(plugin)->gain, 8);
    // Written in two pieces to exercise the host's stream handling.
    return stream->write(stream, bytes.data(), 5) == 5 && stream->write(stream, bytes.data() + 5, 11) == 11;
}

bool CLAP_ABI state_load(const clap_plugin_t* plugin, const clap_istream_t* stream) {
    std::array<std::uint8_t, 17> bytes{};
    std::size_t total = 0;
    for (;;) {
        const std::int64_t got = stream->read(stream, bytes.data() + total, bytes.size() - total);
        if (got < 0) {
            return false;
        }
        if (got == 0) {
            break;
        }
        total += static_cast<std::size_t>(got);
        if (total == bytes.size()) {
            return false; // longer than a valid state
        }
    }
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    double gain = 0.0;
    if (total != 16) {
        return false;
    }
    std::memcpy(&magic, bytes.data(), 4);
    std::memcpy(&version, bytes.data() + 4, 4);
    std::memcpy(&gain, bytes.data() + 8, 8);
    if (magic != kStateMagic || version != kStateVersion || !(gain >= 0.0 && gain <= 4.0)) {
        return false;
    }
    self(plugin)->gain = gain;
    return true;
}

const clap_plugin_state_t kState = {&state_save, &state_load};

// ---- latency and tail ---------------------------------------------------------------------------

std::uint32_t CLAP_ABI latency_get(const clap_plugin_t* plugin) {
    return self(plugin)->latency;
}
const clap_plugin_latency_t kLatency = {&latency_get};

// ---- thread pool --------------------------------------------------------------------------------

void CLAP_ABI pool_exec(const clap_plugin_t* plugin, std::uint32_t task) {
    Plugin* p = self(plugin);
    p->expect_audio();
    const clap_process_t* process = p->process;
    const clap_audio_buffer_t& in = process->audio_inputs[0];
    const clap_audio_buffer_t& out = process->audio_outputs[0];
    if (task >= out.channel_count) {
        return;
    }
    const float* source = task < in.channel_count ? in.data32[task] : nullptr;
    float* dest = out.data32[task];
    for (std::uint32_t i = 0; i < process->frames_count; ++i) {
        dest[i] = (source != nullptr ? source[i] : 0.0f) * p->gains[i];
    }
}

const clap_plugin_thread_pool_t kThreadPool = {&pool_exec};

// ---- plugin -------------------------------------------------------------------------------------

bool CLAP_ABI plugin_init(const clap_plugin_t* plugin) {
    Plugin* p = self(plugin);
    p->thread_check = static_cast<const clap_host_thread_check_t*>(p->host->get_extension(p->host, CLAP_EXT_THREAD_CHECK));
    p->thread_pool = static_cast<const clap_host_thread_pool_t*>(p->host->get_extension(p->host, CLAP_EXT_THREAD_POOL));
    p->host_params = static_cast<const clap_host_params_t*>(p->host->get_extension(p->host, CLAP_EXT_PARAMS));
    p->host_state = static_cast<const clap_host_state_t*>(p->host->get_extension(p->host, CLAP_EXT_STATE));
    p->host_latency = static_cast<const clap_host_latency_t*>(p->host->get_extension(p->host, CLAP_EXT_LATENCY));
    p->expect_main();
    return true;
}

void CLAP_ABI plugin_destroy(const clap_plugin_t* plugin) {
#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
    Plugin* expected = self(plugin);
    (void)g_last.compare_exchange_strong(expected, nullptr);
#endif
    delete self(plugin);
}

bool CLAP_ABI plugin_activate(const clap_plugin_t* plugin, double sample_rate, std::uint32_t, std::uint32_t max_frames) {
    Plugin* p = self(plugin);
    p->expect_main();
    p->sample_rate = sample_rate;
    p->max_frames = max_frames;
    p->gains.assign(max_frames, 1.0f);
    p->active = true;
#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
    g_counts[0].fetch_add(1);
    // CLAP allows the latency to change only here, and the plugin then tells the host.
    if (const std::uint32_t wanted = g_wanted_latency.load(); wanted != p->latency) {
        p->latency = wanted;
        if (p->host_latency != nullptr) {
            p->host_latency->changed(p->host);
        }
    }
#endif
    return true;
}

void CLAP_ABI plugin_deactivate(const clap_plugin_t* plugin) {
    Plugin* p = self(plugin);
    p->expect_main();
    p->active = false;
#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
    g_counts[3].fetch_add(1);
#endif
}

bool CLAP_ABI plugin_start_processing(const clap_plugin_t* plugin) {
    self(plugin)->expect_audio();
    return true;
}

void CLAP_ABI plugin_stop_processing(const clap_plugin_t* plugin) {
    self(plugin)->expect_audio();
}

void CLAP_ABI plugin_reset(const clap_plugin_t* plugin) {
    Plugin* p = self(plugin);
    p->key = -1;
    p->level = 0.0f;
}

clap_process_status process_gain(Plugin* p, const clap_process_t* process) {
    const std::uint32_t frames = process->frames_count;
    const std::uint32_t events = process->in_events->size(process->in_events);
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < frames; ++i) {
        while (next < events) {
            const clap_event_header_t* event = process->in_events->get(process->in_events, next);
            if (event->time > i) {
                break;
            }
            if (event->space_id == CLAP_CORE_EVENT_SPACE_ID && event->type == CLAP_EVENT_PARAM_VALUE) {
                const auto* param = reinterpret_cast<const clap_event_param_value_t*>(event);
                if (param->param_id == kGainParam) {
                    p->gain = param->value;
                }
            }
            ++next;
        }
        p->gains[i] = static_cast<float>(p->gain);
    }
    if (process->audio_inputs_count < 1 || process->audio_outputs_count < 1) {
        return CLAP_PROCESS_ERROR;
    }
    p->process = process;
    const std::uint32_t channels = process->audio_outputs[0].channel_count;
    if (p->thread_pool == nullptr || !p->thread_pool->request_exec(p->host, channels)) {
        for (std::uint32_t c = 0; c < channels; ++c) {
            pool_exec(&p->clap, c);
        }
    }
    p->process = nullptr;
    return CLAP_PROCESS_CONTINUE;
}

clap_process_status process_synth(Plugin* p, const clap_process_t* process) {
    const std::uint32_t frames = process->frames_count;
    const std::uint32_t events = process->in_events->size(process->in_events);
    const clap_audio_buffer_t& out = process->audio_outputs[0];
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < frames; ++i) {
        while (next < events) {
            const clap_event_header_t* event = process->in_events->get(process->in_events, next);
            if (event->time > i) {
                break;
            }
#if defined(HP_TEST_RECORD_NOTES)
            if (event->space_id == CLAP_CORE_EVENT_SPACE_ID &&
                (event->type == CLAP_EVENT_NOTE_ON || event->type == CLAP_EVENT_NOTE_OFF ||
                 event->type == CLAP_EVENT_NOTE_CHOKE || event->type == CLAP_EVENT_NOTE_EXPRESSION)) {
                record_note(event);
            }
#endif
            if (event->space_id == CLAP_CORE_EVENT_SPACE_ID &&
                (event->type == CLAP_EVENT_NOTE_ON || event->type == CLAP_EVENT_NOTE_OFF)) {
                const auto* note = reinterpret_cast<const clap_event_note_t*>(event);
                if (event->type == CLAP_EVENT_NOTE_ON) {
                    p->key = note->key;
                    p->note_id = note->note_id;
                    p->level = static_cast<float>(note->velocity);
                } else if (note->key == p->key) {
                    clap_event_note_t end{};
                    end.header.size = sizeof end;
                    end.header.time = event->time;
                    end.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
                    end.header.type = CLAP_EVENT_NOTE_END;
                    end.note_id = p->note_id;
                    end.port_index = 0;
                    end.channel = note->channel;
                    end.key = p->key;
                    end.velocity = 0.0;
                    (void)process->out_events->try_push(process->out_events, &end.header);
                    p->key = -1;
                    p->level = 0.0f;
                }
            }
            ++next;
        }
        for (std::uint32_t c = 0; c < out.channel_count; ++c) {
            out.data32[c][i] = p->level;
        }
    }
    return p->key >= 0 ? CLAP_PROCESS_CONTINUE : CLAP_PROCESS_SLEEP;
}

clap_process_status CLAP_ABI plugin_process(const clap_plugin_t* plugin, const clap_process_t* process) {
    Plugin* p = self(plugin);
    p->expect_audio();
#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
    if (const unsigned bits = g_send_from_process.exchange(0); bits != 0) {
        send_requests(p, bits);
    }
#endif
    return p->instrument ? process_synth(p, process) : process_gain(p, process);
}

const void* CLAP_ABI plugin_get_extension(const clap_plugin_t* plugin, const char* id) {
    const bool instrument = self(plugin)->instrument;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) {
        return &kAudioPorts;
    }
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) {
        return instrument ? &kNotePorts : nullptr;
    }
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0) {
        return instrument ? nullptr : &kParams;
    }
    if (std::strcmp(id, CLAP_EXT_STATE) == 0) {
        return instrument ? nullptr : &kState;
    }
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0) {
        return &kLatency;
    }
    if (std::strcmp(id, CLAP_EXT_THREAD_POOL) == 0) {
        return instrument ? nullptr : &kThreadPool;
    }
    return nullptr;
}

void CLAP_ABI plugin_on_main_thread([[maybe_unused]] const clap_plugin_t* plugin) {
#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
    self(plugin)->expect_main();
    g_counts[2].fetch_add(1);
#endif
}

// ---- factory ------------------------------------------------------------------------------------

std::uint32_t CLAP_ABI factory_count(const clap_plugin_factory_t*) {
#if HP_TEST_VARIANT == HP_VARIANT_CRASH
    // Deliberate access violation.
    volatile int* volatile target = nullptr;
    *target = 1;
#endif
    return kDescriptorCount;
}

const clap_plugin_descriptor_t* CLAP_ABI factory_descriptor(const clap_plugin_factory_t*, std::uint32_t index) {
    return index < kDescriptorCount ? &kDescriptors[index] : nullptr;
}

const clap_plugin_t* CLAP_ABI factory_create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id) {
    if (host == nullptr || id == nullptr || !clap_version_is_compatible(host->clap_version)) {
        return nullptr;
    }
    for (std::uint32_t i = 0; i < kDescriptorCount; ++i) {
        if (std::strcmp(kDescriptors[i].id, id) != 0) {
            continue;
        }
        auto* p = new Plugin;
        p->host = host;
        p->instrument = std::strcmp(id, "org.handuphase.test.synth") == 0;
        p->clap.desc = &kDescriptors[i];
        p->clap.plugin_data = p;
        p->clap.init = &plugin_init;
        p->clap.destroy = &plugin_destroy;
        p->clap.activate = &plugin_activate;
        p->clap.deactivate = &plugin_deactivate;
        p->clap.start_processing = &plugin_start_processing;
        p->clap.stop_processing = &plugin_stop_processing;
        p->clap.reset = &plugin_reset;
        p->clap.process = &plugin_process;
        p->clap.get_extension = &plugin_get_extension;
        p->clap.on_main_thread = &plugin_on_main_thread;
#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
        g_last.store(p);
#endif
        return &p->clap;
    }
    return nullptr;
}

const clap_plugin_factory_t kFactory = {&factory_count, &factory_descriptor, &factory_create};

// ---- entry --------------------------------------------------------------------------------------

bool CLAP_ABI entry_init(const char*) {
#if HP_TEST_VARIANT == HP_VARIANT_HANG
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
#elif HP_TEST_VARIANT == HP_VARIANT_SLOW
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
#elif HP_TEST_VARIANT == HP_VARIANT_INITFAIL
    return false;
#elif HP_TEST_VARIANT == HP_VARIANT_NEEDSDEP
    g_description = std::string("dep:") + hp_test_dep_marker();
    kDescriptors[0].description = g_description.c_str();
#endif
#if HP_TEST_VARIANT != HP_VARIANT_INITFAIL && HP_TEST_VARIANT != HP_VARIANT_HANG
    g_init_count.fetch_add(1);
    return true;
#endif
}

void CLAP_ABI entry_deinit() {
    g_init_count.fetch_sub(1);
}

const void* CLAP_ABI entry_get_factory(const char* id) {
    return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr;
}

} // namespace

#if HP_TEST_VARIANT == HP_VARIANT_BADVERSION
#define HP_TEST_ENTRY_VERSION {0, 9, 0}
#else
#define HP_TEST_ENTRY_VERSION CLAP_VERSION
#endif

#if HP_TEST_VARIANT == HP_VARIANT_REQUESTS
// Test controls for the most recently created plugin of this variant.
extern "C" void hp_test_requests_send(unsigned bits) {
    if (Plugin* p = g_last.load(); p != nullptr) {
        send_requests(p, bits);
    }
}
extern "C" void hp_test_requests_send_from_process(unsigned bits) {
    g_send_from_process.store(bits);
}
extern "C" void hp_test_requests_set_latency(std::uint32_t latency) {
    g_wanted_latency.store(latency);
}
/// 0 activations, 1 flushes, 2 main-thread callbacks, 3 deactivations.
extern "C" unsigned hp_test_requests_count(unsigned which) {
    return which < 4 ? g_counts[which].load() : 0u;
}
#endif

#if defined(HP_TEST_RECORD_NOTES)
// Test controls of the static good variant: the note events the synth received, in order.
extern "C" void hp_test_good_seen_clear() {
    g_seen_count.store(0);
}
extern "C" unsigned hp_test_good_seen_count() {
    return g_seen_count.load();
}
/// Fields of received event `index`: CLAP event type, note id, port, channel, key.
extern "C" bool hp_test_good_seen(unsigned index, unsigned* type, std::int32_t* note_id, std::int32_t* port,
                                  std::int32_t* channel, std::int32_t* key) {
    if (index >= g_seen_count.load()) {
        return false;
    }
    const SeenNote& seen = g_seen[index];
    *type = seen.type;
    *note_id = seen.note_id;
    *port = seen.port;
    *channel = seen.channel;
    *key = seen.key;
    return true;
}
#endif

#if defined(HP_TEST_STATIC)
extern "C" const clap_plugin_entry_t HP_TEST_ENTRY_NAME = {HP_TEST_ENTRY_VERSION, &entry_init, &entry_deinit,
                                                           &entry_get_factory};
#else
extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {HP_TEST_ENTRY_VERSION, &entry_init, &entry_deinit,
                                                               &entry_get_factory};
#endif
