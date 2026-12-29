// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the CLAP adapter against the in-tree test plugins, linked in statically so that the
// tests run on every platform without loading modules from disk.

#include "hp/engine/engine.hpp"
#include "hp/engine/graph_controller.hpp"
#include "hp/engine/worker_pool.hpp"
#include "hp/plugin_api/placeholder.hpp"
#include "hp/plugin_api/plugin_host.hpp"
#include "hp/plugin_api/plugin_node.hpp"
#include "hp/plugin_clap/clap.hpp"
#include "hp/rtcheck/rtcheck.hpp"

#include <clap/clap.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern "C" const clap_plugin_entry_t hp_test_good_entry;
extern "C" const clap_plugin_entry_t hp_test_badversion_entry;
extern "C" const clap_plugin_entry_t hp_test_initfail_entry;
extern "C" const clap_plugin_entry_t hp_test_requests_entry;
// Controls of the requests variant (tests/plugins/test_plugins.cpp).
extern "C" void hp_test_requests_send(unsigned bits);
extern "C" void hp_test_requests_send_from_process(unsigned bits);
extern "C" void hp_test_requests_set_latency(std::uint32_t latency);
extern "C" unsigned hp_test_requests_count(unsigned which);

using namespace hp;
using hp::plugin_clap::ClapModule;
using hp::plugin_clap::HostOptions;

namespace {

constexpr const char* kGainId = "org.handuphase.test.gain";
constexpr const char* kSynthId = "org.handuphase.test.synth";
constexpr std::uint32_t kGainParam = 1;
constexpr std::uint32_t kThreadErrorsParam = 2;

std::shared_ptr<ClapModule> open_good() {
    std::string error;
    auto module = ClapModule::open(&hp_test_good_entry, "/static/good.clap", nullptr, error);
    REQUIRE(module != nullptr);
    INFO(error);
    return module;
}

std::unique_ptr<plugin::PluginInstance> create(const std::shared_ptr<ClapModule>& module, const char* id,
                                               const HostOptions& options = {}) {
    std::string error;
    auto instance = module->create(id, options, error);
    INFO(error);
    REQUIRE(instance != nullptr);
    return instance;
}

struct Buffers {
    Buffers(std::uint32_t channels, std::uint32_t frames, float value) : rows(channels) {
        for (auto& row : rows) {
            row.assign(frames, value);
        }
        for (auto& row : rows) {
            pointers.push_back(row.data());
        }
    }
    [[nodiscard]] plugin::AudioBus bus() const { return {pointers.data(), static_cast<std::uint32_t>(pointers.size())}; }
    std::vector<std::vector<float>> rows;
    std::vector<float*> pointers;
};

/// Runs `work` on a new thread (the plugin's "audio thread") and waits for it. Catch2 assertions
/// are made on the test thread only, so `work` stores what it saw for the caller to check.
template <class F>
void on_audio_thread(F&& work) {
    std::thread thread(std::forward<F>(work));
    thread.join();
}

double thread_errors(const plugin::PluginInstance& instance) {
    const auto value = instance.param_value(kThreadErrorsParam);
    REQUIRE(value.has_value());
    return *value;
}

} // namespace

TEST_CASE("a module reports its plugins", "[clap]") {
    const auto module = open_good();
    REQUIRE(module->descriptors().size() == 2);
    CHECK(module->descriptors()[0].id == kGainId);
    CHECK(module->descriptors()[0].vendor == "handuPHASE tests");
    CHECK(module->descriptors()[1].id == kSynthId);
    CHECK(module->descriptors()[1].features == std::vector<std::string>{"instrument", "stereo"});

    std::string error;
    CHECK(module->create("org.handuphase.test.none", {}, error) == nullptr);
    CHECK_FALSE(error.empty());
}

TEST_CASE("entries with a bad version or a failing init are refused", "[clap]") {
    std::string error;
    CHECK(ClapModule::open(&hp_test_badversion_entry, "/static/badversion.clap", nullptr, error) == nullptr);
    CHECK_FALSE(error.empty());
    error.clear();
    CHECK(ClapModule::open(&hp_test_initfail_entry, "/static/initfail.clap", nullptr, error) == nullptr);
    CHECK_FALSE(error.empty());

    const auto bad = plugin_clap::describe_entry(&hp_test_badversion_entry, "/static/badversion.clap");
    CHECK(bad.result == scan::ProbeResult::IncompatibleVersion);
    const auto fail = plugin_clap::describe_entry(&hp_test_initfail_entry, "/static/initfail.clap");
    CHECK(fail.result == scan::ProbeResult::InitFailed);
    CHECK(plugin_clap::describe_entry(nullptr, "/x.clap").result == scan::ProbeResult::NoEntry);
}

TEST_CASE("describe_entry reads what the scanner reports", "[clap]") {
    const auto described = plugin_clap::describe_entry(&hp_test_good_entry, "/static/good.clap");
    REQUIRE(described.result == scan::ProbeResult::Ok);
    REQUIRE(described.plugins.size() == 2);
    const scan::PluginInfo& gain = described.plugins[0];
    CHECK(gain.descriptor.id == kGainId);
    CHECK(gain.layout.inputs == std::vector<std::uint32_t>{2});
    CHECK(gain.layout.outputs == std::vector<std::uint32_t>{2});
    CHECK((gain.flags & scan::kInfoInstantiated) != 0);
    CHECK((gain.flags & scan::kInfoHasState) != 0);
    CHECK((gain.flags & scan::kInfoHasParams) != 0);
    const scan::PluginInfo& synth = described.plugins[1];
    CHECK(synth.layout.inputs.empty());
    CHECK(synth.layout.outputs == std::vector<std::uint32_t>{2});
    CHECK((synth.flags & scan::kInfoHasNotePorts) != 0);
    CHECK(gain.format_major == CLAP_VERSION_MAJOR);
}

TEST_CASE("a gain plugin processes with sample-accurate parameter events", "[clap]") {
    const auto module = open_good();
    auto gain = create(module, kGainId);
    CHECK(gain->format() == plugin::Format::Clap);
    CHECK(gain->audio_layout() == plugin::AudioLayout{{2}, {2}});
    REQUIRE(gain->param_count() == 2);
    const auto info = gain->param_info(0);
    REQUIRE(info);
    CHECK(info->id == kGainParam);
    CHECK(info->name == "Gain");
    CHECK(info->max_value == 4.0);
    const auto diagnostics = gain->param_info(1);
    REQUIRE(diagnostics);
    CHECK((diagnostics->flags & plugin::kParamReadOnly) != 0);
    CHECK((diagnostics->flags & plugin::kParamHidden) != 0);
    CHECK_FALSE(gain->param_info(2));

    REQUIRE(gain->activate(48000.0, 1, 256));
    // Real-time calls run on another thread, which is what the plugin checks.
    Buffers out(2, 64, -1.0f);
    bool started = false;
    plugin::ProcessStatus status = plugin::ProcessStatus::Error;
    on_audio_thread([&] {
        started = gain->start_processing();
        const Buffers in(2, 64, 1.0f);
        const plugin::AudioBus inputs[] = {in.bus()};
        const plugin::AudioBus outputs[] = {out.bus()};
        const plugin::Event events[] = {plugin::Event::param(16, kGainParam, 2.0),
                                        plugin::Event::param(40, kGainParam, 0.5)};
        plugin::ProcessContext context;
        context.frames = 64;
        context.steady_time = 0;
        context.inputs = inputs;
        context.outputs = outputs;
        context.in_events = events;
        status = gain->process(context);
        gain->stop_processing();
    });
    REQUIRE(started);
    CHECK(status == plugin::ProcessStatus::Continue);
    for (std::uint32_t c = 0; c < 2; ++c) {
        CHECK(out.rows[c][15] == 1.0f);
        CHECK(out.rows[c][16] == 2.0f);
        CHECK(out.rows[c][39] == 2.0f);
        CHECK(out.rows[c][40] == 0.5f);
        CHECK(out.rows[c][63] == 0.5f);
    }
    CHECK(gain->param_value(kGainParam) == 0.5);
    gain->deactivate();
    CHECK(thread_errors(*gain) == 0.0);
}

TEST_CASE("plugin state round-trips and bad state is refused", "[clap]") {
    const auto module = open_good();
    auto gain = create(module, kGainId);
    REQUIRE(gain->activate(48000.0, 1, 64));
    on_audio_thread([&] {
        const Buffers in(2, 8, 1.0f);
        Buffers out(2, 8, 0.0f);
        const plugin::AudioBus inputs[] = {in.bus()};
        const plugin::AudioBus outputs[] = {out.bus()};
        const plugin::Event events[] = {plugin::Event::param(0, kGainParam, 3.25)};
        plugin::ProcessContext context;
        context.frames = 8;
        context.inputs = inputs;
        context.outputs = outputs;
        context.in_events = events;
        if (gain->start_processing()) {
            (void)gain->process(context);
            gain->stop_processing();
        }
    });
    gain->deactivate();

    std::vector<std::byte> state;
    REQUIRE(gain->save_state(state));
    CHECK(state.size() == 16);

    auto other = create(module, kGainId);
    REQUIRE(other->load_state(state));
    CHECK(other->param_value(kGainParam) == 3.25);

    std::vector<std::byte> truncated(state.begin(), state.begin() + 10);
    CHECK_FALSE(other->load_state(truncated));
    std::vector<std::byte> longer = state;
    longer.push_back(std::byte{0});
    CHECK_FALSE(other->load_state(longer));

    // A rejected state leaves a placeholder that keeps the bytes (and the reference) unchanged.
    plugin::PluginReference reference;
    reference.format = plugin::Format::Clap;
    reference.descriptor.id = kGainId;
    reference.layout = {{2}, {2}};
    reference.state = truncated;
    plugin::Instantiation result =
        plugin::instantiate(reference, [&](const plugin::PluginReference& ref, plugin::PlaceholderReason& reason,
                                           std::string& error) -> std::unique_ptr<plugin::PluginInstance> {
            reason = plugin::PlaceholderReason::LoadFailed;
            return module->create(ref.descriptor.id, {}, error);
        });
    CHECK(result.placeholder);
    CHECK(result.reason == plugin::PlaceholderReason::StateRejected);
    std::vector<std::byte> kept;
    REQUIRE(result.instance->save_state(kept));
    CHECK(kept == truncated);
    CHECK(thread_errors(*other) == 0.0);
}

TEST_CASE("a synth answers note events at their sample offsets and sends note ends", "[clap]") {
    const auto module = open_good();
    auto synth = create(module, kSynthId);
    REQUIRE(synth->activate(48000.0, 1, 64));
    plugin::EventBuffer out_events(16);
    Buffers out(2, 64, -1.0f);
    bool started = false;
    on_audio_thread([&] {
        const plugin::AudioBus outputs[] = {out.bus()};
        const plugin::Event events[] = {plugin::Event::note_on(10, 60, 0.75, 0, 5),
                                        plugin::Event::note_off(50, 60, 0.0, 0, 5)};
        plugin::ProcessContext context;
        context.frames = 64;
        context.outputs = outputs;
        context.in_events = events;
        context.out_events = &out_events;
        started = synth->start_processing();
        (void)synth->process(context);
        synth->stop_processing();
    });
    REQUIRE(started);
    for (std::uint32_t c = 0; c < 2; ++c) {
        CHECK(out.rows[c][9] == 0.0f);
        CHECK(out.rows[c][10] == 0.75f);
        CHECK(out.rows[c][49] == 0.75f);
        CHECK(out.rows[c][50] == 0.0f);
    }
    synth->deactivate();
    REQUIRE(out_events.size() == 1);
    const plugin::Event& end = out_events.events()[0];
    CHECK(end.type == plugin::EventType::NoteEnd);
    CHECK(end.time == 50);
    CHECK(end.key == 60);
    CHECK(end.note_id == 5);
}

TEST_CASE("plugin thread-pool tasks run on the host pool", "[clap][threads]") {
    const auto module = open_good();
    engine::PortableWorkerPool pool(3);
    HostOptions options;
    options.task_pool = &pool;
    auto owned = create(module, kGainId, options);
    plugin::PluginInstance* gain = owned.get();
    plugin::PluginNode node(std::move(owned));

    node.prepare(48000.0, 128, 2); // main thread
    REQUIRE(node.set_param(kGainParam, 1.5));
    std::vector<float> in_a(128, 1.0f);
    std::vector<float> in_b(128, -1.0f);
    std::vector<float> out_a(128, 0.0f);
    std::vector<float> out_b(128, 0.0f);
    on_audio_thread([&] {
        const float* in[] = {in_a.data(), in_b.data()};
        float* out[] = {out_a.data(), out_b.data()};
        for (int block = 0; block < 50; ++block) {
            node.process(engine::BlockContext{128, block * 128, 48000.0}, in, out, 2);
        }
    });
    CHECK(out_a[127] == 1.5f);
    CHECK(out_b[0] == -1.5f);
    // A block whose request finds a helper still leaving the previous job runs its tasks
    // serially without calling the pool, so not every block reaches run().
    CHECK(pool.runs() >= 1);
    CHECK(pool.runs() <= 50);
    CHECK(thread_errors(*gain) == 0.0);
}

namespace stall {
std::atomic<bool> armed{false};
std::atomic<bool> stalled{false};
std::atomic<bool> release{false};
// on_join hook: the first helper to join while armed stays inside the run until released, as a
// pre-empted helper would.
void on_join(unsigned, std::uint32_t, void*) noexcept {
    if (armed.exchange(false)) {
        stalled.store(true);
        while (!release.load()) {
            std::this_thread::yield();
        }
    }
}
} // namespace stall

TEST_CASE("a helper stuck in an earlier task job does not stall request_exec", "[clap][threads]") {
    stall::armed = true;
    stall::stalled = false;
    stall::release = false;
    engine::WorkerHooks hooks;
    hooks.on_join = &stall::on_join;
    engine::PortableWorkerPool pool(2, hooks);
    HostOptions options;
    options.task_pool = &pool;
    {
        auto owned = create(open_good(), kGainId, options);
        plugin::PluginInstance* gain = owned.get();
        plugin::PluginNode node(std::move(owned));
        node.prepare(48000.0, 64, 2);
        REQUIRE(node.set_param(kGainParam, 2.0));

        std::vector<float> in_a(64, 1.0f);
        std::vector<float> in_b(64, -0.5f);
        std::vector<float> out_a(64, 0.0f);
        std::vector<float> out_b(64, 0.0f);
        bool saw_stall = false;
        std::uint64_t runs_during_stall = 0;
        bool outputs_ok = true;
        on_audio_thread([&] {
            const float* in[] = {in_a.data(), in_b.data()};
            float* out[] = {out_a.data(), out_b.data()};
            std::int64_t time = 0;
            // Until a helper is stuck (bounded: a helper joins within a few blocks).
            for (int block = 0; block < 100000 && !stall::stalled.load(); ++block, time += 64) {
                node.process(engine::BlockContext{64, time, 48000.0}, in, out, 2);
            }
            saw_stall = stall::stalled.load();
            const std::uint64_t before = pool.runs();
            for (int block = 0; block < 20; ++block, time += 64) {
                std::fill(out_a.begin(), out_a.end(), 0.0f);
                std::fill(out_b.begin(), out_b.end(), 0.0f);
                node.process(engine::BlockContext{64, time, 48000.0}, in, out, 2);
                outputs_ok = outputs_ok && out_a[0] == 2.0f && out_a[63] == 2.0f && out_b[0] == -1.0f &&
                             out_b[63] == -1.0f;
            }
            runs_during_stall = pool.runs() - before;
        });
        CHECK(saw_stall);
        CHECK(outputs_ok);
        CHECK(runs_during_stall == 0); // every request ran serially while the helper was stuck
        CHECK(thread_errors(*gain) == 0.0);
        stall::release = true;
        // The instance's destructor waits for the released helper to leave the job.
    }
    CHECK(pool.helpers_idle());
}

TEST_CASE("processing through the adapter does not allocate", "[clap][rtcheck]") {
    if ((rtcheck::active_layers() & rtcheck::kLayerOperatorNew) == 0) {
        SKIP("the operator-new interception layer is not linked into this build");
    }
    const auto module = open_good();
    auto gain = create(module, kGainId);
    auto synth = create(module, kSynthId);
    REQUIRE(gain->activate(48000.0, 1, 256));
    REQUIRE(synth->activate(48000.0, 1, 256));
    REQUIRE(gain->start_processing());
    REQUIRE(synth->start_processing());

    Buffers in(2, 256, 0.25f);
    Buffers out(2, 256, 0.0f);
    const plugin::AudioBus inputs[] = {in.bus()};
    const plugin::AudioBus outputs[] = {out.bus()};
    std::vector<plugin::Event> events;
    for (std::uint32_t i = 0; i < 64; ++i) {
        events.push_back(i % 2 == 0 ? plugin::Event::note_on(i * 4, 60, 0.5) : plugin::Event::note_off(i * 4, 60));
    }
    plugin::EventBuffer out_events(128);
    plugin::Transport transport;
    transport.playing = true;

    rtcheck::reset();
    {
        const rtcheck::ScopedRealtime realtime;
        for (int block = 0; block < 20; ++block) {
            plugin::ProcessContext context;
            context.frames = 256;
            context.steady_time = block * 256;
            context.inputs = inputs;
            context.outputs = outputs;
            context.in_events = events;
            context.out_events = &out_events;
            context.transport = &transport;
            out_events.clear();
            (void)gain->process(context);
            (void)synth->process(context);
        }
    }
    CHECK(rtcheck::violation_count() == 0);
    rtcheck::reset();
    gain->stop_processing();
    synth->stop_processing();
    gain->deactivate();
    synth->deactivate();
}

TEST_CASE("instances keep their module alive", "[clap]") {
    std::weak_ptr<ClapModule> weak;
    std::unique_ptr<plugin::PluginInstance> instance;
    {
        const auto module = open_good();
        weak = module;
        instance = create(module, kGainId);
    }
    CHECK_FALSE(weak.expired());
    instance.reset();
    CHECK(weak.expired());
}

TEST_CASE("a note-on without a concrete port, channel or key is not passed on", "[clap]") {
    const auto module = open_good();
    auto synth = create(module, kSynthId);
    REQUIRE(synth->activate(48000.0, 1, 64));
    plugin::Event wildcard_port = plugin::Event::note_on(0, 60, 0.5);
    wildcard_port.port = -1;
    const plugin::Event invalid[] = {plugin::Event::note_on(0, -1, 0.5), plugin::Event::note_on(0, 60, 0.5, -1),
                                     wildcard_port, plugin::Event::note_on(0, 128, 0.5),
                                     plugin::Event::note_on(0, 60, 0.5, 16)};
    // A valid note-on with no note id (-1) still sounds.
    const plugin::Event valid[] = {plugin::Event::note_on(8, 60, 0.25)};
    Buffers silent(2, 64, -1.0f);
    Buffers sounding(2, 64, -1.0f);
    on_audio_thread([&] {
        if (!synth->start_processing()) {
            return;
        }
        for (auto [events, out] : {std::pair{std::span<const plugin::Event>(invalid), &silent},
                                   std::pair{std::span<const plugin::Event>(valid), &sounding}}) {
            const plugin::AudioBus outputs[] = {out->bus()};
            plugin::ProcessContext context;
            context.frames = 64;
            context.outputs = outputs;
            context.in_events = events;
            (void)synth->process(context);
        }
        synth->stop_processing();
    });
    synth->deactivate();
    for (std::uint32_t c = 0; c < 2; ++c) {
        CHECK(std::all_of(silent.rows[c].begin(), silent.rows[c].end(), [](float v) { return v == 0.0f; }));
        CHECK(sounding.rows[c][7] == 0.0f);
        CHECK(sounding.rows[c][8] == 0.25f);
    }
}

namespace requests {

constexpr const char* kId = "org.handuphase.test.requests";
constexpr unsigned kRestart = 1u << 0;
constexpr unsigned kProcess = 1u << 1;
constexpr unsigned kCallback = 1u << 2;
constexpr unsigned kParamsRescan = 1u << 3;
constexpr unsigned kParamsFlush = 1u << 4;
constexpr unsigned kStateDirty = 1u << 5;
constexpr unsigned kLatencyChanged = 1u << 6;
constexpr unsigned kActivations = 0;
constexpr unsigned kFlushes = 1;
constexpr unsigned kCallbacks = 2;

/// One block of silence on another thread (the plugin's audio thread).
void process_block(plugin::PluginInstance& instance) {
    on_audio_thread([&] {
        Buffers in(2, 64, 0.0f);
        Buffers out(2, 64, 0.0f);
        const plugin::AudioBus inputs[] = {in.bus()};
        const plugin::AudioBus outputs[] = {out.bus()};
        plugin::ProcessContext context;
        context.frames = 64;
        context.inputs = inputs;
        context.outputs = outputs;
        if (instance.start_processing()) {
            (void)instance.process(context);
            instance.stop_processing();
        }
    });
}

} // namespace requests

TEST_CASE("host requests are handled on the main thread and reported to the host once", "[clap][requests]") {
    std::string error;
    const auto module = ClapModule::open(&hp_test_requests_entry, "/static/requests.clap", nullptr, error);
    INFO(error);
    REQUIRE(module != nullptr);
    hp_test_requests_set_latency(0);
    auto instance = create(module, requests::kId);
    CHECK(instance->main_thread_tick() == 0);

    SECTION("a main-thread callback runs on the next tick") {
        const unsigned before = hp_test_requests_count(requests::kCallbacks);
        hp_test_requests_send(requests::kCallback);
        CHECK(instance->main_thread_tick() == 0);
        CHECK(hp_test_requests_count(requests::kCallbacks) == before + 1);
        CHECK(instance->main_thread_tick() == 0);
        CHECK(hp_test_requests_count(requests::kCallbacks) == before + 1);
    }
    SECTION("process, rescan and dirty-state requests go to the host") {
        hp_test_requests_send(requests::kProcess | requests::kParamsRescan | requests::kStateDirty);
        CHECK(instance->main_thread_tick() ==
              (plugin::kHostRequestProcess | plugin::kHostRequestParamsRescan | plugin::kHostRequestStateDirty));
        CHECK(instance->main_thread_tick() == 0);
    }
    SECTION("requests made on the audio thread are handled on the main thread") {
        REQUIRE(instance->activate(48000.0, 1, 64));
        const unsigned before = hp_test_requests_count(requests::kCallbacks);
        hp_test_requests_send_from_process(requests::kCallback | requests::kStateDirty);
        requests::process_block(*instance);
        CHECK(instance->main_thread_tick() == plugin::kHostRequestStateDirty);
        CHECK(hp_test_requests_count(requests::kCallbacks) == before + 1);
        instance->deactivate();
    }
    SECTION("an inactive plugin's parameters are flushed on the main thread") {
        const unsigned before = hp_test_requests_count(requests::kFlushes);
        hp_test_requests_send(requests::kParamsFlush);
        // The plugin reports a parameter value from the flush, so its values may have changed.
        CHECK(instance->main_thread_tick() == plugin::kHostRequestParamsRescan);
        CHECK(hp_test_requests_count(requests::kFlushes) == before + 1);
        CHECK(instance->main_thread_tick() == 0);
        CHECK(hp_test_requests_count(requests::kFlushes) == before + 1);
    }
    SECTION("an active plugin's flush request asks the host for processing instead") {
        REQUIRE(instance->activate(48000.0, 1, 64));
        const unsigned before = hp_test_requests_count(requests::kFlushes);
        hp_test_requests_send(requests::kParamsFlush);
        CHECK(instance->main_thread_tick() == plugin::kHostRequestProcess);
        CHECK(hp_test_requests_count(requests::kFlushes) == before);
        instance->deactivate();
    }
    SECTION("a restart is reported, and an activation satisfies it") {
        // Inactive too: the host's restart is the activation the plugin asks for (an inactive
        // plugin in a host is one whose activation failed, and nothing else would retry it).
        hp_test_requests_send(requests::kRestart);
        CHECK(instance->main_thread_tick() == plugin::kHostRequestRestart);
        CHECK(instance->main_thread_tick() == 0);

        REQUIRE(instance->activate(48000.0, 1, 64));
        CHECK(instance->latency() == 0);
        CHECK(instance->main_thread_tick() == 0);
        hp_test_requests_set_latency(64);
        hp_test_requests_send_from_process(requests::kRestart);
        requests::process_block(*instance);
        CHECK(instance->main_thread_tick() == plugin::kHostRequestRestart);
        CHECK(instance->main_thread_tick() == 0);

        // The host restarts the plugin, which changes its latency inside activate().
        const unsigned activations = hp_test_requests_count(requests::kActivations);
        instance->deactivate();
        REQUIRE(instance->activate(48000.0, 1, 64));
        CHECK(hp_test_requests_count(requests::kActivations) == activations + 1);
        CHECK(instance->main_thread_tick() == plugin::kHostRequestLatency);
        CHECK(instance->latency() == 64);

        // A request still pending when the host reactivates is satisfied by that activation.
        hp_test_requests_send(requests::kRestart);
        instance->deactivate();
        REQUIRE(instance->activate(48000.0, 1, 64));
        CHECK(instance->main_thread_tick() == 0);
        instance->deactivate();
    }
    SECTION("a latency change outside activate() is reported too") {
        hp_test_requests_send(requests::kLatencyChanged);
        CHECK(instance->main_thread_tick() == plugin::kHostRequestLatency);
    }
    CHECK(thread_errors(*instance) == 0.0);
    hp_test_requests_set_latency(0);
}

// ---- host side of the requests, with the engine running ------------------------------------------

namespace hosting {

struct Listener final : plugin::IPluginHostListener {
    int dirty = 0;
    int params_changed = 0;
    std::vector<std::uint32_t> latencies;
    std::vector<bool> restarted;
    void plugin_state_dirty(engine::NodeId) override { ++dirty; }
    void plugin_params_changed(engine::NodeId) override { ++params_changed; }
    void plugin_latency_changed(engine::NodeId, std::uint32_t samples) override { latencies.push_back(samples); }
    void plugin_restarted(engine::NodeId, bool active) override { restarted.push_back(active); }
};

/// Renders 64-frame blocks of the engine on its own thread until destroyed.
class AudioThread {
public:
    explicit AudioThread(engine::Engine& engine) : engine_(engine), thread_([this] { run(); }) {}
    ~AudioThread() {
        stop_.store(true);
        thread_.join();
    }
    AudioThread(const AudioThread&) = delete;
    AudioThread& operator=(const AudioThread&) = delete;
    AudioThread(AudioThread&&) = delete;
    AudioThread& operator=(AudioThread&&) = delete;

    [[nodiscard]] std::uint64_t blocks() const noexcept { return blocks_.load(); }
    void wait_blocks(std::uint64_t count) const {
        const std::uint64_t target = blocks() + count;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (blocks() < target && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
    }

private:
    void run() {
        std::vector<float> left(64);
        std::vector<float> right(64);
        float* out[] = {left.data(), right.data()};
        std::int64_t time = 0;
        while (!stop_.load()) {
            engine_.process(engine::BlockContext{64, time, 48000.0}, out, 2);
            time += 64;
            blocks_.fetch_add(1);
        }
    }

    engine::Engine& engine_;
    std::atomic<bool> stop_{false};
    std::atomic<std::uint64_t> blocks_{0};
    std::thread thread_;
};

template <class Tick, class Done>
bool tick_until(Tick&& tick, Done&& done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

} // namespace hosting

TEST_CASE("the host carries out a CLAP plugin's requests while the engine renders", "[clap][requests][threads]") {
    std::string error;
    const auto module = ClapModule::open(&hp_test_requests_entry, "/static/requests.clap", nullptr, error);
    INFO(error);
    REQUIRE(module != nullptr);
    hp_test_requests_set_latency(0);

    engine::Engine eng;
    engine::GraphController graph(eng, engine::GraphFormat{48000.0, 64, 2});
    hosting::Listener listener;
    plugin::PluginHost host(graph, &listener);
    auto owned = create(module, requests::kId);
    const plugin::PluginInstance* instance = owned.get();
    auto node = std::make_shared<plugin::PluginNode>(std::move(owned));
    REQUIRE(host.add_plugin(1, node, "requests"));
    REQUIRE(node->active());
    CHECK(node->params().size() == 2);
    graph.set_output(1);
    REQUIRE(graph.commit());

    {
        hosting::AudioThread audio(eng);
        audio.wait_blocks(4);

        SECTION("a restart requested from process() changes the latency and the plan") {
            const unsigned activations = hp_test_requests_count(requests::kActivations);
            const unsigned deactivations = hp_test_requests_count(3);
            hp_test_requests_set_latency(64);
            hp_test_requests_send_from_process(requests::kRestart);
            REQUIRE(hosting::tick_until([&] { (void)host.tick(); }, [&] { return !listener.restarted.empty(); }));
            CHECK(listener.restarted == std::vector<bool>{true});
            CHECK(hp_test_requests_count(requests::kActivations) == activations + 1);
            CHECK(hp_test_requests_count(3) == deactivations + 1);
            CHECK(listener.latencies == std::vector<std::uint32_t>{64});
            CHECK(node->latency_samples() == 64);
            audio.wait_blocks(4);
            CHECK(eng.plan_latency_seen() == 64);
            // The plugin's own latency report from activate() changes nothing more.
            (void)host.tick();
            CHECK(listener.latencies.size() == 1);
        }
        SECTION("state, parameter and callback requests from the audio thread") {
            const unsigned callbacks = hp_test_requests_count(requests::kCallbacks);
            hp_test_requests_send_from_process(requests::kCallback | requests::kStateDirty | requests::kParamsRescan);
            // The plugin sets the three flags one after another on the audio thread, so one tick
            // may see some of them and the next tick the rest.
            REQUIRE(hosting::tick_until([&] { (void)host.tick(); }, [&] {
                return listener.dirty == 1 && listener.params_changed == 1 &&
                       hp_test_requests_count(requests::kCallbacks) == callbacks + 1;
            }));
            (void)host.tick();
            CHECK(listener.dirty == 1); // each request is carried out once
            CHECK(listener.params_changed == 1);
            CHECK(hp_test_requests_count(requests::kCallbacks) == callbacks + 1);
        }
        SECTION("an active plugin's flush happens in its next process() call") {
            const unsigned flushes = hp_test_requests_count(requests::kFlushes);
            hp_test_requests_send(requests::kParamsFlush);
            (void)host.tick();
            CHECK(host.stats().process_requests == 1);
            CHECK_FALSE(graph.restart_pending(1));
            CHECK(hp_test_requests_count(requests::kFlushes) == flushes); // processed, not flushed
        }
    }
    CHECK(thread_errors(*instance) == 0.0);
    hp_test_requests_set_latency(0);
}

// ---- note ids -----------------------------------------------------------------------------------

extern "C" void hp_test_good_seen_clear();
extern "C" unsigned hp_test_good_seen_count();
extern "C" bool hp_test_good_seen(unsigned index, unsigned* type, std::int32_t* note_id, std::int32_t* port,
                                  std::int32_t* channel, std::int32_t* key);

namespace notes {

struct Seen {
    unsigned type = 0;
    std::int32_t note_id = 0;
    std::int32_t port = 0;
    std::int32_t channel = 0;
    std::int32_t key = 0;
};

std::vector<Seen> seen() {
    std::vector<Seen> out;
    for (unsigned i = 0; i < hp_test_good_seen_count(); ++i) {
        Seen s;
        REQUIRE(hp_test_good_seen(i, &s.type, &s.note_id, &s.port, &s.channel, &s.key));
        out.push_back(s);
    }
    return out;
}

/// Processes each list of events as one 64-frame block on another thread; returns the output
/// events of all blocks.
std::vector<plugin::Event> run(plugin::PluginInstance& synth, const std::vector<std::vector<plugin::Event>>& blocks) {
    plugin::EventBuffer out_events(64);
    std::vector<plugin::Event> all;
    on_audio_thread([&] {
        if (!synth.start_processing()) {
            return;
        }
        for (const auto& events : blocks) {
            Buffers out(2, 64, 0.0f);
            const plugin::AudioBus outputs[] = {out.bus()};
            plugin::ProcessContext context;
            context.frames = 64;
            context.outputs = outputs;
            context.in_events = events;
            context.out_events = &out_events;
            out_events.clear();
            (void)synth.process(context);
            for (const plugin::Event& e : out_events.events()) {
                all.push_back(e);
            }
        }
        synth.stop_processing();
    });
    return all;
}

bool concrete(const Seen& s) {
    return s.note_id >= 0 && s.port >= 0 && s.channel >= 0 && s.key >= 0;
}

} // namespace notes

TEST_CASE("note-ons without an id get a concrete one that note-offs and note ends correlate with", "[clap][notes]") {
    const auto module = open_good();
    auto synth = create(module, kSynthId);
    REQUIRE(synth->activate(48000.0, 1, 64));
    hp_test_good_seen_clear();

    SECTION("an id is generated and translated back in the note end") {
        const auto out = notes::run(*synth, {{plugin::Event::note_on(4, 60, 0.5)}, {plugin::Event::note_off(9, 60)}});
        const auto seen = notes::seen();
        REQUIRE(seen.size() == 2);
        CHECK(seen[0].type == CLAP_EVENT_NOTE_ON);
        CHECK(seen[0].note_id >= 0);
        CHECK(seen[1].type == CLAP_EVENT_NOTE_OFF);
        CHECK(seen[1].note_id == seen[0].note_id); // the off names the same voice
        CHECK(notes::concrete(seen[1]));
        REQUIRE(out.size() == 1);
        CHECK(out[0].type == plugin::EventType::NoteEnd);
        CHECK(out[0].note_id == -1); // the source gave no id
        CHECK(out[0].port == 0);
        CHECK(out[0].channel == 0);
        CHECK(out[0].key == 60);
    }
    SECTION("a source id is kept") {
        const auto out = notes::run(*synth, {{plugin::Event::note_on(0, 62, 0.5, 3, 77), plugin::Event::note_off(8, 62, 0.0, 3, 77)}});
        const auto seen = notes::seen();
        REQUIRE(seen.size() == 2);
        CHECK(seen[0].note_id == 77);
        CHECK(seen[1].note_id == 77);
        REQUIRE(out.size() == 1);
        CHECK(out[0].note_id == 77);
        CHECK(out[0].channel == 3);
        CHECK(out[0].key == 62);
    }
    SECTION("wildcard offs, chokes and expressions reach each matching voice with concrete values") {
        plugin::Event any_key_off = plugin::Event::note_off(8, -1); // every key on channel 0
        plugin::Event by_id_off = plugin::Event::note_off(8, -1, 0.0, -1, 5);
        by_id_off.port = -1;
        plugin::Event expression;
        expression.time = 2;
        expression.type = plugin::EventType::NoteExpression;
        expression.expression = plugin::NoteExpression::Tuning;
        expression.port = -1;
        expression.channel = -1;
        expression.key = 64;
        expression.value = 0.5;
        plugin::Event choke = plugin::Event::note_off(3, -1, 0.0, 1);
        choke.type = plugin::EventType::NoteChoke;

        const auto out = notes::run(*synth, {
                                                {plugin::Event::note_on(0, 64, 0.5)},
                                                {expression, any_key_off},
                                                {plugin::Event::note_on(0, 65, 0.5, 2, 5), by_id_off},
                                                {plugin::Event::note_on(0, 66, 0.5, 1), choke},
                                            });
        const auto seen = notes::seen();
        REQUIRE(seen.size() == 7);
        for (const notes::Seen& s : seen) {
            CHECK(notes::concrete(s));
        }
        // Expression and wildcard off address the first voice.
        CHECK(seen[1].type == CLAP_EVENT_NOTE_EXPRESSION);
        CHECK(seen[1].note_id == seen[0].note_id);
        CHECK(seen[1].key == 64);
        CHECK(seen[2].type == CLAP_EVENT_NOTE_OFF);
        CHECK(seen[2].note_id == seen[0].note_id);
        CHECK(seen[2].key == 64);
        // An off by id gets the voice's port, channel and key.
        CHECK(seen[4].type == CLAP_EVENT_NOTE_OFF);
        CHECK(seen[4].note_id == 5);
        CHECK(seen[4].channel == 2);
        CHECK(seen[4].key == 65);
        // A choke of channel 1 reaches the voice on channel 1 only.
        CHECK(seen[6].type == CLAP_EVENT_NOTE_CHOKE);
        CHECK(seen[6].note_id == seen[5].note_id);
        CHECK(seen[6].channel == 1);
        CHECK(seen[6].key == 66);
        // Note ends for the two voices that were released, as the source addressed them.
        REQUIRE(out.size() == 2);
        CHECK(out[0].note_id == -1);
        CHECK(out[0].key == 64);
        CHECK(out[1].note_id == 5);
        CHECK(out[1].key == 65);
    }
    SECTION("a note end for a voice the host choked is still translated back") {
        plugin::Event choke = plugin::Event::note_off(1, 60);
        choke.type = plugin::EventType::NoteChoke;
        // The test synth ignores the choke and ends its voice at the following off, which the
        // tracker no longer matches (passed on as is), with the id generated for the note-on.
        const auto out = notes::run(*synth, {{plugin::Event::note_on(0, 60, 0.5), choke}, {plugin::Event::note_off(2, 60)}});
        const auto seen = notes::seen();
        REQUIRE(seen.size() == 3);
        CHECK(seen[0].note_id >= 0);
        CHECK(seen[1].type == CLAP_EVENT_NOTE_CHOKE);
        CHECK(seen[1].note_id == seen[0].note_id);
        CHECK(seen[2].type == CLAP_EVENT_NOTE_OFF);
        CHECK(seen[2].note_id == -1);
        REQUIRE(out.size() == 1);
        CHECK(out[0].type == plugin::EventType::NoteEnd);
        CHECK(out[0].note_id == -1); // the source gave no id; never the generated one
        CHECK(out[0].port == 0);
        CHECK(out[0].channel == 0);
        CHECK(out[0].key == 60);
    }
    SECTION("an off that matches no tracked voice is passed on unchanged") {
        (void)notes::run(*synth, {{plugin::Event::note_off(0, -1, 0.0, 9)}});
        const auto seen = notes::seen();
        REQUIRE(seen.size() == 1);
        CHECK(seen[0].note_id == -1);
        CHECK(seen[0].key == -1);
        CHECK(seen[0].channel == 9);
    }
    SECTION("generated ids are distinct for stacked notes on one key") {
        std::vector<plugin::Event> ons;
        for (std::int16_t k = 0; k < 40; ++k) {
            ons.push_back(plugin::Event::note_on(0, static_cast<std::int16_t>(60), 0.5));
        }
        (void)notes::run(*synth, {ons});
        const auto seen = notes::seen();
        REQUIRE(seen.size() == 40);
        std::vector<std::int32_t> ids;
        for (const notes::Seen& s : seen) {
            ids.push_back(s.note_id);
        }
        std::sort(ids.begin(), ids.end());
        CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
    }
    synth->deactivate();
}
