// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// UI view model of the timeline: the tracks to show, their peak caches and the deterministic
// placeholder signal that stands in for decoded media until media decoding exists.
//
// Qt-free: standard library and handuPHASE core only, so that it can be tested and reused by any
// drawing back end.

#pragma once

#include "hp/peaks/peak_cache.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hp::project {
struct Project;
}

namespace hp::ui {

/// One sample of the placeholder signal of a track: decaying noise bursts on a beat grid, with a
/// level per beat that depends on `seed`. Pure integer and float arithmetic; real-time safe and
/// the same for the same arguments on every run.
[[nodiscard]] float placeholder_sample(std::uint64_t seed, std::int64_t frame, std::uint32_t beat_frames) noexcept;

enum class TrackRole : std::uint8_t { audio, instrument, bus };

struct TimelineTrack {
    std::string id;
    std::string name;
    TrackRole role = TrackRole::audio;
    std::uint64_t seed = 0;       ///< placeholder signal seed
    double gain = 1.0;            ///< linear, from the project
    bool mute = false;
    bool solo = false;
    std::shared_ptr<const peaks::PeakCache> peaks; ///< null for buses (no waveform)
};

struct TimelineModel {
    std::string name;                ///< project name
    double sample_rate = 48000.0;
    std::uint32_t beat_frames = 24000; ///< frames per beat of the placeholder signal
    std::uint64_t length_frames = 0;   ///< timeline length shown
    std::vector<TimelineTrack> tracks;
};

/// FNV-1a 64-bit hash of a string (placeholder seeds from track IDs).
[[nodiscard]] std::uint64_t fnv1a64(const std::string& text) noexcept;

/// Not real-time. Builds the peak cache of a track's placeholder signal over `frames` frames.
[[nodiscard]] std::shared_ptr<const peaks::PeakCache> build_placeholder_peaks(std::uint64_t seed, std::uint64_t frames,
                                                                             std::uint32_t beat_frames);

/// Not real-time. A demonstration session with `tracks` tracks of `seconds` seconds.
[[nodiscard]] TimelineModel make_demo_model(std::uint32_t tracks, double seconds, double sample_rate = 48000.0);

/// Not real-time. The tracks of a loaded project (opaque tracks of unknown kinds are skipped), each
/// with a placeholder waveform of `seconds` seconds.
[[nodiscard]] TimelineModel make_project_model(const project::Project& project, double seconds);

} // namespace hp::ui
