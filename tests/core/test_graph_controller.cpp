// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the main-thread graph owner (GraphController) and the host side of plugin requests
// (PluginHost): a restart takes the node out of the live plan through the plan swap and prepares
// it on the main thread while the audio thread keeps rendering, latency changes recompile the
// plan, and every request bit reaches the right place.

#include "support/test_nodes.hpp"

#include "hp/engine/engine.hpp"
#include "hp/engine/graph_controller.hpp"
#include "hp/engine/worker_pool.hpp"
#include "hp/plugin_api/plugin_host.hpp"
#include "hp/plugin_api/plugin_node.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace hp;
using engine::GraphController;
using engine::GraphFormat;
using engine::NodeId;

namespace {

constexpr std::uint32_t kBlock = 64;
constexpr std::uint32_t kChannels = 2;

GraphFormat test_format() {
    return GraphFormat{48000.0, kBlock, kChannels};
}

/// Renders blocks on its own thread (the audio thread) until destroyed, and keeps the first
/// sample of the latest block of channel 0.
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

    [[nodiscard]] float last() const noexcept { return last_.load(); }
    [[nodiscard]] std::uint64_t blocks() const noexcept { return blocks_.load(); }
    /// Main thread: waits until `count` more blocks have been rendered.
    void wait_blocks(std::uint64_t count) const {
        const std::uint64_t target = blocks() + count;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (blocks() < target && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
    }

private:
    void run() {
        std::vector<float> left(kBlock);
        std::vector<float> right(kBlock);
        float* out[] = {left.data(), right.data()};
        std::int64_t time = 0;
        while (!stop_.load()) {
            engine_.process(engine::BlockContext{kBlock, time, 48000.0}, out, kChannels);
            time += kBlock;
            last_.store(left[0]);
            blocks_.fetch_add(1);
        }
    }

    engine::Engine& engine_;
    std::atomic<bool> stop_{false};
    std::atomic<float> last_{0.0f};
    std::atomic<std::uint64_t> blocks_{0};
    std::thread thread_;
};

/// Ticks `tick` on the main thread until `done` is true (10 s at most).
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

/// Constant 1.0 output; prepare() checks that no process() call is running at the same time.
class PreparedNode final : public engine::Node {
public:
    std::atomic<int> prepares{0};
    std::atomic<int> overlaps{0};
    std::atomic<std::uint32_t> latency{0};

    void prepare(double, std::uint32_t, std::uint32_t) override {
        if (processing_.load()) {
            overlaps.fetch_add(1);
        }
        prepares.fetch_add(1);
        // Long enough for a process() call that wrongly ran now to be seen.
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (processing_.load()) {
            overlaps.fetch_add(1);
        }
    }
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override { return latency.load(); }
    void process(const engine::BlockContext& ctx, const float* const*, float* const* out,
                 std::uint32_t channels) noexcept override {
        processing_.store(true);
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t f = 0; f < ctx.frames; ++f) {
                out[c][f] = 1.0f;
            }
        }
        processing_.store(false);
    }

private:
    std::atomic<bool> processing_{false};
};

/// A plugin that makes host requests when told to (through `pending`), counts activations and
/// checks that it is never (de)activated while process() runs. Output: 1.0 on its main port.
class RequestPlugin final : public plugin::PluginInstance {
public:
    std::atomic<std::uint32_t> pending{0};
    std::atomic<int> activations{0};
    std::atomic<int> overlaps{0};
    std::atomic<std::uint32_t> latency_after_activate{0};
    std::atomic<bool> fail_activation{false};
    std::uint32_t params = 1; // main thread

    [[nodiscard]] plugin::Format format() const noexcept override { return plugin::Format::Clap; }
    [[nodiscard]] const plugin::PluginDescriptor& descriptor() const noexcept override { return descriptor_; }
    [[nodiscard]] plugin::AudioLayout audio_layout() const override { return plugin::AudioLayout{{2}, {2}}; }
    bool activate(double, std::uint32_t, std::uint32_t) override {
        check_not_processing();
        if (fail_activation.load()) {
            return false;
        }
        latency_ = latency_after_activate.load();
        active_ = true;
        activations.fetch_add(1);
        return true;
    }
    void deactivate() override {
        check_not_processing();
        active_ = false;
    }
    [[nodiscard]] bool is_active() const noexcept override { return active_; }
    bool start_processing() noexcept override {
        processing_state_ = true;
        return true;
    }
    void stop_processing() noexcept override { processing_state_ = false; }
    [[nodiscard]] bool is_processing() const noexcept override { return processing_state_; }
    void reset() noexcept override {}
    plugin::ProcessStatus process(const plugin::ProcessContext& context) noexcept override {
        in_process_.store(true);
        const plugin::AudioBus& out = context.outputs[0];
        for (std::uint32_t c = 0; c < out.channel_count; ++c) {
            for (std::uint32_t i = 0; i < context.frames; ++i) {
                out.channels[c][i] = 1.0f;
            }
        }
        in_process_.store(false);
        return plugin::ProcessStatus::Continue;
    }
    [[nodiscard]] std::uint32_t latency() const override { return latency_; }
    [[nodiscard]] std::uint32_t tail() const override { return 0; }
    bool save_state(std::vector<std::byte>& out) override {
        out.clear();
        return true;
    }
    bool load_state(std::span<const std::byte> state) override { return state.empty(); }
    [[nodiscard]] std::uint32_t param_count() const override { return params; }
    [[nodiscard]] std::optional<plugin::ParamInfo> param_info(std::uint32_t index) const override {
        if (index >= params) {
            return std::nullopt;
        }
        return plugin::ParamInfo{index + 10, plugin::kParamAutomatable, "P" + std::to_string(index), "", 0.0, 1.0, 0.0};
    }
    [[nodiscard]] std::optional<double> param_value(std::uint32_t) const override { return 0.0; }
    std::uint32_t main_thread_tick() override { return pending.exchange(0); }

private:
    void check_not_processing() {
        if (in_process_.load()) {
            overlaps.fetch_add(1);
        }
    }

    plugin::PluginDescriptor descriptor_ = [] {
        plugin::PluginDescriptor d;
        d.id = "org.example.requests";
        d.name = "Requests";
        return d;
    }();
    bool active_ = false;
    bool processing_state_ = false;
    std::uint32_t latency_ = 0;
    std::atomic<bool> in_process_{false};
};

struct Listener final : plugin::IPluginHostListener {
    std::vector<NodeId> dirty;
    std::vector<NodeId> params_changed;
    std::vector<std::pair<NodeId, std::uint32_t>> latency;
    std::vector<std::pair<NodeId, bool>> restarted;

    void plugin_state_dirty(NodeId id) override { dirty.push_back(id); }
    void plugin_params_changed(NodeId id) override { params_changed.push_back(id); }
    void plugin_latency_changed(NodeId id, std::uint32_t samples) override { latency.emplace_back(id, samples); }
    void plugin_restarted(NodeId id, bool active) override { restarted.emplace_back(id, active); }
};

} // namespace

TEST_CASE("a restart takes the node out of the live plan and back without stopping the audio thread",
          "[engine][graph][threads]") {
    engine::PortableWorkerPool pool(2);
    engine::EngineConfig config;
    config.pool = &pool;
    config.parallel_gate = engine::ParallelGateOptions::always_parallel();
    engine::Engine eng(config);
    GraphController graph(eng, test_format());
    auto node = std::make_shared<PreparedNode>();
    REQUIRE(graph.add_node(1, node, "prepared"));
    CHECK(node->prepares == 1); // add_node prepares
    graph.set_output(1);
    REQUIRE(graph.commit());
    {
        AudioThread audio(eng);
        audio.wait_blocks(10);
        CHECK(audio.last() == 1.0f);

        for (int round = 0; round < 20; ++round) {
            const int before = node->prepares.load();
            REQUIRE(graph.request_restart(1));
            CHECK(graph.restart_pending(1));
            REQUIRE(graph.request_restart(1)); // a second request is the same restart
            REQUIRE(tick_until([&] { (void)graph.tick(); }, [&] { return !graph.restart_pending(1); }));
            CHECK(node->prepares.load() == before + 1);
            audio.wait_blocks(4);
            CHECK(audio.last() == 1.0f); // the node is back in the plan
        }
        CHECK(audio.blocks() > 0);
    }
    CHECK(node->overlaps == 0);
    CHECK(graph.restarts_completed() == 20);
    CHECK(graph.restarts_pending() == 0);
}

TEST_CASE("a restart finishes in one tick when no callback is running", "[engine][graph]") {
    engine::Engine eng;
    GraphController graph(eng, test_format());
    auto node = std::make_shared<PreparedNode>();
    REQUIRE(graph.add_node(1, node, "prepared"));
    graph.set_output(1);

    SECTION("a node in no plan yet is prepared at once") {
        REQUIRE(graph.request_restart(1));
        CHECK_FALSE(graph.restart_pending(1));
        CHECK(node->prepares == 2);
    }
    SECTION("a published node is swapped out and back by the next tick") {
        REQUIRE(graph.commit());
        const std::uint64_t version = graph.version();
        REQUIRE(graph.request_restart(1));
        CHECK(graph.restart_pending(1));
        CHECK(node->prepares == 1);
        const engine::GraphTick tick = graph.tick();
        CHECK(tick.restarted == std::vector<NodeId>{1});
        CHECK(tick.published);
        CHECK(node->prepares == 2);
        CHECK(graph.version() == version + 2); // stand-in plan, then the node again
    }
    // Other references to the node do not keep a restart waiting.
    std::shared_ptr<engine::Node> extra = graph.node(1);
    CHECK(extra == node);
    CHECK_FALSE(graph.request_restart(99));
}

TEST_CASE("a restart whose plan with the node back fails to compile stays pending", "[engine][graph]") {
    engine::PlanOptions options;
    options.max_compensation_samples = 100;
    engine::Engine eng;
    GraphController graph(eng, test_format(), options);
    auto dry = std::make_shared<PreparedNode>();
    auto wet = std::make_shared<PreparedNode>();
    REQUIRE(graph.add_node(1, dry, "dry"));
    REQUIRE(graph.add_node(2, wet, "wet"));
    REQUIRE(graph.add_node(3, std::make_shared<test::Mixer>(), "bus"));
    graph.connect(1, 3);
    graph.connect(2, 3);
    graph.set_output(3);
    REQUIRE(graph.commit());
    const std::uint64_t version = graph.version();

    REQUIRE(graph.request_restart(2));
    wet->latency = 500; // what the node reports once prepared again: too much to compensate
    engine::GraphTick tick = graph.tick();
    CHECK(tick.restarted.empty());
    CHECK(tick.commit.error == engine::CompileError::LatencyTooLarge);
    CHECK(graph.version() == version + 1); // the stand-in plan only
    CHECK(graph.restart_pending(2));
    CHECK(graph.restarts_pending() == 1);
    CHECK(wet->prepares == 2);

    // Tried again on every tick, without preparing the node again; the stand-in keeps playing.
    tick = graph.tick();
    CHECK(tick.restarted.empty());
    CHECK_FALSE(tick.published);
    CHECK(graph.restart_pending(2));
    CHECK(wet->prepares == 2);
    std::vector<float> left(kBlock);
    std::vector<float> right(kBlock);
    float* out[] = {left.data(), right.data()};
    eng.process(engine::BlockContext{kBlock, 0, 48000.0}, out, kChannels);
    CHECK(left[0] == 1.0f); // dry only: the stand-in is silent

    // A further request while it waits to rejoin is part of the same restart.
    REQUIRE(graph.request_restart(2));
    CHECK(wet->prepares == 3);

    wet->latency = 50;
    tick = graph.tick();
    CHECK(tick.published);
    CHECK(tick.restarted == std::vector<NodeId>{2});
    CHECK_FALSE(graph.restart_pending(2));
    CHECK(graph.restarts_completed() == 1);
    CHECK(graph.version() == version + 2);
    eng.process(engine::BlockContext{kBlock, kBlock, 48000.0}, out, kChannels);
    CHECK(eng.plan_latency_seen() == 50);
    CHECK(wet->prepares == 3);
}

TEST_CASE("edits reach the audio thread at the next tick", "[engine][graph]") {
    engine::Engine eng;
    GraphController graph(eng, test_format());
    auto first = std::make_shared<PreparedNode>();
    auto second = std::make_shared<PreparedNode>();
    REQUIRE(graph.add_node(1, first, "first"));
    REQUIRE(graph.add_node(2, second, "second"));
    REQUIRE(graph.add_node(3, std::make_shared<test::Mixer>(), "bus"));
    graph.connect(1, 3);
    graph.set_output(3);
    engine::GraphTick tick = graph.tick();
    CHECK(tick.published);
    const std::uint64_t version = graph.version();
    CHECK_FALSE(graph.tick().published); // nothing changed

    graph.connect(2, 3);
    CHECK(graph.tick().published);
    CHECK(graph.version() == version + 1);
    // A removed node leaves the live plan at the next tick; once that frees the old plan, the
    // controller and the plans hold no reference to it.
    CHECK(graph.remove_node(2));
    tick = graph.tick();
    CHECK(tick.published);
    (void)graph.tick();
    CHECK(second.use_count() == 1);
    CHECK(graph.disconnect(1, 3));
    CHECK(graph.tick().published);
    // A failed compile is reported once, not retried on every tick.
    graph.connect(1, 3);
    graph.connect(3, 1);
    tick = graph.tick();
    CHECK_FALSE(tick.commit);
    CHECK_FALSE(graph.tick().published);
}

TEST_CASE("a recompile picks up a changed latency for delay compensation", "[engine][graph]") {
    engine::Engine eng;
    GraphController graph(eng, test_format());
    auto dry = std::make_shared<PreparedNode>();
    auto wet = std::make_shared<PreparedNode>();
    REQUIRE(graph.add_node(1, dry, "dry"));
    REQUIRE(graph.add_node(2, wet, "wet"));
    REQUIRE(graph.add_node(3, std::make_shared<test::Mixer>(), "bus"));
    graph.connect(1, 3);
    graph.connect(2, 3);
    graph.set_output(3);
    REQUIRE(graph.commit());

    std::vector<float> left(kBlock);
    std::vector<float> right(kBlock);
    float* out[] = {left.data(), right.data()};
    eng.process(engine::BlockContext{kBlock, 0, 48000.0}, out, kChannels);
    CHECK(eng.plan_latency_seen() == 0);

    wet->latency = 48;
    graph.request_recompile();
    const engine::GraphTick tick = graph.tick();
    CHECK(tick.published);
    eng.process(engine::BlockContext{kBlock, kBlock, 48000.0}, out, kChannels);
    CHECK(eng.plan_latency_seen() == 48);

    // A description that does not compile is reported and the playing plan stays.
    const std::uint64_t version = graph.version();
    graph.connect(3, 1); // cycle
    const engine::CommitStatus status = graph.commit();
    CHECK(status.error == engine::CompileError::Cycle);
    CHECK(graph.version() == version);
    CHECK(graph.disconnect(3, 1));
    CHECK_FALSE(graph.disconnect(3, 1));
    CHECK(graph.commit());
    CHECK(graph.remove_node(2));
    CHECK_FALSE(graph.remove_node(2));
    CHECK(graph.commit());
}

TEST_CASE("PluginHost carries out each plugin request", "[plugin][host][threads]") {
    engine::Engine eng;
    GraphController graph(eng, test_format());
    Listener listener;
    plugin::PluginHost host(graph, &listener);

    auto owned = std::make_unique<RequestPlugin>();
    RequestPlugin* plugin = owned.get();
    auto node = std::make_shared<plugin::PluginNode>(std::move(owned));
    REQUIRE(host.add_plugin(7, node, "requests"));
    CHECK_FALSE(host.add_plugin(7, node, "again"));
    CHECK(plugin->activations == 1);
    CHECK(node->params().size() == 1);
    graph.set_output(7);
    REQUIRE(graph.commit());

    {
        AudioThread audio(eng);
        audio.wait_blocks(4);
        CHECK(audio.last() == 1.0f);

        SECTION("restart: deactivated and activated again outside the plan, with the new latency") {
            plugin->latency_after_activate = 32;
            plugin->pending = plugin::kHostRequestRestart;
            REQUIRE(tick_until([&] { (void)host.tick(); }, [&] { return !listener.restarted.empty(); }));
            CHECK(plugin->activations == 2);
            CHECK(listener.restarted == std::vector<std::pair<NodeId, bool>>{{7, true}});
            CHECK(listener.latency == std::vector<std::pair<NodeId, std::uint32_t>>{{7, 32}});
            CHECK(node->latency_samples() == 32);
            audio.wait_blocks(4);
            CHECK(eng.plan_latency_seen() == 32);
            CHECK(audio.last() == 1.0f);
            CHECK(host.stats().restarts_completed == 1);
        }
        SECTION("latency: read again and the plan compiled again") {
            // The plugin only reports a new latency from activate(), so restart first, quietly.
            plugin->latency_after_activate = 16;
            plugin->pending = plugin::kHostRequestRestart;
            REQUIRE(tick_until([&] { (void)host.tick(); }, [&] { return host.stats().restarts_completed == 1; }));
            listener.latency.clear();
            plugin->pending = plugin::kHostRequestLatency; // unchanged since the restart read it
            (void)host.tick();
            CHECK(listener.latency.empty());
            CHECK(host.stats().latency_changes == 1);
        }
        SECTION("params rescan: the parameter list is read again") {
            plugin->params = 3; // main thread, like the plugin's own rescan
            plugin->pending = plugin::kHostRequestParamsRescan;
            (void)host.tick();
            CHECK(node->params().size() == 3);
            CHECK(node->params()[2].id == 12);
            CHECK(listener.params_changed == std::vector<NodeId>{7});
        }
        SECTION("state dirty: the listener marks the document") {
            plugin->pending = plugin::kHostRequestStateDirty;
            (void)host.tick();
            CHECK(listener.dirty == std::vector<NodeId>{7});
            CHECK(host.stats().state_dirty == 1);
        }
        SECTION("process: nothing to do for an active plugin, an activation for an inactive one") {
            plugin->pending = plugin::kHostRequestProcess;
            (void)host.tick();
            CHECK_FALSE(graph.restart_pending(7));
            CHECK(plugin->activations == 1);

            // Make the plugin inactive through a restart whose activation fails.
            plugin->fail_activation = true;
            plugin->pending = plugin::kHostRequestRestart;
            REQUIRE(tick_until([&] { (void)host.tick(); }, [&] { return !listener.restarted.empty(); }));
            CHECK(listener.restarted.back() == std::pair<NodeId, bool>{7, false});
            CHECK_FALSE(node->active());
            audio.wait_blocks(4);
            CHECK(audio.last() == 0.0f); // an inactive plugin node is silent

            plugin->fail_activation = false;
            plugin->pending = plugin::kHostRequestProcess;
            REQUIRE(tick_until([&] { (void)host.tick(); }, [&] { return listener.restarted.size() == 2; }));
            CHECK(node->active());
            CHECK(plugin->activations == 2);
            audio.wait_blocks(4);
            CHECK(audio.last() == 1.0f);
        }
    }
    CHECK(plugin->overlaps == 0);
    CHECK(host.remove_plugin(7));
    CHECK_FALSE(host.remove_plugin(7));
    CHECK(host.plugin_count() == 0);
}
