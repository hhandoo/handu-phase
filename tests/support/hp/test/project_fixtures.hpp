// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Deterministic project fixtures for tests, fuzz seeds and the kill test.

#pragma once

#include "hp/project/model.hpp"

#include <cstdint>
#include <string>

namespace hp::test {

struct FixtureSize {
    std::uint32_t audio_tracks = 2;
    std::uint32_t instrument_tracks = 2;
    std::uint32_t buses = 1;
    std::uint32_t clips_per_track = 2;
    std::uint32_t notes_per_clip = 16;
    std::uint32_t points_per_lane = 8;
    std::uint32_t inline_state_bytes = 300; ///< per instrument plugin
    bool file_state = true;                 ///< one plugin with state above the inline threshold
    bool extensions = true;                 ///< unknown members on several objects
};

/// A project that uses every part of the schema. The same seed always gives the same project.
[[nodiscard]] project::Project make_project(std::uint64_t seed, const FixtureSize& size = {});

/// Bytes of the file-based plugin state of make_project(seed, size) (empty if none).
[[nodiscard]] std::string file_state_bytes(std::uint64_t seed);

/// A project of roughly `bytes` canonical bytes whose name and content depend on `generation`.
[[nodiscard]] project::Project make_generation(std::uint64_t generation, std::uint64_t approx_bytes);

/// Generation number stored by make_generation(), or -1.
[[nodiscard]] std::int64_t generation_of(const project::Project& p);

} // namespace hp::test
