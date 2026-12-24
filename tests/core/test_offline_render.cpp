// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tier-1 offline render tests: every preset renders to a WAV file whose FNV-1a 64-bit
// hash is compared with a recorded value. The presets use only float additions and
// multiplications (no math library) and the build disables multiply-add contraction, so the
// recorded values hold for every supported x86-64 compiler. If a deliberate change to a preset,
// the engine or the WAV encoder changes the output, update the table and say why in the commit.

#include "hp/audio/wav.hpp"
#include "hp/render/offline.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace hp::render;
using hp::audio::SampleFormat;

namespace {

struct GoldenCase {
    const char* preset;
    std::uint32_t rate;
    std::uint64_t frames;
    SampleFormat format;
    std::uint64_t hash;
};

// Recorded with hp-render's defaults (2 channels, max block 1024, 256-frame calls, no helpers).
constexpr GoldenCase kGolden[] = {
    {"mix", 48000, 48000, SampleFormat::Float32, 0x8d49198daae069a6ull},
    {"mix", 44100, 44100, SampleFormat::Int24Packed, 0x15bbf3f0d96244a3ull},
    {"impulse", 48000, 4096, SampleFormat::Int16, 0x93a8e2172ed146feull},
    {"null", 48000, 4096, SampleFormat::Float32, 0x554c91a7294cb577ull},
    {"noise", 44100, 22050, SampleFormat::Int16, 0xc918aae891d8fde8ull},
    {"silence", 48000, 1000, SampleFormat::Int32, 0xabc851001e8b1d1full},
};

OfflineResult render_preset(const char* preset, std::uint32_t rate, std::uint64_t frames, SampleFormat format,
                            std::uint32_t callback = 256, unsigned workers = 0) {
    const auto graph = make_preset(preset);
    REQUIRE(graph.has_value());
    OfflineOptions o;
    o.sample_rate = rate;
    o.frames = frames;
    o.format = format;
    o.callback_frames = callback;
    o.workers = workers;
    return render_offline(*graph, o);
}

} // namespace

TEST_CASE("tier-1 render hashes match the recorded values", "[render][tier1][hash]") {
    for (const GoldenCase& g : kGolden) {
        const OfflineResult r = render_preset(g.preset, g.rate, g.frames, g.format);
        INFO(g.preset << " " << g.rate << " Hz " << hp::audio::to_string(g.format) << ": got 0x" << hp::audio::hash_hex(r.hash));
        std::printf("render %-8s %6u Hz %-9s %6llu frames  fnv1a64 %s\n", g.preset, g.rate, hp::audio::to_string(g.format),
                    static_cast<unsigned long long>(g.frames), hp::audio::hash_hex(r.hash).c_str());
        CHECK(r.frames == g.frames);
        CHECK(r.hash == g.hash);
    }
}

TEST_CASE("render output does not depend on callback size or helper threads", "[render][tier1][determinism]") {
    const OfflineResult reference = render_preset("mix", 48000, 24000, SampleFormat::Float32);
    for (const std::uint32_t callback : {17u, 256u, 1000u, 4096u}) {
        for (const unsigned workers : {0u, 3u}) {
            INFO("callback " << callback << ", workers " << workers);
            const OfflineResult r = render_preset("mix", 48000, 24000, SampleFormat::Float32, callback, workers);
            CHECK(r.hash == reference.hash);
            CHECK(r.wav == reference.wav);
        }
    }
    // And on a second run with fresh node state.
    CHECK(render_preset("mix", 48000, 24000, SampleFormat::Float32).hash == reference.hash);
}

TEST_CASE("latency compensation aligns parallel paths to the sample", "[render][tier1][latency]") {
    const OfflineResult r = render_preset("impulse", 48000, 4096, SampleFormat::Float32);
    CHECK(r.plan_latency == 2000);
    const auto wav = hp::audio::decode_wav(r.wav);
    REQUIRE(wav.has_value());
    REQUIRE(wav->frames == 4096);
    for (std::uint32_t c = 0; c < 2; ++c) {
        for (std::size_t f = 0; f < 4096; ++f) {
            const float expected = f == 2000 ? 1.0f : 0.0f;
            if (wav->channels[c][f] != expected) {
                FAIL("channel " << c << " frame " << f << " is " << wav->channels[c][f]);
            }
        }
    }
}

TEST_CASE("the inverted delayed path nulls to digital silence", "[render][tier1][latency]") {
    // Latency-compensation null test: one of two identical paths carries 2000 samples of latency; the
    // compensated difference must be exactly zero.
    const OfflineResult r = render_preset("null", 48000, 8192, SampleFormat::Float32);
    CHECK(r.plan_latency == 2000);
    CHECK(r.peak == 0.0f);
    const auto wav = hp::audio::decode_wav(r.wav);
    REQUIRE(wav.has_value());
    for (const auto& channel : wav->channels) {
        for (const float v : channel) {
            REQUIRE(v == 0.0f);
        }
    }
}

TEST_CASE("presets are listed, described and validated", "[render]") {
    const std::vector<std::string_view> names = preset_names();
    CHECK(names.size() == 5);
    for (const std::string_view name : names) {
        CHECK_FALSE(preset_description(name).empty());
        CHECK(make_preset(name).has_value());
    }
    CHECK_FALSE(make_preset("no-such-graph").has_value());
    CHECK(preset_description("no-such-graph").empty());

    const auto graph = make_preset("silence");
    REQUIRE(graph.has_value());
    OfflineOptions bad;
    bad.callback_frames = 0;
    CHECK_THROWS_AS(render_offline(*graph, bad), std::invalid_argument);
    auto broken = *make_preset("silence");
    broken.connect(2, 1); // creates a cycle
    CHECK_THROWS_AS(render_offline(broken, OfflineOptions{}), std::runtime_error);
}

TEST_CASE("the mix preset stays below full scale", "[render]") {
    const OfflineResult r = render_preset("mix", 48000, 48000, SampleFormat::Float32);
    CHECK(r.peak > 0.01f);
    CHECK(r.peak < 1.0f);
}
