// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The persisted project model: the data that project.hdp.json stores.
//
// Conventions (ADR 0006, item 2):
//   * Entities have stable string IDs (1 to 64 characters from [A-Za-z0-9_-]), unique in the
//     project. They never change once assigned.
//   * Musical time is in integer ticks (`ticks_per_quarter` per quarter note). Positions in
//     sample frames are 64-bit integers and are written as decimal strings, so that readers
//     whose numbers are IEEE doubles do not lose precision.
//   * Every object keeps the members this version does not know in `ext`, in their original
//     order, and writes them back unchanged after its own members. Tracks and clips of a kind
//     this version does not know are kept whole in `opaque`.
//   * Plugin state up to the inline threshold is stored inline as base64 text and kept as that
//     text: it is never decoded and re-encoded. Larger state lives in state/<sha256>.bin.

#pragma once

#include "hp/project/json.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hp::project {

/// Unknown members of an object, in their original order. Always a JSON object (possibly
/// empty).
using Extension = Json;

struct Note {
    std::int64_t time = 0;     ///< ticks from the clip start
    std::int64_t duration = 1; ///< ticks, > 0
    std::int32_t key = 60;     ///< 0..127
    std::int32_t velocity = 100; ///< 1..127
    Extension ext = Json::object();
};

struct AutomationPoint {
    std::int64_t time = 0; ///< ticks from the project start
    double value = 0.0;    ///< normalised 0..1
    Extension ext = Json::object();
};

struct AutomationLane {
    std::string id;
    std::string target; ///< parameter address, for example "gain" or "<slot id>/<param id>"
    std::vector<AutomationPoint> points; ///< strictly increasing time
    Extension ext = Json::object();
};

enum class ClipKind : std::uint8_t { audio, midi };

struct Clip {
    std::string id;
    std::string name;
    ClipKind kind = ClipKind::midi;
    std::int64_t start = 0;  ///< ticks
    std::int64_t length = 1; ///< ticks, > 0
    std::string media;       ///< audio clips: media reference ID
    std::int64_t source_offset = 0; ///< audio clips: first sample frame used
    std::vector<Note> notes; ///< MIDI clips
    Extension ext = Json::object();
    /// A clip of a kind this version does not know, kept whole. When set, only `id` is
    /// meaningful and the other members are ignored.
    std::optional<Json> opaque;
};

enum class StateStorage : std::uint8_t { none, inline_base64, file };

struct PluginState {
    StateStorage storage = StateStorage::none;
    std::uint64_t size = 0;  ///< decoded size in bytes
    std::string sha256;      ///< lower-case hex of the decoded bytes
    std::string base64;      ///< inline_base64: the stored text, kept verbatim
    Extension ext = Json::object();
};

struct PluginSlot {
    std::string id;
    std::string plugin; ///< plugin identifier as reported by the plugin
    std::string name;
    bool bypass = false;
    PluginState state;
    Extension ext = Json::object();
};

enum class TrackKind : std::uint8_t { audio, instrument, bus };

struct Track {
    std::string id;
    std::string name;
    TrackKind kind = TrackKind::audio;
    double gain = 1.0; ///< linear, 0..16
    double pan = 0.0;  ///< -1..1
    bool mute = false;
    bool solo = false;
    std::string output; ///< ID of a bus track, or empty for the main output
    std::vector<PluginSlot> plugins;
    std::vector<Clip> clips;
    std::vector<AutomationLane> automation;
    Extension ext = Json::object();
    /// A track of a kind this version does not know, kept whole (see Clip::opaque).
    std::optional<Json> opaque;
};

enum class MediaLocation : std::uint8_t { bundle, external };

struct MediaReference {
    std::string id;
    MediaLocation location = MediaLocation::bundle;
    /// bundle: relative path inside the project ("media/recorded/take 1.wav").
    /// external: absolute path as recorded on the machine that saved the project.
    std::string path;
    std::uint64_t size = 0;           ///< bytes
    std::int64_t length_samples = 0;  ///< sample frames
    std::int64_t sample_rate = 48000; ///< of the file
    std::string sha256;               ///< lower-case hex of the file, or empty if unknown
    /// external only: hints for finding a moved file again.
    std::string hint_relative; ///< path relative to the project folder at save time
    std::string hint_volume;   ///< volume label or identifier at save time
    Extension ext = Json::object();
};

struct Tempo {
    double bpm = 120.0;
    std::int32_t numerator = 4;
    std::int32_t denominator = 4;
    Extension ext = Json::object();
};

struct Project {
    std::string id;
    std::string name;
    std::int64_t sample_rate = 48000;
    std::int64_t ticks_per_quarter = 960;
    Tempo tempo;
    std::vector<MediaReference> media;
    std::vector<Track> tracks;
    Extension ext = Json::object();        ///< unknown members of "project"
    Extension header_ext = Json::object(); ///< unknown members of the document root
    /// Not stored. Set by load_document() for a document of a newer schema (see
    /// LoadResult::read_only); serialize_document(), and so every save and snapshot, refuses such
    /// a project with LoadError::too_new. A caller that deliberately converts the project to this
    /// build's schema (accepting that it is then written as that schema) clears it first.
    bool read_only = false;
};

/// True if `id` is a valid entity ID.
[[nodiscard]] bool is_valid_entity_id(std::string_view id) noexcept;

/// Relative path of the state file for a digest: "state/<sha256>.bin".
[[nodiscard]] std::string state_file_path(std::string_view sha256);

/// Fills `state` for `bytes`: inline base64 up to the inline threshold, otherwise a file
/// reference (the caller writes the file, see Bundle::put_state()).
void assign_plugin_state(PluginState& state, std::string_view bytes);

} // namespace hp::project
