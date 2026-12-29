// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/test/project_fixtures.hpp"

#include "hp/project/limits.hpp"
#include "hp/project/sha256.hpp"

#include <string>

namespace hp::test {

using namespace hp::project;

namespace {

/// SplitMix64: small, deterministic, good enough for fixtures.
class Rng {
public:
    explicit Rng(std::uint64_t seed) noexcept : s_(seed) {}
    std::uint64_t next() noexcept {
        std::uint64_t z = (s_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    std::int64_t range(std::int64_t lo, std::int64_t hi) noexcept {
        return lo + static_cast<std::int64_t>(next() % static_cast<std::uint64_t>(hi - lo + 1));
    }
    double unit() noexcept { return static_cast<double>(next() >> 11) / 9007199254740992.0; }

private:
    std::uint64_t s_;
};

std::string bytes_of(std::uint64_t seed, std::size_t n) {
    Rng r(seed);
    std::string s(n, '\0');
    for (char& c : s) {
        c = static_cast<char>(r.next() & 0xFFu);
    }
    return s;
}

std::string id(const char* prefix, std::uint64_t n) {
    return std::string(prefix) + std::to_string(n);
}

} // namespace

std::string file_state_bytes(std::uint64_t seed) {
    return bytes_of(seed ^ 0xF11Eull, product_maxima().inline_state_bytes + 1000);
}

Project make_project(std::uint64_t seed, const FixtureSize& size) {
    Rng r(seed);
    Project p;
    p.id = id("prj", seed);
    p.name = "Fixture " + std::to_string(seed) + " \xC3\xA9t\xC3\xA9"; // "été": non-ASCII text
    p.sample_rate = 48000;
    p.ticks_per_quarter = 960;
    p.tempo.bpm = 96.5 + static_cast<double>(seed % 40);
    p.tempo.numerator = 7;
    p.tempo.denominator = 8;

    std::uint64_t next = 1;
    for (std::uint32_t i = 0; i < size.audio_tracks; ++i) {
        MediaReference m;
        m.id = id("med", next++);
        m.location = MediaLocation::bundle;
        m.path = "media/recorded/take " + std::to_string(i + 1) + ".wav";
        m.size = 1'000'000 + static_cast<std::uint64_t>(i) * 17;
        m.length_samples = (std::int64_t{1} << 40) - 12345; // above 2^32: written as a string
        m.sample_rate = 48000;
        m.sha256 = sha256_hex(m.path);
        p.media.push_back(std::move(m));
    }
    {
        MediaReference m;
        m.id = id("med", next++);
        m.location = MediaLocation::external;
        m.path = "/library/samples/kick.wav";
        m.size = 4242;
        m.length_samples = 2121;
        m.sample_rate = 44100;
        m.hint_relative = "../samples/kick.wav";
        m.hint_volume = "Samples";
        p.media.push_back(std::move(m));
    }

    std::vector<std::string> buses;
    for (std::uint32_t b = 0; b < size.buses; ++b) {
        Track t;
        t.id = id("bus", next++);
        t.name = "Bus " + std::to_string(b + 1);
        t.kind = TrackKind::bus;
        t.gain = 0.5;
        buses.push_back(t.id);
        p.tracks.push_back(std::move(t));
    }
    if (buses.size() > 1) {
        p.tracks[1].output = buses[0]; // a bus feeding another bus
    }

    for (std::uint32_t i = 0; i < size.audio_tracks; ++i) {
        Track t;
        t.id = id("trk", next++);
        t.name = "Audio " + std::to_string(i + 1);
        t.kind = TrackKind::audio;
        t.gain = 0.1 + r.unit();
        t.pan = r.unit() * 2.0 - 1.0;
        t.mute = (i % 3) == 1;
        t.output = buses.empty() ? std::string() : buses[i % buses.size()];
        for (std::uint32_t c = 0; c < size.clips_per_track; ++c) {
            Clip clip;
            clip.id = id("clp", next++);
            clip.name = "Take " + std::to_string(c + 1);
            clip.kind = ClipKind::audio;
            clip.start = static_cast<std::int64_t>(c) * 3840 * 4;
            clip.length = 3840 * 2 + r.range(0, 960);
            clip.media = p.media[i].id;
            clip.source_offset = (std::int64_t{1} << 33) + r.range(0, 1000);
            t.clips.push_back(std::move(clip));
        }
        AutomationLane lane;
        lane.id = id("lan", next++);
        lane.target = "gain";
        std::int64_t time = 0;
        for (std::uint32_t k = 0; k < size.points_per_lane; ++k) {
            time += r.range(1, 960);
            lane.points.push_back(AutomationPoint{time, r.unit(), Json::object()});
        }
        t.automation.push_back(std::move(lane));
        p.tracks.push_back(std::move(t));
    }

    for (std::uint32_t i = 0; i < size.instrument_tracks; ++i) {
        Track t;
        t.id = id("trk", next++);
        t.name = "Instrument " + std::to_string(i + 1);
        t.kind = TrackKind::instrument;
        t.solo = i == 0;
        PluginSlot synth;
        synth.id = id("plg", next++);
        synth.plugin = "org.example.synth";
        synth.name = "Synth";
        assign_plugin_state(synth.state, bytes_of(seed * 31 + i, size.inline_state_bytes));
        t.plugins.push_back(std::move(synth));
        PluginSlot fx;
        fx.id = id("plg", next++);
        fx.plugin = "org.example.delay";
        fx.name = "Delay";
        fx.bypass = true;
        t.plugins.push_back(std::move(fx));
        if (size.file_state && i == 0) {
            PluginSlot big;
            big.id = id("plg", next++);
            big.plugin = "org.example.sampler";
            big.name = "Sampler";
            assign_plugin_state(big.state, file_state_bytes(seed));
            t.plugins.push_back(std::move(big));
        }
        for (std::uint32_t c = 0; c < size.clips_per_track; ++c) {
            Clip clip;
            clip.id = id("clp", next++);
            clip.name = "Pattern " + std::to_string(c + 1);
            clip.kind = ClipKind::midi;
            clip.start = static_cast<std::int64_t>(c) * 3840 * 4;
            clip.length = 3840 * 4;
            for (std::uint32_t n = 0; n < size.notes_per_clip; ++n) {
                Note note;
                note.time = r.range(0, 3840 * 4 - 1);
                note.duration = r.range(1, 960);
                note.key = static_cast<std::int32_t>(r.range(24, 100));
                note.velocity = static_cast<std::int32_t>(r.range(1, 127));
                clip.notes.push_back(std::move(note));
            }
            t.clips.push_back(std::move(clip));
        }
        p.tracks.push_back(std::move(t));
    }

    if (size.extensions) {
        // Members a newer version might have written; they must survive a round trip.
        p.header_ext["x.future.header"] = "kept";
        p.ext["x.future.markers"] = Json::array({Json::object({{"at", 960}, {"label", "Intro"}})});
        p.tempo.ext["x.future.swing"] = 0.125;
        p.media.front().ext["x.future.channels"] = 2;
        p.tracks.back().ext["x.future.colour"] = "#40a0ff";
        if (!p.tracks.back().clips.empty() && !p.tracks.back().clips.front().notes.empty()) {
            p.tracks.back().clips.front().notes.front().ext["x.future.probability"] = 0.75;
        }
    }
    return p;
}

Project make_generation(std::uint64_t generation, std::uint64_t approx_bytes) {
    FixtureSize size;
    size.audio_tracks = 2;
    size.instrument_tracks = 4;
    size.buses = 2;
    size.clips_per_track = 4;
    size.file_state = false;
    // Roughly 110 bytes per canonical note.
    const std::uint64_t notes = approx_bytes / 110 / (size.instrument_tracks * size.clips_per_track);
    // Vary the size between generations so that a torn write is always visible.
    size.notes_per_clip = static_cast<std::uint32_t>(notes + generation % 7);
    Project p = make_project(generation + 1000, size);
    p.id = "kill-test";
    p.name = "Generation " + std::to_string(generation);
    p.ext["x.test.generation"] = static_cast<std::int64_t>(generation);
    return p;
}

std::int64_t generation_of(const Project& p) {
    if (!p.ext.is_object()) {
        return -1;
    }
    for (const auto& [key, value] : p.ext.get_ref<const Json::object_t&>()) {
        if (key == "x.test.generation" && value.is_number_integer()) {
            return value.get<std::int64_t>();
        }
    }
    return -1;
}

} // namespace hp::test
