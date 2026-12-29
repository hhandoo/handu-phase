// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// An offline hosting check for a CLAP module from disk: load it, create one plugin, activate it at
// 48000 Hz with blocks of 1 to 256 frames, process 400 blocks of silence on a separate audio
// thread while the main thread services its requests (the block sizes cycle through 1, 256, odd
// sizes and powers of two), check that every output sample is finite, and round-trip its state.
// Nothing is sent to an audio device.
//
// The check always runs against the in-tree gain plugin. To run it against another module, set
// HP_TEST_CLAP_PATH to the absolute path of the .clap file (and optionally HP_TEST_CLAP_ID to the
// plugin id; by default the module's first plugin is used). Without HP_TEST_CLAP_PATH that test is
// skipped. The module runs inside the test process, so a crashing plugin ends the test run.

#include "hp/plugin_api/instance.hpp"
#include "hp/plugin_clap/clap.hpp"
#include "hp/scan/fingerprint.hpp"

#include <windows.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace hp;

namespace {

const fs::path kGood = HP_TEST_PLUGIN_GOOD;

std::optional<std::wstring> environment_variable(const wchar_t* name) {
    std::wstring value(256, L'\0');
    for (int attempt = 0; attempt < 4; ++attempt) {
        const DWORD length = GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size()));
        if (length == 0) {
            return std::nullopt;
        }
        if (length < value.size()) {
            value.resize(length);
            return value;
        }
        value.resize(length);
    }
    return std::nullopt;
}

std::string narrow(const std::wstring& text) {
    return scan::path_to_utf8(fs::path(text));
}

/// One port's channels for the whole run.
struct PortBuffers {
    std::vector<std::vector<float>> channels;
    std::vector<float*> pointers;
};

std::vector<PortBuffers> make_ports(const std::vector<std::uint32_t>& layout, std::uint32_t frames) {
    std::vector<PortBuffers> ports(layout.size());
    for (std::size_t p = 0; p < layout.size(); ++p) {
        ports[p].channels.assign(layout[p], std::vector<float>(frames, 0.0f));
        for (auto& channel : ports[p].channels) {
            ports[p].pointers.push_back(channel.data());
        }
    }
    return ports;
}

std::vector<plugin::AudioBus> make_buses(std::vector<PortBuffers>& ports) {
    std::vector<plugin::AudioBus> buses;
    for (PortBuffers& port : ports) {
        buses.push_back({port.pointers.data(), static_cast<std::uint32_t>(port.pointers.size())});
    }
    return buses;
}

void offline_check(const fs::path& file, const std::string& wanted_id) {
    constexpr double kSampleRate = 48000.0;
    constexpr std::uint32_t kMaxFrames = 256;
    constexpr int kBlocks = 400;
    // Short, odd and full blocks, so that a plugin which assumes a fixed block size shows it.
    constexpr std::array<std::uint32_t, 8> kBlockFrames = {256, 1, 64, 17, 255, 128, 3, 200};

    std::string error;
    const auto module = plugin_clap::load_module(file, error);
    INFO("module: " << narrow(file.native()) << "; " << error);
    REQUIRE(module != nullptr);
    REQUIRE_FALSE(module->descriptors().empty());
    const std::string id = wanted_id.empty() ? module->descriptors().front().id : wanted_id;
    INFO("plugin: " << id);
    auto instance = module->create(id, {}, error);
    INFO(error);
    REQUIRE(instance != nullptr);

    const plugin::AudioLayout layout = instance->audio_layout();
    REQUIRE(instance->activate(kSampleRate, 1, kMaxFrames));
    std::vector<PortBuffers> in_ports = make_ports(layout.inputs, kMaxFrames);
    std::vector<PortBuffers> out_ports = make_ports(layout.outputs, kMaxFrames);
    const std::vector<plugin::AudioBus> inputs = make_buses(in_ports);
    const std::vector<plugin::AudioBus> outputs = make_buses(out_ports);

    bool started = false;
    int blocks = 0;
    int error_blocks = 0;
    std::uint64_t non_finite = 0;
    std::atomic<bool> audio_done{false};
    std::thread audio([&] {
        started = instance->start_processing();
        if (started) {
            plugin::Transport transport;
            transport.playing = true;
            std::int64_t steady_time = 0;
            for (; blocks < kBlocks; ++blocks) {
                const std::uint32_t frames = kBlockFrames[static_cast<std::size_t>(blocks) % kBlockFrames.size()];
                for (PortBuffers& port : in_ports) {
                    for (auto& channel : port.channels) {
                        std::fill(channel.begin(), channel.end(), 0.0f);
                    }
                }
                plugin::ProcessContext context;
                context.frames = frames;
                context.steady_time = steady_time;
                context.inputs = inputs;
                context.outputs = outputs;
                context.transport = &transport;
                if (instance->process(context) == plugin::ProcessStatus::Error) {
                    ++error_blocks;
                }
                for (const PortBuffers& port : out_ports) {
                    for (const auto& channel : port.channels) {
                        for (std::uint32_t i = 0; i < frames; ++i) {
                            non_finite += std::isfinite(channel[i]) ? 0u : 1u;
                        }
                    }
                }
                steady_time += frames;
                transport.song_position_seconds += frames / kSampleRate;
                transport.song_position_beats = transport.song_position_seconds * transport.tempo_bpm / 60.0;
            }
            instance->stop_processing();
        }
        audio_done.store(true, std::memory_order_release);
    });
    // The main thread keeps servicing the plugin's requests while it processes.
    while (!audio_done.load(std::memory_order_acquire)) {
        (void)instance->main_thread_tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    audio.join();
    (void)instance->main_thread_tick();
    instance->deactivate();

    REQUIRE(started);
    CHECK(blocks == kBlocks);
    CHECK(error_blocks == 0);
    CHECK(non_finite == 0);

    std::vector<std::byte> state;
    REQUIRE(instance->save_state(state));
    INFO("state bytes: " << state.size());
    CHECK(instance->load_state(state));
    std::vector<std::byte> again;
    CHECK(instance->save_state(again));
    (void)instance->main_thread_tick();
}

} // namespace

TEST_CASE("the offline hosting check passes for the in-tree gain plugin", "[clap][offline]") {
    offline_check(kGood, "org.handuphase.test.gain");
}

TEST_CASE("an external CLAP module named by HP_TEST_CLAP_PATH hosts offline", "[clap][offline][external]") {
    const std::optional<std::wstring> path = environment_variable(L"HP_TEST_CLAP_PATH");
    if (!path || path->empty()) {
        SKIP("HP_TEST_CLAP_PATH is not set");
    }
    const std::optional<std::wstring> id = environment_variable(L"HP_TEST_CLAP_ID");
    offline_check(fs::path(*path), id ? narrow(*id) : std::string());
}
