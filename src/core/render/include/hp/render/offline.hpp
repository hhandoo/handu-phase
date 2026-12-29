// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_render: named graph presets and the deterministic offline renderer behind hp-render.
//
// Offline rendering drives the same Engine and RenderPlan as live playback: the graph is
// compiled, published, and the engine is called with fixed-size callbacks on the calling thread
// (plus optional helper threads). The result is encoded as a canonical WAV file in memory and
// hashed. For a given build and platform the bytes are identical whatever the callback size or
// number of helper threads; the presets use only node arithmetic that is also identical
// across the supported x86-64 compilers, so their hashes are checked against fixed values in the
// tests.
//
// Until the project format exists (M2.3), graphs come from the presets below.
//
// Core library: C++20 standard library only. No file I/O: writing the file is the caller's job.

#pragma once

#include "hp/audio/sample_format.hpp"
#include "hp/engine/graph.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hp::render {

struct PresetOptions {
    std::uint32_t channels = 2;
    std::uint32_t max_block = 1024;
    std::uint32_t filter_iterations = 4; ///< cost knob of the "mix" preset
};

/// Names accepted by make_preset(), in display order.
[[nodiscard]] std::vector<std::string_view> preset_names();
/// One-line description of a preset (empty for an unknown name).
[[nodiscard]] std::string_view preset_description(std::string_view name) noexcept;

/// Builds a fresh graph (fresh node state) for a preset; empty for an unknown name.
///   mix      16 noise sources -> filters -> 4 group buses -> master, with a send bus and two
///            look-ahead nodes, so latency compensation is exercised
///   impulse  an impulse on two parallel paths, one through a 2000-sample look-ahead node; with
///            compensation the output is a single 1.0 sample at frame 2000
///   null     like impulse, with the delayed path inverted: compensated output is all zero
///   noise    one noise source at -12 dBFS
///   silence  a silent source
[[nodiscard]] std::optional<engine::GraphDesc> make_preset(std::string_view name, const PresetOptions& options = {});

struct OfflineOptions {
    std::uint32_t sample_rate = 48000;
    std::uint64_t frames = 48000;
    std::uint32_t callback_frames = 256; ///< size of each engine call
    unsigned workers = 0;                ///< helper threads (0: render on the calling thread only)
    audio::SampleFormat format = audio::SampleFormat::Float32; ///< WAV sample format
};

struct OfflineResult {
    std::vector<std::byte> wav; ///< complete WAV file
    std::uint64_t hash = 0;     ///< fnv1a64 of `wav`
    std::uint64_t frames = 0;
    std::uint32_t channels = 0;
    std::uint32_t plan_latency = 0; ///< RenderPlan::output_latency()
    float peak = 0.0f;              ///< largest absolute float sample before encoding
};

/// Not real-time. Prepares every node, compiles the graph and renders it. Throws
/// std::invalid_argument for invalid options and std::runtime_error (with the compiler's
/// message) if the graph does not compile.
[[nodiscard]] OfflineResult render_offline(const engine::GraphDesc& graph, const OfflineOptions& options);

} // namespace hp::render
