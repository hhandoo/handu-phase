// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/document.hpp"

#include "hp/project/bundle_path.hpp"
#include "hp/project/encoding.hpp"
#include "hp/project/sha256.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifndef HP_VERSION_STRING
#define HP_VERSION_STRING "0.0.0"
#endif

namespace hp::project {

std::string_view writer_name() noexcept {
    return "handuPHASE " HP_VERSION_STRING;
}

std::string_view load_error_name(LoadError e) noexcept {
    switch (e) {
    case LoadError::none: return "none";
    case LoadError::decode: return "decode";
    case LoadError::not_a_project: return "not_a_project";
    case LoadError::bad_header: return "bad_header";
    case LoadError::too_new: return "too_new";
    case LoadError::too_old: return "too_old";
    case LoadError::migration: return "migration";
    case LoadError::schema: return "schema";
    case LoadError::limits: return "limits";
    case LoadError::invalid: return "invalid";
    case LoadError::internal: return "internal";
    }
    return "unknown";
}

namespace {

// ---- member names, in schema (write) order ------------------------------------------------------

constexpr std::array<std::string_view, 5> kRootKeys = {"format", "schema", "minReader", "writer",
                                                       "project"};
constexpr std::array<std::string_view, 7> kProjectKeys = {
    "id", "name", "sampleRate", "ticksPerQuarter", "tempo", "media", "tracks"};
constexpr std::array<std::string_view, 3> kTempoKeys = {"bpm", "numerator", "denominator"};
constexpr std::array<std::string_view, 9> kMediaKeys = {
    "id", "location", "path", "size", "lengthSamples", "sampleRate", "sha256", "hintRelative",
    "hintVolume"};
constexpr std::array<std::string_view, 11> kTrackKeys = {
    "id", "name", "kind", "gain", "pan", "mute", "solo", "output", "plugins", "clips", "automation"};
constexpr std::array<std::string_view, 5> kPluginKeys = {"id", "plugin", "name", "bypass", "state"};
constexpr std::array<std::string_view, 5> kStateKeys = {"storage", "size", "sha256", "data", "file"};
constexpr std::array<std::string_view, 8> kClipKeys = {
    "id", "name", "kind", "start", "length", "media", "sourceOffset", "notes"};
constexpr std::array<std::string_view, 4> kNoteKeys = {"time", "duration", "key", "velocity"};
constexpr std::array<std::string_view, 3> kLaneKeys = {"id", "target", "points"};
constexpr std::array<std::string_view, 2> kPointKeys = {"time", "value"};

template <std::size_t N>
int key_index(std::string_view key, const std::array<std::string_view, N>& names) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
        if (names[i] == key) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

template <std::size_t N>
bool ext_collides(const Extension& ext, const std::array<std::string_view, N>& names) {
    if (!ext.is_object()) {
        return true;
    }
    for (const auto& member : ext.get_ref<const Json::object_t&>()) {
        if (key_index(member.first, names) >= 0) {
            return true;
        }
    }
    return false;
}

// ---- JSON pointer paths, built only when an error is reported -----------------------------------

struct Path {
    const Path* parent = nullptr;
    std::string_view key;
    std::size_t index = 0;
    bool is_index = false;

    [[nodiscard]] Path operator/(std::string_view k) const noexcept { return Path{this, k, 0, false}; }
    [[nodiscard]] Path operator[](std::size_t i) const noexcept { return Path{this, {}, i, true}; }

    [[nodiscard]] std::string str() const {
        std::string tail;
        for (const Path* p = this; p != nullptr; p = p->parent) {
            if (p->parent == nullptr && !p->is_index && p->key.empty()) {
                break; // the root
            }
            std::string seg = "/";
            if (p->is_index) {
                seg += std::to_string(p->index);
            } else {
                for (const char c : p->key) {
                    if (c == '~') {
                        seg += "~0";
                    } else if (c == '/') {
                        seg += "~1";
                    } else {
                        seg += c;
                    }
                }
            }
            tail.insert(0, seg);
        }
        return tail;
    }
};

// ---- writer -------------------------------------------------------------------------------------

/// Appends a member without searching for an existing one (keys are unique by construction).
void put(Json& object, std::string_view key, Json value) {
    object.get_ref<Json::object_t&>().Container::emplace_back(std::string(key), std::move(value));
}

void put_ext(Json& object, const Extension& ext) {
    if (!ext.is_object()) {
        return;
    }
    for (const auto& member : ext.get_ref<const Json::object_t&>()) {
        put(object, member.first, member.second);
    }
}

std::string samples_text(std::int64_t v) {
    return std::to_string(v);
}

Json note_json(const Note& n) {
    Json j = Json::object();
    j.get_ref<Json::object_t&>().reserve(4 + n.ext.size());
    put(j, "time", n.time);
    put(j, "duration", n.duration);
    put(j, "key", n.key);
    put(j, "velocity", n.velocity);
    put_ext(j, n.ext);
    return j;
}

Json clip_json(const Clip& c) {
    if (c.opaque) {
        return *c.opaque;
    }
    Json j = Json::object();
    put(j, "id", c.id);
    put(j, "name", c.name);
    put(j, "kind", c.kind == ClipKind::audio ? "audio" : "midi");
    put(j, "start", c.start);
    put(j, "length", c.length);
    if (c.kind == ClipKind::audio) {
        put(j, "media", c.media);
        put(j, "sourceOffset", samples_text(c.source_offset));
    } else {
        Json notes = Json::array();
        notes.get_ref<Json::array_t&>().reserve(c.notes.size());
        for (const Note& n : c.notes) {
            notes.push_back(note_json(n));
        }
        put(j, "notes", std::move(notes));
    }
    put_ext(j, c.ext);
    return j;
}

Json state_json(const PluginState& s) {
    Json j = Json::object();
    switch (s.storage) {
    case StateStorage::none:
        put(j, "storage", "none");
        break;
    case StateStorage::inline_base64:
        put(j, "storage", "inline");
        put(j, "size", s.size);
        put(j, "sha256", s.sha256);
        put(j, "data", s.base64);
        break;
    case StateStorage::file:
        put(j, "storage", "file");
        put(j, "size", s.size);
        put(j, "sha256", s.sha256);
        put(j, "file", state_file_path(s.sha256));
        break;
    }
    put_ext(j, s.ext);
    return j;
}

Json plugin_json(const PluginSlot& p) {
    Json j = Json::object();
    put(j, "id", p.id);
    put(j, "plugin", p.plugin);
    put(j, "name", p.name);
    put(j, "bypass", p.bypass);
    put(j, "state", state_json(p.state));
    put_ext(j, p.ext);
    return j;
}

Json lane_json(const AutomationLane& l) {
    Json j = Json::object();
    put(j, "id", l.id);
    put(j, "target", l.target);
    Json points = Json::array();
    points.get_ref<Json::array_t&>().reserve(l.points.size());
    for (const AutomationPoint& p : l.points) {
        Json pj = Json::object();
        put(pj, "time", p.time);
        put(pj, "value", p.value);
        put_ext(pj, p.ext);
        points.push_back(std::move(pj));
    }
    put(j, "points", std::move(points));
    put_ext(j, l.ext);
    return j;
}

std::string_view track_kind_name(TrackKind k) noexcept {
    switch (k) {
    case TrackKind::audio: return "audio";
    case TrackKind::instrument: return "instrument";
    case TrackKind::bus: return "bus";
    }
    return "audio";
}

Json track_json(const Track& t) {
    if (t.opaque) {
        return *t.opaque;
    }
    Json j = Json::object();
    put(j, "id", t.id);
    put(j, "name", t.name);
    put(j, "kind", track_kind_name(t.kind));
    put(j, "gain", t.gain);
    put(j, "pan", t.pan);
    put(j, "mute", t.mute);
    put(j, "solo", t.solo);
    put(j, "output", t.output);
    Json plugins = Json::array();
    for (const PluginSlot& p : t.plugins) {
        plugins.push_back(plugin_json(p));
    }
    put(j, "plugins", std::move(plugins));
    Json clips = Json::array();
    clips.get_ref<Json::array_t&>().reserve(t.clips.size());
    for (const Clip& c : t.clips) {
        clips.push_back(clip_json(c));
    }
    put(j, "clips", std::move(clips));
    Json lanes = Json::array();
    for (const AutomationLane& l : t.automation) {
        lanes.push_back(lane_json(l));
    }
    put(j, "automation", std::move(lanes));
    put_ext(j, t.ext);
    return j;
}

Json media_json(const MediaReference& m) {
    Json j = Json::object();
    put(j, "id", m.id);
    put(j, "location", m.location == MediaLocation::bundle ? "bundle" : "external");
    put(j, "path", m.path);
    put(j, "size", m.size);
    put(j, "lengthSamples", samples_text(m.length_samples));
    put(j, "sampleRate", m.sample_rate);
    put(j, "sha256", m.sha256);
    if (m.location == MediaLocation::external) {
        put(j, "hintRelative", m.hint_relative);
        put(j, "hintVolume", m.hint_volume);
    }
    put_ext(j, m.ext);
    return j;
}

// ---- reader -------------------------------------------------------------------------------------

class Reader {
public:
    explicit Reader(const ProductMaxima& maxima) noexcept : maxima_(maxima) {}

    [[nodiscard]] bool failed() const noexcept { return failed_; }
    [[nodiscard]] LoadError kind() const noexcept { return kind_; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }

    /// A member is missing or has the wrong type or range.
    bool fail(const Path& at, std::string message) { return report(LoadError::schema, at, std::move(message)); }
    /// A count or length exceeds the product maxima.
    bool limit(const Path& at, std::string message) { return report(LoadError::limits, at, std::move(message)); }

    bool object(const Json& v, const Path& at) {
        return v.is_object() || fail(at, "expected an object");
    }
    bool array(const Json& v, const Path& at) {
        return v.is_array() || fail(at, "expected an array");
    }

    bool string(Json& v, const Path& at, std::string& out, std::uint64_t max_bytes) {
        if (!v.is_string()) {
            return fail(at, "expected a string");
        }
        auto& s = v.get_ref<std::string&>();
        if (s.size() > max_bytes) {
            return limit(at, "string longer than the limit");
        }
        out = std::move(s);
        return true;
    }

    bool integer(const Json& v, const Path& at, std::int64_t& out, std::int64_t lo, std::int64_t hi) {
        if (!v.is_number_integer()) {
            return fail(at, "expected an integer");
        }
        const std::int64_t x = v.get<std::int64_t>();
        if (x < lo || x > hi) {
            return fail(at, "integer out of range");
        }
        out = x;
        return true;
    }

    bool int32(const Json& v, const Path& at, std::int32_t& out, std::int32_t lo, std::int32_t hi) {
        std::int64_t x = 0;
        if (!integer(v, at, x, lo, hi)) {
            return false;
        }
        out = static_cast<std::int32_t>(x);
        return true;
    }

    bool uint64(const Json& v, const Path& at, std::uint64_t& out, std::uint64_t hi) {
        std::int64_t x = 0;
        const std::int64_t max = hi > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
                                     ? std::numeric_limits<std::int64_t>::max()
                                     : static_cast<std::int64_t>(hi);
        if (!integer(v, at, x, 0, max)) {
            return false;
        }
        out = static_cast<std::uint64_t>(x);
        return true;
    }

    bool number(const Json& v, const Path& at, double& out) {
        if (v.is_number_float()) {
            out = v.get<double>();
        } else if (v.is_number_integer()) {
            out = static_cast<double>(v.get<std::int64_t>());
        } else {
            return fail(at, "expected a number");
        }
        return true;
    }

    bool boolean(const Json& v, const Path& at, bool& out) {
        if (!v.is_boolean()) {
            return fail(at, "expected true or false");
        }
        out = v.get<bool>();
        return true;
    }

    /// Sample positions are decimal strings: "0" or a non-zero digit followed by digits.
    bool samples(const Json& v, const Path& at, std::int64_t& out) {
        if (!v.is_string()) {
            return fail(at, "expected a decimal string");
        }
        const auto& s = v.get_ref<const std::string&>();
        if (s.empty() || s.size() > 19 || (s.size() > 1 && s[0] == '0')) {
            return fail(at, "expected a decimal string");
        }
        std::int64_t x = 0;
        const auto r = std::from_chars(s.data(), s.data() + s.size(), x);
        if (r.ec != std::errc() || r.ptr != s.data() + s.size() || x < 0) {
            return fail(at, "expected a non-negative decimal string in the 64-bit range");
        }
        out = x;
        return true;
    }

    template <std::size_t N>
    bool missing(std::uint32_t seen, std::uint32_t required, const std::array<std::string_view, N>& names,
                 const Path& at) {
        const std::uint32_t lacking = required & ~seen;
        if (lacking == 0) {
            return true;
        }
        for (std::size_t i = 0; i < N; ++i) {
            if ((lacking >> i) & 1u) {
                return fail(at, "missing member \"" + std::string(names[i]) + "\"");
            }
        }
        return true;
    }

    const ProductMaxima& maxima() const noexcept { return maxima_; }

private:
    bool report(LoadError kind, const Path& at, std::string message) {
        if (!failed_) {
            failed_ = true;
            kind_ = kind;
            path_ = at.str();
            message_ = std::move(message);
        }
        return false;
    }

    const ProductMaxima& maxima_;
    bool failed_ = false;
    LoadError kind_ = LoadError::schema;
    std::string path_;
    std::string message_;
};

constexpr std::uint32_t bits(std::initializer_list<int> indices) {
    std::uint32_t m = 0;
    for (const int i : indices) {
        m |= 1u << static_cast<unsigned>(i);
    }
    return m;
}

void move_to_ext(Extension& ext, const std::string& key, Json& value) {
    ext.get_ref<Json::object_t&>().Container::emplace_back(key, std::move(value));
}

bool read_note(Reader& r, Json& j, const Path& at, Note& n) {
    if (!r.object(j, at)) {
        return false;
    }
    std::uint32_t seen = 0;
    auto& members = j.get_ref<Json::object_t&>();
    for (auto& [key, value] : members) {
        const int i = key_index(key, kNoteKeys);
        const Path p = at / kNoteKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.integer(value, p, n.time, 0, std::numeric_limits<std::int64_t>::max()); break;
        case 1: ok = r.integer(value, p, n.duration, 1, std::numeric_limits<std::int64_t>::max()); break;
        case 2: ok = r.int32(value, p, n.key, 0, 127); break;
        case 3: ok = r.int32(value, p, n.velocity, 1, 127); break;
        default: move_to_ext(n.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    return r.missing(seen, bits({0, 1, 2, 3}), kNoteKeys, at);
}

bool read_point(Reader& r, Json& j, const Path& at, AutomationPoint& pt) {
    if (!r.object(j, at)) {
        return false;
    }
    std::uint32_t seen = 0;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kPointKeys);
        const Path p = at / kPointKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.integer(value, p, pt.time, 0, std::numeric_limits<std::int64_t>::max()); break;
        case 1: ok = r.number(value, p, pt.value); break;
        default: move_to_ext(pt.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    return r.missing(seen, bits({0, 1}), kPointKeys, at);
}

bool read_lane(Reader& r, Json& j, const Path& at, AutomationLane& lane) {
    if (!r.object(j, at)) {
        return false;
    }
    const ProductMaxima& m = r.maxima();
    std::uint32_t seen = 0;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kLaneKeys);
        const Path p = at / kLaneKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.string(value, p, lane.id, 64); break;
        case 1: ok = r.string(value, p, lane.target, m.name_bytes); break;
        case 2: {
            ok = r.array(value, p);
            if (ok) {
                auto& items = value.get_ref<Json::array_t&>();
                lane.points.resize(items.size());
                for (std::size_t k = 0; ok && k < items.size(); ++k) {
                    ok = read_point(r, items[k], p[k], lane.points[k]);
                }
            }
            break;
        }
        default: move_to_ext(lane.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    return r.missing(seen, bits({0, 1, 2}), kLaneKeys, at);
}

bool read_state(Reader& r, Json& j, const Path& at, PluginState& s) {
    if (!r.object(j, at)) {
        return false;
    }
    const ProductMaxima& m = r.maxima();
    std::uint32_t seen = 0;
    std::string storage;
    std::string file;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kStateKeys);
        const Path p = at / kStateKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.string(value, p, storage, 16); break;
        case 1: ok = r.uint64(value, p, s.size, m.state_file_bytes); break;
        case 2: ok = r.string(value, p, s.sha256, 64); break;
        case 3: ok = r.string(value, p, s.base64, base64_length(m.inline_state_bytes)); break;
        case 4: ok = r.string(value, p, file, m.path_bytes); break;
        default: move_to_ext(s.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    if (!r.missing(seen, bits({0}), kStateKeys, at)) {
        return false;
    }
    if (storage == "none") {
        s.storage = StateStorage::none;
        if (seen != bits({0})) {
            return r.fail(at, "state with storage \"none\" has other members");
        }
        return true;
    }
    if (storage == "inline") {
        s.storage = StateStorage::inline_base64;
        if (seen != bits({0, 1, 2, 3})) {
            return r.missing(seen, bits({0, 1, 2, 3}), kStateKeys, at) &&
                   r.fail(at / "file", "inline state has a \"file\" member");
        }
        return true;
    }
    if (storage == "file") {
        s.storage = StateStorage::file;
        if (seen != bits({0, 1, 2, 4})) {
            return r.missing(seen, bits({0, 1, 2, 4}), kStateKeys, at) &&
                   r.fail(at / "data", "file state has a \"data\" member");
        }
        if (file != state_file_path(s.sha256)) {
            return r.fail(at / "file", "state file path does not match its digest");
        }
        return true;
    }
    return r.fail(at / "storage", "unknown state storage");
}

bool read_plugin(Reader& r, Json& j, const Path& at, PluginSlot& slot) {
    if (!r.object(j, at)) {
        return false;
    }
    const ProductMaxima& m = r.maxima();
    std::uint32_t seen = 0;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kPluginKeys);
        const Path p = at / kPluginKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.string(value, p, slot.id, 64); break;
        case 1: ok = r.string(value, p, slot.plugin, m.name_bytes); break;
        case 2: ok = r.string(value, p, slot.name, m.name_bytes); break;
        case 3: ok = r.boolean(value, p, slot.bypass); break;
        case 4: ok = read_state(r, value, p, slot.state); break;
        default: move_to_ext(slot.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    return r.missing(seen, bits({0, 1, 2, 3, 4}), kPluginKeys, at);
}

/// Reads the "id" and "kind" of an entity that may be of an unknown kind.
bool peek_kind(Reader& r, const Json& j, const Path& at, std::string& id, std::string& kind) {
    if (!r.object(j, at)) {
        return false;
    }
    const auto& members = j.get_ref<const Json::object_t&>();
    bool have_id = false;
    bool have_kind = false;
    for (const auto& [key, value] : members) {
        if (key == "id") {
            if (!value.is_string() || value.get_ref<const std::string&>().size() > 64) {
                return r.fail(at / "id", "expected an ID string");
            }
            id = value.get<std::string>();
            have_id = true;
        } else if (key == "kind") {
            if (!value.is_string() || value.get_ref<const std::string&>().size() > 64) {
                return r.fail(at / "kind", "expected a kind string");
            }
            kind = value.get<std::string>();
            have_kind = true;
        }
    }
    if (!have_id) {
        return r.fail(at, "missing member \"id\"");
    }
    if (!have_kind) {
        return r.fail(at, "missing member \"kind\"");
    }
    return true;
}

bool read_clip(Reader& r, Json& j, const Path& at, Clip& clip) {
    std::string kind;
    if (!peek_kind(r, j, at, clip.id, kind)) {
        return false;
    }
    if (kind == "audio") {
        clip.kind = ClipKind::audio;
    } else if (kind == "midi") {
        clip.kind = ClipKind::midi;
    } else {
        clip.opaque = std::move(j);
        return true;
    }
    const ProductMaxima& m = r.maxima();
    std::uint32_t seen = 0;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kClipKeys);
        const Path p = at / kClipKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.string(value, p, clip.id, 64); break;
        case 1: ok = r.string(value, p, clip.name, m.name_bytes); break;
        case 2: break; // already read
        case 3: ok = r.integer(value, p, clip.start, 0, std::numeric_limits<std::int64_t>::max()); break;
        case 4: ok = r.integer(value, p, clip.length, 1, std::numeric_limits<std::int64_t>::max()); break;
        case 5:
            ok = clip.kind == ClipKind::audio ? r.string(value, p, clip.media, 64)
                                              : r.fail(p, "member not allowed in a MIDI clip");
            break;
        case 6:
            ok = clip.kind == ClipKind::audio ? r.samples(value, p, clip.source_offset)
                                              : r.fail(p, "member not allowed in a MIDI clip");
            break;
        case 7: {
            if (clip.kind != ClipKind::midi) {
                ok = r.fail(p, "member not allowed in an audio clip");
                break;
            }
            ok = r.array(value, p);
            if (ok) {
                auto& items = value.get_ref<Json::array_t&>();
                clip.notes.resize(items.size());
                for (std::size_t k = 0; ok && k < items.size(); ++k) {
                    ok = read_note(r, items[k], p[k], clip.notes[k]);
                }
            }
            break;
        }
        default: move_to_ext(clip.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    const std::uint32_t required =
        clip.kind == ClipKind::audio ? bits({0, 1, 2, 3, 4, 5, 6}) : bits({0, 1, 2, 3, 4, 7});
    return r.missing(seen, required, kClipKeys, at);
}

bool read_track(Reader& r, Json& j, const Path& at, Track& track) {
    std::string kind;
    if (!peek_kind(r, j, at, track.id, kind)) {
        return false;
    }
    if (kind == "audio") {
        track.kind = TrackKind::audio;
    } else if (kind == "instrument") {
        track.kind = TrackKind::instrument;
    } else if (kind == "bus") {
        track.kind = TrackKind::bus;
    } else {
        track.opaque = std::move(j);
        return true;
    }
    const ProductMaxima& m = r.maxima();
    std::uint32_t seen = 0;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kTrackKeys);
        const Path p = at / kTrackKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.string(value, p, track.id, 64); break;
        case 1: ok = r.string(value, p, track.name, m.name_bytes); break;
        case 2: break; // already read
        case 3: ok = r.number(value, p, track.gain); break;
        case 4: ok = r.number(value, p, track.pan); break;
        case 5: ok = r.boolean(value, p, track.mute); break;
        case 6: ok = r.boolean(value, p, track.solo); break;
        case 7: ok = r.string(value, p, track.output, 64); break;
        case 8: {
            ok = r.array(value, p);
            if (ok) {
                auto& items = value.get_ref<Json::array_t&>();
                if (items.size() > m.plugins_per_track) {
                    return r.limit(p, "more plugin slots than the limit");
                }
                track.plugins.resize(items.size());
                for (std::size_t k = 0; ok && k < items.size(); ++k) {
                    ok = read_plugin(r, items[k], p[k], track.plugins[k]);
                }
            }
            break;
        }
        case 9: {
            ok = r.array(value, p);
            if (ok) {
                auto& items = value.get_ref<Json::array_t&>();
                if (items.size() > m.clips) {
                    return r.limit(p, "more clips than the limit");
                }
                track.clips.resize(items.size());
                for (std::size_t k = 0; ok && k < items.size(); ++k) {
                    ok = read_clip(r, items[k], p[k], track.clips[k]);
                }
            }
            break;
        }
        case 10: {
            ok = r.array(value, p);
            if (ok) {
                auto& items = value.get_ref<Json::array_t&>();
                if (items.size() > m.automation_lanes) {
                    return r.limit(p, "more automation lanes than the limit");
                }
                track.automation.resize(items.size());
                for (std::size_t k = 0; ok && k < items.size(); ++k) {
                    ok = read_lane(r, items[k], p[k], track.automation[k]);
                }
            }
            break;
        }
        default: move_to_ext(track.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    return r.missing(seen, bits({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10}), kTrackKeys, at);
}

bool read_media(Reader& r, Json& j, const Path& at, MediaReference& media) {
    if (!r.object(j, at)) {
        return false;
    }
    const ProductMaxima& m = r.maxima();
    std::uint32_t seen = 0;
    std::string location;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kMediaKeys);
        const Path p = at / kMediaKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.string(value, p, media.id, 64); break;
        case 1: ok = r.string(value, p, location, 16); break;
        case 2: ok = r.string(value, p, media.path, m.path_bytes); break;
        case 3: ok = r.uint64(value, p, media.size, 1ull << 62); break;
        case 4: ok = r.samples(value, p, media.length_samples); break;
        case 5: ok = r.integer(value, p, media.sample_rate, 0, std::numeric_limits<std::int64_t>::max()); break;
        case 6: ok = r.string(value, p, media.sha256, 64); break;
        case 7: ok = r.string(value, p, media.hint_relative, m.path_bytes); break;
        case 8: ok = r.string(value, p, media.hint_volume, m.name_bytes); break;
        default: move_to_ext(media.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    if (!r.missing(seen, bits({0, 1, 2, 3, 4, 5, 6}), kMediaKeys, at)) {
        return false;
    }
    if (location == "bundle") {
        media.location = MediaLocation::bundle;
        if ((seen & bits({7, 8})) != 0) {
            return r.fail(at, "hints are only allowed for external media");
        }
    } else if (location == "external") {
        media.location = MediaLocation::external;
        if (!r.missing(seen, bits({7, 8}), kMediaKeys, at)) {
            return false;
        }
    } else {
        return r.fail(at / "location", "unknown media location");
    }
    return true;
}

bool read_tempo(Reader& r, Json& j, const Path& at, Tempo& tempo) {
    if (!r.object(j, at)) {
        return false;
    }
    std::uint32_t seen = 0;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kTempoKeys);
        const Path p = at / kTempoKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.number(value, p, tempo.bpm); break;
        case 1: ok = r.int32(value, p, tempo.numerator, 1, 64); break;
        case 2: ok = r.int32(value, p, tempo.denominator, 1, 64); break;
        default: move_to_ext(tempo.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    return r.missing(seen, bits({0, 1, 2}), kTempoKeys, at);
}

bool read_project(Reader& r, Json& j, const Path& at, Project& project) {
    if (!r.object(j, at)) {
        return false;
    }
    const ProductMaxima& m = r.maxima();
    std::uint32_t seen = 0;
    for (auto& [key, value] : j.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kProjectKeys);
        const Path p = at / kProjectKeys[static_cast<std::size_t>(i < 0 ? 0 : i)];
        bool ok = true;
        switch (i) {
        case 0: ok = r.string(value, p, project.id, 64); break;
        case 1: ok = r.string(value, p, project.name, m.name_bytes); break;
        case 2: ok = r.integer(value, p, project.sample_rate, 0, std::numeric_limits<std::int64_t>::max()); break;
        case 3: ok = r.integer(value, p, project.ticks_per_quarter, 0, std::numeric_limits<std::int64_t>::max()); break;
        case 4: ok = read_tempo(r, value, p, project.tempo); break;
        case 5: {
            ok = r.array(value, p);
            if (ok) {
                auto& items = value.get_ref<Json::array_t&>();
                if (items.size() > m.media_references) {
                    return r.limit(p, "more media references than the limit");
                }
                project.media.resize(items.size());
                for (std::size_t k = 0; ok && k < items.size(); ++k) {
                    ok = read_media(r, items[k], p[k], project.media[k]);
                }
            }
            break;
        }
        case 6: {
            ok = r.array(value, p);
            if (ok) {
                auto& items = value.get_ref<Json::array_t&>();
                if (items.size() > m.tracks) {
                    return r.limit(p, "more tracks than the limit");
                }
                project.tracks.resize(items.size());
                for (std::size_t k = 0; ok && k < items.size(); ++k) {
                    ok = read_track(r, items[k], p[k], project.tracks[k]);
                }
            }
            break;
        }
        default: move_to_ext(project.ext, key, value); continue;
        }
        if (!ok) {
            return false;
        }
        seen |= 1u << static_cast<unsigned>(i);
    }
    return r.missing(seen, bits({0, 1, 2, 3, 4, 5, 6}), kProjectKeys, at);
}

// ---- validation ---------------------------------------------------------------------------------

/// Names: valid UTF-8 without control characters.
bool is_clean_text(std::string_view s) noexcept {
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20u || u == 0x7Fu) {
            return false;
        }
    }
    return is_valid_utf8(s);
}

class Validator {
public:
    Validator(const Project& p, const ProductMaxima& m) : p_(p), m_(m) {}

    std::optional<ValidationIssue> run() {
        check_project();
        return issue_;
    }

private:
    bool fail(LoadError kind, const Path& at, std::string message) {
        if (!issue_) {
            issue_ = ValidationIssue{kind, at.str(), std::move(message)};
        }
        return false;
    }
    bool invalid(const Path& at, std::string message) {
        return fail(LoadError::invalid, at, std::move(message));
    }
    bool limit(const Path& at, std::string message) {
        return fail(LoadError::limits, at, std::move(message));
    }

    bool id(std::string_view value, const Path& at) {
        if (!is_valid_entity_id(value)) {
            return invalid(at, "invalid entity ID");
        }
        if (!ids_.insert(value).second) {
            return invalid(at, "duplicate entity ID");
        }
        return true;
    }

    bool name(std::string_view value, const Path& at) {
        if (value.size() > m_.name_bytes) {
            return limit(at, "name longer than the limit");
        }
        if (!is_clean_text(value)) {
            return invalid(at, "name contains invalid UTF-8 or control characters");
        }
        return true;
    }

    template <std::size_t N>
    bool ext(const Extension& e, const std::array<std::string_view, N>& names, const Path& at) {
        if (e.is_object() && e.empty()) {
            return true;
        }
        if (ext_collides(e, names)) {
            return invalid(at, "extension data is not an object or repeats a schema member");
        }
        return true;
    }

    bool tick_range(std::int64_t start, std::int64_t length, const Path& at) {
        // Both are non-negative here; compare without forming start + length.
        const auto max = static_cast<std::int64_t>(m_.timeline_ticks);
        if (start < 0 || length < 0 || start > max || length > max - start) {
            return limit(at, "event ends after the longest permitted timeline");
        }
        return true;
    }

    bool sample_rate(std::int64_t rate, const Path& at) {
        if (rate < 8000 || rate > 768000) {
            return invalid(at, "sample rate out of range");
        }
        return true;
    }

    void check_project() {
        const Path root;
        const Path project = root / "project";
        if (!ext(p_.header_ext, kRootKeys, root)) {
            return;
        }
        if (!id(p_.id, project / "id") || !name(p_.name, project / "name") ||
            !sample_rate(p_.sample_rate, project / "sampleRate") ||
            !ext(p_.ext, kProjectKeys, project)) {
            return;
        }
        if (p_.ticks_per_quarter < 24 || p_.ticks_per_quarter > 15360) {
            invalid(project / "ticksPerQuarter", "ticks per quarter note out of range");
            return;
        }
        const Path tempo = project / "tempo";
        if (!std::isfinite(p_.tempo.bpm) || p_.tempo.bpm < 1.0 || p_.tempo.bpm > 1000.0) {
            invalid(tempo / "bpm", "tempo out of range");
            return;
        }
        if (p_.tempo.numerator < 1 || p_.tempo.numerator > 64) {
            invalid(tempo / "numerator", "time signature numerator out of range");
            return;
        }
        const std::int32_t den = p_.tempo.denominator;
        if (den < 1 || den > 64 || (den & (den - 1)) != 0) {
            invalid(tempo / "denominator", "time signature denominator must be a power of two");
            return;
        }
        if (!ext(p_.tempo.ext, kTempoKeys, tempo)) {
            return;
        }
        if (p_.media.size() > m_.media_references) {
            limit(project / "media", "more media references than the limit");
            return;
        }
        if (p_.tracks.size() > m_.tracks) {
            limit(project / "tracks", "more tracks than the limit");
            return;
        }
        ids_.reserve(p_.media.size() + p_.tracks.size() * 4 + 1);
        const Path media = project / "media";
        for (std::size_t i = 0; i < p_.media.size(); ++i) {
            if (!check_media(p_.media[i], media[i])) {
                return;
            }
            media_ids_.insert(p_.media[i].id);
        }
        // Track IDs and kinds first, so that output references can be resolved in one pass.
        const Path tracks = project / "tracks";
        std::unordered_map<std::string_view, std::size_t> track_index;
        track_index.reserve(p_.tracks.size());
        for (std::size_t i = 0; i < p_.tracks.size(); ++i) {
            if (!id(p_.tracks[i].id, tracks[i] / "id")) {
                return;
            }
            track_index.emplace(p_.tracks[i].id, i);
        }
        for (std::size_t i = 0; i < p_.tracks.size(); ++i) {
            if (!check_track(p_.tracks[i], tracks[i])) {
                return;
            }
        }
        check_routing(track_index, tracks);
    }

    bool check_media(const MediaReference& m, const Path& at) {
        if (!id(m.id, at / "id")) {
            return false;
        }
        if (m.location == MediaLocation::bundle) {
            if (const auto e = validate_bundle_path(m.path); e != PathError::none) {
                return invalid(at / "path", "invalid bundle path: " + std::string(path_error_name(e)));
            }
            if (m.path.rfind("media/", 0) != 0) {
                return invalid(at / "path", "bundle media must be inside media/");
            }
        } else {
            if (m.path.size() > m_.path_bytes) {
                return invalid(at / "path", "external path longer than the limit");
            }
            if (const auto e = validate_external_path(m.path); e != PathError::none) {
                return invalid(at / "path", "invalid external path: " + std::string(path_error_name(e)));
            }
            if (m.hint_relative.size() > m_.path_bytes) {
                return invalid(at / "hintRelative", "path hint longer than the limit");
            }
            if (const auto e = validate_path_hint(m.hint_relative); e != PathError::none) {
                return invalid(at / "hintRelative", "invalid path hint: " + std::string(path_error_name(e)));
            }
            if (!name(m.hint_volume, at / "hintVolume")) {
                return false;
            }
        }
        if (m.length_samples < 0 || static_cast<std::uint64_t>(m.length_samples) > m_.media_samples) {
            return limit(at / "lengthSamples", "media longer than the limit");
        }
        if (!sample_rate(m.sample_rate, at / "sampleRate")) {
            return false;
        }
        if (!m.sha256.empty() && !is_lower_hex(m.sha256, 64)) {
            return invalid(at / "sha256", "digest must be 64 lower-case hexadecimal digits");
        }
        return ext(m.ext, kMediaKeys, at);
    }

    bool check_state(const PluginState& s, const Path& at) {
        switch (s.storage) {
        case StateStorage::none:
            if (s.size != 0) {
                return invalid(at / "size", "empty state must have size 0");
            }
            break;
        case StateStorage::inline_base64: {
            if (s.size == 0 || s.size > m_.inline_state_bytes) {
                return invalid(at / "size", "inline state size outside 1..inline threshold");
            }
            if (!is_lower_hex(s.sha256, 64)) {
                return invalid(at / "sha256", "digest must be 64 lower-case hexadecimal digits");
            }
            const auto decoded = base64_decoded_length(s.base64);
            if (!decoded || *decoded != s.size) {
                return invalid(at / "data", "inline state is not base64 of the stated size");
            }
            Sha256 h;
            base64_decode_chunks(s.base64, [&](std::span<const std::uint8_t> chunk) { h.update(chunk); });
            if (to_hex(h.finish()) != s.sha256) {
                return invalid(at / "sha256", "inline state does not match its digest");
            }
            break;
        }
        case StateStorage::file:
            if (s.size <= m_.inline_state_bytes || s.size > m_.state_file_bytes) {
                return invalid(at / "size", "file state size outside the permitted range");
            }
            if (!is_lower_hex(s.sha256, 64)) {
                return invalid(at / "sha256", "digest must be 64 lower-case hexadecimal digits");
            }
            break;
        }
        return ext(s.ext, kStateKeys, at);
    }

    bool check_clip(const Clip& c, const Track& t, const Path& at) {
        if (c.opaque) {
            return id(c.id, at / "id");
        }
        if (!id(c.id, at / "id") || !name(c.name, at / "name")) {
            return false;
        }
        if (++clips_ > m_.clips) {
            return limit(at, "more clips than the limit");
        }
        if (c.length <= 0) {
            return invalid(at / "length", "clip length must be positive");
        }
        if (!tick_range(c.start, c.length, at / "length")) {
            return false;
        }
        if (c.kind == ClipKind::audio) {
            if (t.kind != TrackKind::audio) {
                return invalid(at / "kind", "audio clips belong on audio tracks");
            }
            if (media_ids_.find(c.media) == media_ids_.end()) {
                return invalid(at / "media", "clip refers to an unknown media reference");
            }
            if (c.source_offset < 0 || static_cast<std::uint64_t>(c.source_offset) > m_.media_samples) {
                return limit(at / "sourceOffset", "source offset beyond the longest permitted media");
            }
            if (!c.notes.empty()) {
                return invalid(at / "notes", "audio clips have no notes");
            }
        } else {
            if (t.kind != TrackKind::instrument) {
                return invalid(at / "kind", "MIDI clips belong on instrument tracks");
            }
            if (c.notes.size() > m_.notes - notes_) {
                return limit(at / "notes", "more notes than the limit");
            }
            notes_ += static_cast<std::uint32_t>(c.notes.size());
            const Path notes = at / "notes";
            for (std::size_t k = 0; k < c.notes.size(); ++k) {
                const Note& n = c.notes[k];
                if (n.duration <= 0 || n.time < 0) {
                    return invalid(notes[k], "note must have a non-negative time and a positive duration");
                }
                if (!tick_range(n.time, n.duration, notes[k])) {
                    return false;
                }
                if (n.key < 0 || n.key > 127 || n.velocity < 1 || n.velocity > 127) {
                    return invalid(notes[k], "note key or velocity out of range");
                }
                if (!ext(n.ext, kNoteKeys, notes[k])) {
                    return false;
                }
            }
        }
        return ext(c.ext, kClipKeys, at);
    }

    bool check_lane(const AutomationLane& l, const Path& at) {
        if (!id(l.id, at / "id")) {
            return false;
        }
        if (l.target.empty() || l.target.size() > m_.name_bytes || !is_clean_text(l.target)) {
            return invalid(at / "target", "invalid automation target");
        }
        if (++lanes_ > m_.automation_lanes) {
            return limit(at, "more automation lanes than the limit");
        }
        if (l.points.size() > m_.automation_points - points_) {
            return limit(at / "points", "more automation points than the limit");
        }
        points_ += static_cast<std::uint32_t>(l.points.size());
        const Path points = at / "points";
        std::int64_t previous = -1;
        for (std::size_t k = 0; k < l.points.size(); ++k) {
            const AutomationPoint& pt = l.points[k];
            if (!tick_range(pt.time, 0, points[k])) {
                return false;
            }
            if (pt.time <= previous) {
                return invalid(points[k], "automation points must be in strictly increasing time");
            }
            previous = pt.time;
            if (!std::isfinite(pt.value) || pt.value < 0.0 || pt.value > 1.0) {
                return invalid(points[k], "automation value outside 0..1");
            }
            if (!ext(pt.ext, kPointKeys, points[k])) {
                return false;
            }
        }
        return ext(l.ext, kLaneKeys, at);
    }

    bool check_track(const Track& t, const Path& at) {
        if (t.opaque) {
            return true;
        }
        if (!name(t.name, at / "name")) {
            return false;
        }
        if (!std::isfinite(t.gain) || t.gain < 0.0 || t.gain > 16.0) {
            return invalid(at / "gain", "gain outside 0..16");
        }
        if (!std::isfinite(t.pan) || t.pan < -1.0 || t.pan > 1.0) {
            return invalid(at / "pan", "pan outside -1..1");
        }
        if (t.plugins.size() > m_.plugins_per_track) {
            return limit(at / "plugins", "more plugin slots than the limit");
        }
        const Path plugins = at / "plugins";
        for (std::size_t k = 0; k < t.plugins.size(); ++k) {
            const PluginSlot& s = t.plugins[k];
            if (!id(s.id, plugins[k] / "id") || !name(s.name, plugins[k] / "name")) {
                return false;
            }
            if (s.plugin.empty() || !name(s.plugin, plugins[k] / "plugin")) {
                return s.plugin.empty() ? invalid(plugins[k] / "plugin", "missing plugin identifier") : false;
            }
            if (!check_state(s.state, plugins[k] / "state") || !ext(s.ext, kPluginKeys, plugins[k])) {
                return false;
            }
        }
        if (t.kind == TrackKind::bus && !t.clips.empty()) {
            return invalid(at / "clips", "bus tracks have no clips");
        }
        const Path clips = at / "clips";
        for (std::size_t k = 0; k < t.clips.size(); ++k) {
            if (!check_clip(t.clips[k], t, clips[k])) {
                return false;
            }
        }
        const Path lanes = at / "automation";
        for (std::size_t k = 0; k < t.automation.size(); ++k) {
            if (!check_lane(t.automation[k], lanes[k])) {
                return false;
            }
        }
        return ext(t.ext, kTrackKeys, at);
    }

    /// Every output names a bus (or an unknown-kind track, which may be a newer kind of bus),
    /// and following outputs never returns to a track already on the path.
    void check_routing(const std::unordered_map<std::string_view, std::size_t>& index, const Path& tracks) {
        const std::size_t n = p_.tracks.size();
        std::vector<std::size_t> next(n, n);
        for (std::size_t i = 0; i < n; ++i) {
            const Track& t = p_.tracks[i];
            if (t.opaque || t.output.empty()) {
                continue;
            }
            const auto it = index.find(t.output);
            if (it == index.end()) {
                invalid(tracks[i] / "output", "output refers to an unknown track");
                return;
            }
            const Track& target = p_.tracks[it->second];
            if (!target.opaque && target.kind != TrackKind::bus) {
                invalid(tracks[i] / "output", "output must be a bus track");
                return;
            }
            next[i] = it->second;
        }
        // 0 = unvisited, 1 = on the current path, 2 = known to reach the main output.
        std::vector<std::uint8_t> state(n, 0);
        std::vector<std::size_t> chain;
        for (std::size_t i = 0; i < n; ++i) {
            chain.clear();
            std::size_t v = i;
            while (v < n && state[v] == 0) {
                state[v] = 1;
                chain.push_back(v);
                v = next[v];
            }
            if (v < n && state[v] == 1) {
                invalid(tracks[v] / "output", "routing loop through this track");
                return;
            }
            for (const std::size_t c : chain) {
                state[c] = 2;
            }
        }
    }

    const Project& p_;
    const ProductMaxima& m_;
    std::optional<ValidationIssue> issue_;
    std::unordered_set<std::string_view> ids_;
    std::unordered_set<std::string_view> media_ids_;
    std::uint32_t clips_ = 0;
    std::uint32_t notes_ = 0;
    std::uint32_t lanes_ = 0;
    std::uint32_t points_ = 0;
};

bool read_header_int(const Json& root, std::string_view key, std::int64_t& out) {
    const auto& members = root.get_ref<const Json::object_t&>();
    for (const auto& [k, v] : members) {
        if (k == key) {
            if (!v.is_number_integer()) {
                return false;
            }
            out = v.get<std::int64_t>();
            return true;
        }
    }
    return false;
}

/// Empties a partly read project in place (a failed load returns no partial content).
void clear_project(Project& p) {
    const Project defaults;
    p.id.clear();
    p.name.clear();
    p.sample_rate = defaults.sample_rate;
    p.ticks_per_quarter = defaults.ticks_per_quarter;
    p.tempo.bpm = defaults.tempo.bpm;
    p.tempo.numerator = defaults.tempo.numerator;
    p.tempo.denominator = defaults.tempo.denominator;
    p.tempo.ext.clear();
    p.media.clear();
    p.tracks.clear();
    p.ext.clear();
    p.header_ext.clear();
    p.read_only = defaults.read_only;
}

LoadResult load_impl(std::string_view text, const LoadOptions& options) {
    LoadResult result;
    DecodeResult decoded = decode_json(text, options.limits);
    if (!decoded.ok()) {
        result.error = LoadError::decode;
        result.decode_error = decoded.error;
        result.offset = decoded.offset;
        result.message = std::string(decode_error_name(decoded.error)) + ": " + decoded.message;
        return result;
    }
    Json& root = decoded.value;
    if (!root.is_object()) {
        result.error = LoadError::not_a_project;
        result.message = "document root is not an object";
        return result;
    }
    {
        const auto& members = root.get_ref<const Json::object_t&>();
        bool format_ok = false;
        for (const auto& [k, v] : members) {
            if (k == "format") {
                format_ok = v.is_string() && v.get_ref<const std::string&>() == kFormatName;
            }
        }
        if (!format_ok) {
            result.error = LoadError::not_a_project;
            result.message = "\"format\" is not \"" + std::string(kFormatName) + "\"";
            return result;
        }
    }
    std::int64_t schema = 0;
    std::int64_t min_reader = 0;
    if (!read_header_int(root, "schema", schema) || schema < 1) {
        result.error = LoadError::bad_header;
        result.path = "/schema";
        result.message = "\"schema\" must be a positive integer";
        return result;
    }
    if (!read_header_int(root, "minReader", min_reader) || min_reader < 1 || min_reader > schema) {
        result.error = LoadError::bad_header;
        result.path = "/minReader";
        result.message = "\"minReader\" must be a positive integer not above \"schema\"";
        return result;
    }
    {
        const auto& members = root.get_ref<const Json::object_t&>();
        bool writer_ok = false;
        for (const auto& [k, v] : members) {
            if (k == "writer" && v.is_string()) {
                const auto& w = v.get_ref<const std::string&>();
                writer_ok = w.size() <= 256 && is_clean_text(w);
                if (writer_ok) {
                    result.document_writer = w;
                }
            }
        }
        if (!writer_ok) {
            result.error = LoadError::bad_header;
            result.path = "/writer";
            result.message = "\"writer\" must be a short string";
            return result;
        }
    }
    result.document_schema = schema;
    result.document_min_reader = min_reader;

    const MigrationRegistry& registry = options.migrations ? *options.migrations : builtin_migrations();
    if (min_reader > registry.current_schema()) {
        result.error = LoadError::too_new;
        result.message = "the document needs a newer version of the application (schema " +
                         std::to_string(min_reader) + ")";
        return result;
    }
    if (schema > registry.current_schema()) {
        if (!options.allow_newer_read_only) {
            result.error = LoadError::too_new;
            result.message = "the document was written by a newer version";
            return result;
        }
        result.read_only = true;
        result.migration.from_schema = schema;
        result.migration.to_schema = schema;
    } else {
        const MigrationOutcome outcome = registry.migrate(root, schema, result.migration);
        if (outcome.status == MigrationStatus::too_old) {
            result.error = LoadError::too_old;
            result.message = outcome.error;
            return result;
        }
        if (outcome.status != MigrationStatus::ok) {
            result.error = LoadError::migration;
            result.message = "migration from schema " + std::to_string(outcome.failed_from) +
                             " failed: " + outcome.error;
            return result;
        }
    }

    Reader reader(options.maxima);
    const Path top;
    bool have_project = false;
    for (auto& [key, value] : root.get_ref<Json::object_t&>()) {
        const int i = key_index(key, kRootKeys);
        if (i == 4) {
            have_project = true;
            if (!read_project(reader, value, top / "project", result.project)) {
                break;
            }
        } else if (i < 0) {
            move_to_ext(result.project.header_ext, key, value);
        }
    }
    if (!reader.failed() && !have_project) {
        reader.fail(top, "missing member \"project\"");
    }
    if (reader.failed()) {
        result.error = reader.kind();
        result.path = reader.path();
        result.message = reader.message();
        clear_project(result.project);
        return result;
    }
    if (auto issue = validate_project(result.project, options.maxima)) {
        result.error = issue->kind;
        result.path = std::move(issue->path);
        result.message = std::move(issue->message);
        clear_project(result.project);
        return result;
    }
    result.project.read_only = result.read_only;
    return result;
}

} // namespace

LoadResult load_document(std::string_view text, const LoadOptions& options) {
    try {
        return load_impl(text, options);
    } catch (const std::bad_alloc&) {
        LoadResult r;
        r.error = LoadError::decode;
        r.decode_error = DecodeError::memory_budget;
        r.message = "out of memory";
        return r;
    } catch (const std::exception& e) {
        LoadResult r;
        r.error = LoadError::internal;
        r.message = e.what();
        return r;
    }
}

std::optional<ValidationIssue> validate_project(const Project& project, const ProductMaxima& maxima) {
    Validator v(project, maxima);
    return v.run();
}

Json to_json(const Project& p) {
    Json root = Json::object();
    put(root, "format", kFormatName);
    put(root, "schema", kSchemaVersion);
    put(root, "minReader", kMinReaderVersion);
    put(root, "writer", writer_name());

    Json project = Json::object();
    put(project, "id", p.id);
    put(project, "name", p.name);
    put(project, "sampleRate", p.sample_rate);
    put(project, "ticksPerQuarter", p.ticks_per_quarter);
    Json tempo = Json::object();
    put(tempo, "bpm", p.tempo.bpm);
    put(tempo, "numerator", p.tempo.numerator);
    put(tempo, "denominator", p.tempo.denominator);
    put_ext(tempo, p.tempo.ext);
    put(project, "tempo", std::move(tempo));
    Json media = Json::array();
    for (const MediaReference& m : p.media) {
        media.push_back(media_json(m));
    }
    put(project, "media", std::move(media));
    Json tracks = Json::array();
    for (const Track& t : p.tracks) {
        tracks.push_back(track_json(t));
    }
    put(project, "tracks", std::move(tracks));
    put_ext(project, p.ext);

    put(root, "project", std::move(project));
    put_ext(root, p.header_ext);
    return root;
}

SerializeResult serialize_document(const Project& project, const ProductMaxima& maxima) {
    SerializeResult result;
    if (project.read_only) {
        // The document would be written as this build's schema although it holds content of a
        // newer one: refuse rather than mislabel or lose that content.
        result.issue = ValidationIssue{LoadError::too_new, "",
                                       "the project was opened read-only because a newer version wrote it; "
                                       "this version cannot save it"};
        return result;
    }
    if (auto issue = validate_project(project, maxima)) {
        result.issue = std::move(issue);
        return result;
    }
    try {
        result.text = canonical_text(to_json(project));
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception&) {
        // The only failure left is invalid UTF-8 inside extension data.
        result.issue = ValidationIssue{LoadError::invalid, "", "extension data is not valid UTF-8"};
        result.text.clear();
    }
    if (result.text.size() > maxima.document_bytes) {
        result.issue = ValidationIssue{LoadError::limits, "", "document larger than the limit"};
        result.text.clear();
    }
    return result;
}

} // namespace hp::project
