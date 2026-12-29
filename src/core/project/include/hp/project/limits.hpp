// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Product maxima for a project and the decoder limits derived from them (ADR 0006, item 3).
//
// A project is untrusted input: it may come from another user. Every limit the decoder and the
// validator apply is derived from the product maxima below, so a document that the application
// itself could have written is always accepted and anything larger is rejected before it
// reaches the model or the engine.
//
// The maxima are provisional working values. They are deliberately generous for a desktop
// project and will be revised when the product's own targets are fixed; changing them here
// changes every derived limit consistently.

#pragma once

#include <cstddef>
#include <cstdint>

namespace hp::project {

/// The largest project the product supports. Counts are totals for the whole project.
struct ProductMaxima {
    std::uint32_t tracks = 1024;                 ///< audio, instrument and bus tracks
    std::uint32_t clips = 100'000;               ///< all clips on all tracks
    std::uint32_t notes = 1'000'000;             ///< all notes in all clips
    std::uint32_t automation_points = 1'000'000; ///< all points in all lanes
    std::uint32_t automation_lanes = 8192;       ///< all lanes on all tracks
    std::uint32_t media_references = 20'000;     ///< recorded, imported and external media
    std::uint32_t plugins_per_track = 64;        ///< insert slots on one track
    std::uint64_t document_bytes = 128ull << 20; ///< size of project.hdp.json
    std::uint64_t timeline_ticks = 1ull << 40;   ///< latest end of any event, in ticks
    std::uint64_t media_samples = 1ull << 40;    ///< length of one media file, in sample frames
    std::uint32_t name_bytes = 1024;             ///< a track, clip, plugin or project name (UTF-8)
    std::uint32_t path_bytes = 4096;             ///< a stored path (UTF-8)
    std::uint32_t inline_state_bytes = 64u << 10; ///< plugin state above this goes to state/
    std::uint64_t state_file_bytes = 1ull << 30; ///< one plugin state file in state/
};

/// Limits applied while decoding JSON text, before any model object exists.
struct DecodeLimits {
    std::uint64_t max_document_bytes = 0; ///< input length
    std::uint32_t max_depth = 0;          ///< nesting of arrays and objects
    std::uint64_t max_string_bytes = 0;   ///< one string or key, after unescaping
    std::uint64_t max_array_elements = 0; ///< one array
    std::uint32_t max_object_members = 0; ///< one object
    std::uint64_t max_values = 0;         ///< all values in the document
    std::uint64_t max_memory_bytes = 0;   ///< estimated memory of the decoded tree
};

/// Base64 text length of `bytes` bytes of binary data (with padding).
[[nodiscard]] constexpr std::uint64_t base64_length(std::uint64_t bytes) noexcept {
    return ((bytes + 2) / 3) * 4;
}

/// The product maxima in force.
[[nodiscard]] constexpr ProductMaxima product_maxima() noexcept {
    return ProductMaxima{};
}

/// Derives the decoder limits from a set of maxima.
[[nodiscard]] constexpr DecodeLimits derive_decode_limits(const ProductMaxima& m) noexcept {
    DecodeLimits l;
    l.max_document_bytes = m.document_bytes;
    // The schema nests about eight levels deep. Extension areas keep data written by newer
    // versions, which may nest further; 64 leaves room for that and keeps the parser's own
    // state small.
    l.max_depth = 64;
    // The longest legitimate string is inline plugin state in base64; paths and names are
    // shorter. Leave room for a newer writer's slightly larger strings.
    const std::uint64_t inline_state = base64_length(m.inline_state_bytes);
    const std::uint64_t longest = inline_state > m.path_bytes ? inline_state : m.path_bytes;
    l.max_string_bytes = longest * 2;
    // The longest array is the note list of a single clip, or the point list of a lane.
    const std::uint64_t notes = m.notes;
    const std::uint64_t points = m.automation_points;
    l.max_array_elements = notes > points ? notes : points;
    // Schema objects have a few dozen keys at most; unknown keys from newer versions are kept,
    // but an object with thousands of members is not a project.
    l.max_object_members = 1024;
    // Values per entity (with slack for extension data): note 6, point 4, clip 16, lane 8,
    // track 48, media reference 24, plugin slot 16; plus a fixed allowance.
    l.max_values = std::uint64_t{m.notes} * 6 + std::uint64_t{m.automation_points} * 4 +
                   std::uint64_t{m.clips} * 16 + std::uint64_t{m.automation_lanes} * 8 +
                   std::uint64_t{m.tracks} * (48 + std::uint64_t{m.plugins_per_track} * 16) +
                   std::uint64_t{m.media_references} * 24 + 65'536;
    // A decoded tree takes several times the space of its text. The budget allows the largest
    // permitted document plus the per-value overhead of the largest permitted value count.
    l.max_memory_bytes = m.document_bytes * 2 + l.max_values * 64;
    return l;
}

/// Decoder limits for the product maxima in force.
[[nodiscard]] constexpr DecodeLimits default_decode_limits() noexcept {
    return derive_decode_limits(product_maxima());
}

} // namespace hp::project
