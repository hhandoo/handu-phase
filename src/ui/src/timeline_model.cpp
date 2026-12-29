// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "timeline_model.hpp"

#include "hp/project/model.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>

namespace hp::ui {

namespace {

std::uint64_t mix64(std::uint64_t x) noexcept {
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return x;
}

TrackRole role_of(project::TrackKind kind) noexcept {
    switch (kind) {
    case project::TrackKind::audio: return TrackRole::audio;
    case project::TrackKind::instrument: return TrackRole::instrument;
    case project::TrackKind::bus: return TrackRole::bus;
    }
    return TrackRole::audio;
}

} // namespace

float placeholder_sample(std::uint64_t seed, std::int64_t frame, std::uint32_t beat_frames) noexcept {
    if (frame < 0 || beat_frames == 0) {
        return 0.0f;
    }
    const auto f = static_cast<std::uint64_t>(frame);
    const std::uint64_t beat = f / beat_frames;
    const std::uint64_t pos = f % beat_frames;
    const std::uint64_t h = mix64(seed ^ (beat * 0x9E3779B97F4A7C15ull));
    if ((h & 7u) == 0) {
        return 0.0f; // a rest
    }
    const float level = 0.15f + 0.75f * static_cast<float>((h >> 40) & 0xFFFFFFu) / 16777216.0f;
    const float t = 1.0f - static_cast<float>(pos) / static_cast<float>(beat_frames);
    const float envelope = t * t * t;
    const std::uint64_t n = mix64(seed + f * 0xD1B54A32D192ED03ull);
    const float noise = static_cast<float>((n >> 40) & 0xFFFFFFu) / 8388608.0f - 1.0f;
    return level * envelope * noise;
}

std::uint64_t fnv1a64(const std::string& text) noexcept {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : text) {
        h ^= static_cast<unsigned char>(c);
        h *= 0x100000001b3ull;
    }
    return h;
}

std::shared_ptr<const peaks::PeakCache> build_placeholder_peaks(std::uint64_t seed, std::uint64_t frames,
                                                               std::uint32_t beat_frames) {
    std::vector<float> samples(static_cast<std::size_t>(frames));
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = placeholder_sample(seed, static_cast<std::int64_t>(i), beat_frames);
    }
    return std::make_shared<const peaks::PeakCache>(peaks::PeakCache::build(samples));
}

TimelineModel make_demo_model(std::uint32_t tracks, double seconds, double sample_rate) {
    static constexpr std::string_view kNames[] = {"Kick",  "Snare", "Hats",  "Bass",   "Keys",  "Pad",
                                                  "Lead",  "Vocal", "Choir", "Guitar", "Brass", "Strings",
                                                  "Perc",  "FX",    "Room",  "Sub"};
    TimelineModel model;
    model.name = "Demo session";
    model.sample_rate = sample_rate;
    model.beat_frames = static_cast<std::uint32_t>(sample_rate / 2.0); // 120 BPM
    model.length_frames = static_cast<std::uint64_t>(std::max(1.0, seconds * sample_rate));
    for (std::uint32_t i = 0; i < tracks; ++i) {
        TimelineTrack t;
        t.id = "demo-" + std::to_string(i + 1);
        t.name = std::string(kNames[i % std::size(kNames)]);
        if (i >= std::size(kNames)) {
            t.name += " " + std::to_string(i / std::size(kNames) + 1);
        }
        t.role = TrackRole::audio;
        t.seed = fnv1a64(t.id);
        t.peaks = build_placeholder_peaks(t.seed, model.length_frames, model.beat_frames);
        model.tracks.push_back(std::move(t));
    }
    return model;
}

TimelineModel make_project_model(const project::Project& project, double seconds) {
    TimelineModel model;
    model.name = project.name;
    model.sample_rate = static_cast<double>(std::clamp<std::int64_t>(project.sample_rate, 8000, 384000));
    const double bpm = std::isfinite(project.tempo.bpm) ? std::clamp(project.tempo.bpm, 20.0, 400.0) : 120.0;
    model.beat_frames = static_cast<std::uint32_t>(model.sample_rate * 60.0 / bpm);
    model.length_frames = static_cast<std::uint64_t>(std::max(1.0, seconds * model.sample_rate));
    for (const project::Track& track : project.tracks) {
        if (track.opaque) {
            continue;
        }
        TimelineTrack t;
        t.id = track.id;
        t.name = track.name.empty() ? track.id : track.name;
        t.role = role_of(track.kind);
        t.seed = fnv1a64(track.id);
        t.gain = track.gain;
        t.mute = track.mute;
        t.solo = track.solo;
        if (t.role != TrackRole::bus) {
            t.peaks = build_placeholder_peaks(t.seed, model.length_frames, model.beat_frames);
        }
        model.tracks.push_back(std::move(t));
    }
    return model;
}

} // namespace hp::ui
