// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the format-neutral plugin interfaces: placeholders keep state byte for byte,
// instantiate() falls back to a placeholder, and PluginNode hosts an instance inside the engine
// (parameter queue, silence on errors and non-finite output).

#include "hp/plugin_api/placeholder.hpp"
#include "hp/plugin_api/plugin_node.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace hp::plugin;

namespace {

std::vector<std::byte> pattern_bytes(std::size_t size) {
    std::vector<std::byte> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<std::byte>((i * 251u + 3u) & 0xFFu);
    }
    return bytes;
}

PluginReference sample_reference() {
    PluginReference reference;
    reference.format = Format::Clap;
    reference.descriptor.id = "org.example.missing";
    reference.descriptor.name = "Missing";
    reference.layout.inputs = {2};
    reference.layout.outputs = {2, 1};
    reference.state = pattern_bytes(4099);
    // Every byte value, including NUL and invalid UTF-8.
    for (int b = 0; b < 256; ++b) {
        reference.state.push_back(static_cast<std::byte>(b));
    }
    return reference;
}

/// A test plugin: output = input * gain, with gain as parameter 7. Can be told to fail.
class GainPlugin final : public PluginInstance {
public:
    enum class Mode : std::uint8_t { Normal, Error, NaN, Infinity };
    Mode mode = Mode::Normal;
    bool reject_state = false;
    double gain = 1.0;
    std::uint32_t latency_value = 0;
    int activations = 0;
    std::vector<std::uint32_t> param_times;

    [[nodiscard]] Format format() const noexcept override { return Format::Clap; }
    [[nodiscard]] const PluginDescriptor& descriptor() const noexcept override { return descriptor_; }
    [[nodiscard]] AudioLayout audio_layout() const override { return AudioLayout{{2}, {2}}; }
    bool activate(double, std::uint32_t, std::uint32_t max_frames) override {
        active_ = true;
        ++activations;
        param_times.reserve(max_frames);
        return true;
    }
    void deactivate() override { active_ = false; }
    [[nodiscard]] bool is_active() const noexcept override { return active_; }
    bool start_processing() noexcept override {
        processing_ = true;
        return true;
    }
    void stop_processing() noexcept override { processing_ = false; }
    [[nodiscard]] bool is_processing() const noexcept override { return processing_; }
    void reset() noexcept override {}
    ProcessStatus process(const ProcessContext& context) noexcept override {
        for (const Event& e : context.in_events) {
            if (e.type == EventType::ParamValue && e.param_id == 7) {
                gain = e.value;
                if (param_times.size() < param_times.capacity()) {
                    param_times.push_back(e.time);
                }
            }
        }
        const AudioBus& in = context.inputs[0];
        const AudioBus& out = context.outputs[0];
        for (std::uint32_t c = 0; c < out.channel_count; ++c) {
            for (std::uint32_t i = 0; i < context.frames; ++i) {
                float value = in.channels[c][i] * static_cast<float>(gain);
                if (mode == Mode::NaN && i == 3) {
                    value = std::numeric_limits<float>::quiet_NaN();
                } else if (mode == Mode::Infinity && i == 1) {
                    value = std::numeric_limits<float>::infinity();
                }
                out.channels[c][i] = value;
            }
        }
        return mode == Mode::Error ? ProcessStatus::Error : ProcessStatus::Continue;
    }
    [[nodiscard]] std::uint32_t latency() const override { return latency_value; }
    [[nodiscard]] std::uint32_t tail() const override { return 0; }
    bool save_state(std::vector<std::byte>& out) override {
        out = state_;
        return true;
    }
    bool load_state(std::span<const std::byte> state) override {
        if (reject_state) {
            return false;
        }
        state_.assign(state.begin(), state.end());
        return true;
    }
    [[nodiscard]] std::uint32_t param_count() const override { return 1; }
    [[nodiscard]] std::optional<ParamInfo> param_info(std::uint32_t index) const override {
        if (index != 0) {
            return std::nullopt;
        }
        return ParamInfo{7, kParamAutomatable, "Gain", "", 0.0, 4.0, 1.0};
    }
    [[nodiscard]] std::optional<double> param_value(std::uint32_t id) const override {
        return id == 7 ? std::optional<double>(gain) : std::nullopt;
    }

private:
    PluginDescriptor descriptor_{"org.example.gain", "Gain", "", "", "", {}};
    std::vector<std::byte> state_;
    bool active_ = false;
    bool processing_ = false;
};

struct Block {
    explicit Block(std::uint32_t frames, float value = 1.0f) : in(2, std::vector<float>(frames, value)), out(2) {
        for (auto& row : out) {
            row.assign(frames, 99.0f);
        }
        in_ptrs = {in[0].data(), in[1].data()};
        out_ptrs = {out[0].data(), out[1].data()};
    }
    std::vector<std::vector<float>> in;
    std::vector<std::vector<float>> out;
    std::vector<const float*> in_ptrs;
    std::vector<float*> out_ptrs;
};

void run(PluginNode& node, Block& block, std::uint32_t frames, std::int64_t time = 0) {
    const hp::engine::BlockContext ctx{frames, time, 48000.0};
    node.process(ctx, block.in_ptrs.data(), block.out_ptrs.data(), 2);
}

} // namespace

TEST_CASE("a placeholder keeps the saved state byte for byte", "[plugin][placeholder]") {
    const PluginReference reference = sample_reference();
    PlaceholderPlugin placeholder(reference, PlaceholderReason::Missing, "not installed");
    CHECK(placeholder.descriptor() == reference.descriptor);
    CHECK(placeholder.audio_layout() == reference.layout);
    CHECK(placeholder.reason() == PlaceholderReason::Missing);
    CHECK(std::string(reason_name(placeholder.reason())) == "missing");

    std::vector<std::byte> saved;
    REQUIRE(placeholder.save_state(saved));
    CHECK(saved == reference.state);

    PluginReference again;
    REQUIRE(make_reference(placeholder, again));
    CHECK(again.state == reference.state);
    CHECK(again.descriptor == reference.descriptor);
    CHECK(again.layout == reference.layout);
    CHECK(again.format == Format::Clap);
}

TEST_CASE("a placeholder outputs silence on every port", "[plugin][placeholder]") {
    PlaceholderPlugin placeholder(sample_reference(), PlaceholderReason::LoadFailed);
    REQUIRE(placeholder.activate(48000.0, 1, 64));
    REQUIRE(placeholder.start_processing());
    std::vector<float> a(64, 5.0f);
    std::vector<float> b(64, 5.0f);
    std::vector<float> c(64, 5.0f);
    float* main_port[] = {a.data(), b.data()};
    float* side_port[] = {c.data()};
    const AudioBus outputs[] = {{main_port, 2}, {side_port, 1}};
    ProcessContext context;
    context.frames = 64;
    context.outputs = outputs;
    CHECK(placeholder.process(context) == ProcessStatus::Sleep);
    for (const auto* row : {&a, &b, &c}) {
        for (const float v : *row) {
            REQUIRE(v == 0.0f);
        }
    }
    CHECK(placeholder.latency() == 0);
}

TEST_CASE("a placeholder refuses a state over the limit", "[plugin][placeholder]") {
    PlaceholderPlugin placeholder(PluginReference{}, PlaceholderReason::Missing);
    const std::vector<std::byte> big(kMaxStateBytes + 1);
    CHECK_FALSE(placeholder.load_state(big));
    PluginReference reference;
    reference.state.resize(kMaxStateBytes + 1);
    CHECK_THROWS_AS(PlaceholderPlugin(std::move(reference), PlaceholderReason::Missing), std::length_error);
}

TEST_CASE("instantiate refuses a reference whose state is over the limit without throwing", "[plugin][placeholder]") {
    PluginReference reference = sample_reference();
    reference.state.resize(kMaxStateBytes + 1);
    bool resolver_called = false;
    Instantiation result;
    REQUIRE_NOTHROW(result = instantiate(reference, [&](const PluginReference&, PlaceholderReason&,
                                                        std::string&) -> std::unique_ptr<PluginInstance> {
        resolver_called = true;
        return std::make_unique<GainPlugin>();
    }));
    CHECK_FALSE(resolver_called);
    CHECK(result.instance == nullptr);
    CHECK_FALSE(result.placeholder);
    CHECK(result.reason == PlaceholderReason::StateRejected);
    CHECK_FALSE(result.message.empty());
    REQUIRE_NOTHROW(result = instantiate(reference, {}));
    CHECK(result.instance == nullptr);
}

TEST_CASE("instantiate turns a throwing resolver into a load-failed placeholder", "[plugin][placeholder]") {
    const PluginReference reference = sample_reference();
    Instantiation result;
    REQUIRE_NOTHROW(result = instantiate(reference, [](const PluginReference&, PlaceholderReason&,
                                                       std::string&) -> std::unique_ptr<PluginInstance> {
        throw std::runtime_error("module went away");
    }));
    REQUIRE(result.instance != nullptr);
    CHECK(result.placeholder);
    CHECK(result.reason == PlaceholderReason::LoadFailed);
    CHECK(result.message.find("module went away") != std::string::npos);
    std::vector<std::byte> saved;
    REQUIRE(result.instance->save_state(saved));
    CHECK(saved == reference.state);
}

TEST_CASE("instantiate falls back to a placeholder that keeps the reference", "[plugin][placeholder]") {
    const PluginReference reference = sample_reference();

    SECTION("no resolver") {
        Instantiation result = instantiate(reference, {});
        REQUIRE(result.instance != nullptr);
        CHECK(result.placeholder);
        CHECK(result.reason == PlaceholderReason::Missing);
    }
    SECTION("the resolver fails with a reason") {
        Instantiation result = instantiate(reference, [](const PluginReference&, PlaceholderReason& reason,
                                                         std::string& error) -> std::unique_ptr<PluginInstance> {
            reason = PlaceholderReason::ScanFailed;
            error = "crashed during the scan";
            return nullptr;
        });
        CHECK(result.placeholder);
        CHECK(result.reason == PlaceholderReason::ScanFailed);
        CHECK(result.message == "crashed during the scan");
        std::vector<std::byte> saved;
        REQUIRE(result.instance->save_state(saved));
        CHECK(saved == reference.state);
    }
    SECTION("the plugin rejects the state") {
        Instantiation result = instantiate(
            reference, [](const PluginReference&, PlaceholderReason&, std::string&) -> std::unique_ptr<PluginInstance> {
                auto plugin = std::make_unique<GainPlugin>();
                plugin->reject_state = true;
                return plugin;
            });
        CHECK(result.placeholder);
        CHECK(result.reason == PlaceholderReason::StateRejected);
        PluginReference saved;
        REQUIRE(make_reference(*result.instance, saved));
        CHECK(saved.state == reference.state);
        CHECK(saved.descriptor.id == reference.descriptor.id);
    }
    SECTION("success loads the state into the plugin") {
        Instantiation result = instantiate(
            reference, [](const PluginReference&, PlaceholderReason&, std::string&) -> std::unique_ptr<PluginInstance> {
                return std::make_unique<GainPlugin>();
            });
        CHECK_FALSE(result.placeholder);
        std::vector<std::byte> saved;
        REQUIRE(result.instance->save_state(saved));
        CHECK(saved == reference.state);
    }
}

TEST_CASE("a plugin node processes the main port and applies queued parameters", "[plugin][node]") {
    auto owned = std::make_unique<GainPlugin>();
    GainPlugin* plugin = owned.get();
    PluginNode node(std::move(owned));
    node.prepare(48000.0, 64, 2);
    REQUIRE(node.active());

    Block block(64, 0.5f);
    run(node, block, 64);
    REQUIRE(plugin->is_processing()); // started on the audio thread, in the first block
    CHECK(block.out[0][10] == 0.5f);

    REQUIRE(node.set_param(7, 2.0));
    run(node, block, 32, 64);
    CHECK(block.out[1][31] == 1.0f);
    REQUIRE(plugin->param_times.size() == 1);
    CHECK(plugin->param_times[0] == 0);

    // A full queue drops and counts.
    std::uint32_t accepted = 0;
    for (int i = 0; i < 1000; ++i) {
        accepted += node.set_param(7, 3.0) ? 1u : 0u;
    }
    CHECK(accepted >= 255);
    CHECK(node.dropped_param_changes() == 1000u - accepted);

    // Preparing again re-activates for the new format.
    node.prepare(44100.0, 128, 2);
    CHECK(plugin->activations == 2);
    CHECK(node.active());
}

TEST_CASE("a plugin node counts parameter changes that do not fit in the block's event list", "[plugin][node]") {
    auto owned = std::make_unique<GainPlugin>();
    GainPlugin* plugin = owned.get();
    PluginNodeOptions options;
    options.param_queue_capacity = 16;
    options.input_event_capacity = 2;
    PluginNode node(std::move(owned), options);
    node.prepare(48000.0, 16, 2);
    for (int i = 0; i < 5; ++i) {
        REQUIRE(node.set_param(7, 1.0 + i));
    }
    Block block(16, 1.0f);
    run(node, block, 16);
    CHECK(plugin->param_times.size() == 2);
    CHECK(node.dropped_param_changes() == 3);
}

TEST_CASE("a plugin node silences errors and non-finite output", "[plugin][node]") {
    auto owned = std::make_unique<GainPlugin>();
    GainPlugin* plugin = owned.get();
    PluginNode node(std::move(owned));
    node.prepare(48000.0, 16, 2);
    Block block(16, 1.0f);

    plugin->mode = GainPlugin::Mode::NaN;
    run(node, block, 16);
    CHECK(node.non_finite_blocks() == 1);
    for (const auto& row : block.out) {
        for (const float v : row) {
            REQUIRE(v == 0.0f);
        }
    }

    plugin->mode = GainPlugin::Mode::Infinity;
    run(node, block, 16);
    CHECK(node.non_finite_blocks() == 2);

    plugin->mode = GainPlugin::Mode::Error;
    run(node, block, 16);
    CHECK(node.error_blocks() == 1);
    CHECK(block.out[0][0] == 0.0f);

    plugin->mode = GainPlugin::Mode::Normal;
    run(node, block, 16);
    CHECK(block.out[0][0] == 1.0f);
    CHECK(node.non_finite_blocks() == 2);
    CHECK(node.error_blocks() == 1);
}

TEST_CASE("a plugin node reports the plugin's latency and hosts a placeholder", "[plugin][node]") {
    auto owned = std::make_unique<GainPlugin>();
    owned->latency_value = 37;
    PluginNode node(std::move(owned));
    node.prepare(48000.0, 32, 2);
    CHECK(node.latency_samples() == 37);

    PluginNode empty(std::make_unique<PlaceholderPlugin>(sample_reference(), PlaceholderReason::Missing));
    empty.prepare(48000.0, 32, 2);
    Block block(32, 1.0f);
    run(empty, block, 32);
    for (const auto& row : block.out) {
        for (const float v : row) {
            REQUIRE(v == 0.0f);
        }
    }
    CHECK(empty.latency_samples() == 0);
}

TEST_CASE("event buffers are bounded", "[plugin][events]") {
    EventBuffer buffer(2);
    CHECK(buffer.push(Event::note_on(0, 60, 1.0)));
    CHECK(buffer.push(Event::note_off(5, 60)));
    CHECK_FALSE(buffer.push(Event::param(6, 1, 0.5)));
    CHECK(buffer.dropped() == 1);
    CHECK(buffer.size() == 2);
    buffer.clear();
    CHECK(buffer.empty());
}
