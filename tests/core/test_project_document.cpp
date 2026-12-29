// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for project.hdp.json: round trips, byte stability, forward compatibility, validation
// and limits derived from the product maxima.

#include "hp/project/document.hpp"
#include "hp/test/project_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <limits>
#include <string>
#include <vector>

using namespace hp::project;
using hp::test::make_project;

namespace {

std::string serialize(const Project& p) {
    const SerializeResult s = serialize_document(p);
    INFO((s.issue ? s.issue->path + ": " + s.issue->message : std::string()));
    REQUIRE(s.ok());
    return s.text;
}

Project load_ok(const std::string& text, const LoadOptions& options = {}) {
    LoadResult r = load_document(text, options);
    INFO(std::string(load_error_name(r.error)) + " at " + r.path + ": " + r.message);
    REQUIRE(r.ok());
    return std::move(r.project);
}

/// Loads canonical text for `p`, applies `edit` to the decoded tree, and loads the result.
LoadResult load_edited(const Project& p, const std::function<void(Json&)>& edit,
                       const LoadOptions& options = {}) {
    DecodeResult d = decode_json(serialize(p));
    REQUIRE(d.ok());
    edit(d.value);
    return load_document(canonical_text(d.value), options);
}

} // namespace

TEST_CASE("a project survives a save and load unchanged, byte for byte", "[project][document]") {
    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        const Project original = make_project(seed);
        const std::string text = serialize(original);
        const Project loaded = load_ok(text);
        const std::string again = serialize(loaded);
        REQUIRE(again == text);
        // And a third time, from the reloaded text.
        REQUIRE(serialize(load_ok(again)) == text);
    }
}

TEST_CASE("the same project always gives the same bytes", "[project][document]") {
    CHECK(serialize(make_project(7)) == serialize(make_project(7)));
    CHECK(serialize(make_project(7)) != serialize(make_project(8)));
}

TEST_CASE("the document header and layout are as specified", "[project][document]") {
    const std::string text = serialize(make_project(3));
    CHECK(text.rfind("{\n  \"format\": \"handuphase.project\",\n  \"schema\": 1,\n  \"minReader\": 1,\n"
                     "  \"writer\": \"handuPHASE ",
                     0) == 0);
    CHECK(text.back() == '\n');
    CHECK(text.find('\r') == std::string::npos);
    CHECK(text.find('\t') == std::string::npos);
    // Sample positions above 2^53 are strings, ticks are integers.
    CHECK(text.find("\"lengthSamples\": \"1099511615431\"") != std::string::npos);
    CHECK(text.find("\"sourceOffset\": \"") != std::string::npos);
    CHECK(text.find("\"ticksPerQuarter\": 960") != std::string::npos);
}

TEST_CASE("unknown members and entities written by a newer version are kept", "[project][document]") {
    const Project base = make_project(11);
    const LoadResult r = load_edited(base, [](Json& root) {
        root["project"]["tracks"][0]["x.future.flag"] = true;
        root["project"]["tracks"].push_back(
            Json::object({{"id", "trkFuture"}, {"kind", "video"}, {"frames", Json::array({1, 2, 3})}}));
        root["project"]["tracks"][2]["clips"].push_back(
            Json::object({{"id", "clpFuture"}, {"kind", "spectral"}, {"bins", 512}}));
        root["x.future.root"] = Json::object({{"nested", Json::array({Json::object({{"deep", "yes"}})})}});
    });
    REQUIRE(r.ok());
    const Project& p = r.project;
    REQUIRE(p.tracks.back().opaque);
    CHECK(p.tracks.back().id == "trkFuture");
    REQUIRE(p.tracks[2].clips.back().opaque);
    CHECK(p.header_ext.contains("x.future.root"));
    CHECK(p.tracks[0].ext.contains("x.future.flag"));

    // Writing it back keeps every unknown member and entity exactly.
    const std::string text = serialize(p);
    CHECK(text.find("\"kind\": \"video\"") != std::string::npos);
    CHECK(text.find("\"bins\": 512") != std::string::npos);
    CHECK(text.find("\"deep\": \"yes\"") != std::string::npos);
    CHECK(serialize(load_ok(text)) == text);
}

TEST_CASE("inline plugin state is kept as its stored text", "[project][document]") {
    Project p = make_project(5);
    PluginSlot* slot = nullptr;
    for (Track& t : p.tracks) {
        for (PluginSlot& s : t.plugins) {
            if (s.state.storage == StateStorage::inline_base64) {
                slot = &s;
            }
        }
    }
    REQUIRE(slot != nullptr);
    const std::string stored = slot->state.base64;
    const Project loaded = load_ok(serialize(p));
    bool found = false;
    for (const Track& t : loaded.tracks) {
        for (const PluginSlot& s : t.plugins) {
            if (s.id == slot->id) {
                found = true;
                CHECK(s.state.base64 == stored);
                CHECK(s.state.sha256 == slot->state.sha256);
            }
        }
    }
    CHECK(found);
}

TEST_CASE("header problems are reported before anything else", "[project][document]") {
    const Project base = make_project(2);
    CHECK(load_document("[]").error == LoadError::not_a_project);
    CHECK(load_document("{}").error == LoadError::not_a_project);
    CHECK(load_edited(base, [](Json& j) { j["format"] = "other.format"; }).error == LoadError::not_a_project);
    CHECK(load_edited(base, [](Json& j) { j["schema"] = "1"; }).error == LoadError::bad_header);
    CHECK(load_edited(base, [](Json& j) { j["schema"] = 0; }).error == LoadError::bad_header);
    CHECK(load_edited(base, [](Json& j) { j.erase("minReader"); }).error == LoadError::bad_header);
    CHECK(load_edited(base, [](Json& j) { j["minReader"] = 2; }).error == LoadError::bad_header); // > schema
    CHECK(load_edited(base, [](Json& j) { j["writer"] = 5; }).error == LoadError::bad_header);
    CHECK(load_edited(base, [](Json& j) { j["writer"] = std::string(300, 'w'); }).error == LoadError::bad_header);
    CHECK(load_edited(base, [](Json& j) { j.erase("project"); }).error == LoadError::schema);
}

TEST_CASE("documents from newer versions are refused or opened read-only", "[project][document]") {
    const Project base = make_project(4);
    const LoadResult refused = load_edited(base, [](Json& j) {
        j["schema"] = 9;
        j["minReader"] = 9;
    });
    CHECK(refused.error == LoadError::too_new);

    const LoadResult read_only = load_edited(base, [](Json& j) {
        j["schema"] = 2;
        j["project"]["x.added.in.schema2"] = 1;
    });
    REQUIRE(read_only.ok());
    CHECK(read_only.read_only);
    CHECK(read_only.document_schema == 2);
    CHECK(read_only.project.ext.contains("x.added.in.schema2"));
    // A read-only project is never written: it would be labelled with this build's schema.
    CHECK(read_only.project.read_only);
    const SerializeResult refused_save = serialize_document(read_only.project);
    REQUIRE_FALSE(refused_save.ok());
    CHECK(refused_save.issue->kind == LoadError::too_new);
    CHECK(refused_save.text.empty());
    // A document of this build's schema loads writable.
    CHECK_FALSE(load_edited(base, [](Json&) {}).project.read_only);

    LoadOptions strict;
    strict.allow_newer_read_only = false;
    CHECK(load_edited(base, [](Json& j) { j["schema"] = 2; }, strict).error == LoadError::too_new);
}

TEST_CASE("type and structure errors name the offending member", "[project][document]") {
    const Project base = make_project(6);
    struct Case {
        const char* what;
        std::function<void(Json&)> edit;
        const char* path;
    };
    const std::vector<Case> cases = {
        {"track gain is a string", [](Json& j) { j["project"]["tracks"][0]["gain"] = "loud"; },
         "/project/tracks/0/gain"},
        {"missing track name", [](Json& j) { j["project"]["tracks"][1].erase("name"); }, "/project/tracks/1"},
        {"note key out of range", [](Json& j) { j["project"]["tracks"][4]["clips"][0]["notes"][3]["key"] = 128; },
         "/project/tracks/4/clips/0/notes/3/key"},
        {"note duration zero", [](Json& j) { j["project"]["tracks"][4]["clips"][0]["notes"][0]["duration"] = 0; },
         "/project/tracks/4/clips/0/notes/0/duration"},
        {"sample position as a number", [](Json& j) { j["project"]["media"][0]["lengthSamples"] = 5; },
         "/project/media/0/lengthSamples"},
        {"sample position with a leading zero", [](Json& j) { j["project"]["media"][0]["lengthSamples"] = "05"; },
         "/project/media/0/lengthSamples"},
        {"sample position beyond 64 bits",
         [](Json& j) { j["project"]["media"][0]["lengthSamples"] = "99999999999999999999"; },
         "/project/media/0/lengthSamples"},
        {"tracks is an object", [](Json& j) { j["project"]["tracks"] = Json::object(); }, "/project/tracks"},
        {"unknown media location", [](Json& j) { j["project"]["media"][0]["location"] = "cloud"; },
         "/project/media/0/location"},
        {"unknown state storage",
         [](Json& j) { j["project"]["tracks"][4]["plugins"][0]["state"]["storage"] = "zip"; },
         "/project/tracks/4/plugins/0/state/storage"},
        {"MIDI clip with a media member",
         [](Json& j) { j["project"]["tracks"][4]["clips"][0]["media"] = "med1"; },
         "/project/tracks/4/clips/0/media"},
    };
    for (const Case& c : cases) {
        INFO(c.what);
        const LoadResult r = load_edited(base, c.edit);
        CHECK(r.error == LoadError::schema);
        CHECK(r.path == c.path);
    }
}

TEST_CASE("validation rejects inconsistent content", "[project][document]") {
    const Project base = make_project(8);
    struct Case {
        const char* what;
        std::function<void(Json&)> edit;
    };
    const std::vector<Case> cases = {
        {"duplicate entity ID", [](Json& j) { j["project"]["tracks"][1]["id"] = j["project"]["tracks"][0]["id"]; }},
        {"ID with a space", [](Json& j) { j["project"]["tracks"][0]["id"] = "has space"; }},
        {"output to an unknown track", [](Json& j) { j["project"]["tracks"][1]["output"] = "nowhere"; }},
        {"output to a non-bus track",
         [](Json& j) { j["project"]["tracks"][1]["output"] = j["project"]["tracks"][2]["id"]; }},
        {"bus routed to itself", [](Json& j) { j["project"]["tracks"][0]["output"] = j["project"]["tracks"][0]["id"]; }},
        {"clip refers to unknown media", [](Json& j) { j["project"]["tracks"][1]["clips"][0]["media"] = "medX"; }},
        {"clip ends after the longest timeline",
         [](Json& j) { j["project"]["tracks"][1]["clips"][0]["start"] = std::int64_t{1} << 62; }},
        {"note ends after the longest timeline",
         [](Json& j) {
             j["project"]["tracks"][4]["clips"][0]["notes"][0]["time"] = std::int64_t{1} << 40;
             j["project"]["tracks"][4]["clips"][0]["notes"][0]["duration"] = 1;
         }},
        {"note time plus duration overflows",
         [](Json& j) {
             j["project"]["tracks"][4]["clips"][0]["notes"][0]["time"] = std::numeric_limits<std::int64_t>::max();
             j["project"]["tracks"][4]["clips"][0]["notes"][0]["duration"] = std::numeric_limits<std::int64_t>::max();
         }},
        {"gain is negative", [](Json& j) { j["project"]["tracks"][1]["gain"] = -0.5; }},
        {"pan beyond 1", [](Json& j) { j["project"]["tracks"][1]["pan"] = 1.5; }},
        {"automation out of order",
         [](Json& j) {
             auto& pts = j["project"]["tracks"][1]["automation"][0]["points"];
             pts[1]["time"] = pts[0]["time"];
         }},
        {"automation value above 1", [](Json& j) { j["project"]["tracks"][1]["automation"][0]["points"][0]["value"] = 2.0; }},
        {"sample rate zero", [](Json& j) { j["project"]["sampleRate"] = 0; }},
        {"denominator not a power of two", [](Json& j) { j["project"]["tempo"]["denominator"] = 6; }},
        {"tempo zero", [](Json& j) { j["project"]["tempo"]["bpm"] = 0.0; }},
        {"bundle media outside media/", [](Json& j) { j["project"]["media"][0]["path"] = "state/x.wav"; }},
        {"bundle media path escapes", [](Json& j) { j["project"]["media"][0]["path"] = "media/../../etc/passwd"; }},
        {"bundle media absolute", [](Json& j) { j["project"]["media"][0]["path"] = "/etc/passwd"; }},
        {"bundle media device name", [](Json& j) { j["project"]["media"][0]["path"] = "media/NUL.wav"; }},
        {"external media on a network share",
         [](Json& j) { j["project"]["media"].back()["path"] = "\\\\attacker\\share\\kick.wav"; }},
        {"external media through a device namespace",
         [](Json& j) { j["project"]["media"].back()["path"] = "\\\\.\\PhysicalDrive0"; }},
        {"external media relative", [](Json& j) { j["project"]["media"].back()["path"] = "../../etc/passwd"; }},
        {"external media traverses", [](Json& j) { j["project"]["media"].back()["path"] = "/a/../etc/passwd"; }},
        {"external media is a device", [](Json& j) { j["project"]["media"].back()["path"] = "/dev/zero"; }},
        {"external hint is absolute", [](Json& j) { j["project"]["media"].back()["hintRelative"] = "/etc/passwd"; }},
        {"external hint climbs in the middle",
         [](Json& j) { j["project"]["media"].back()["hintRelative"] = "a/../../b.wav"; }},
        {"inline state digest mismatch",
         [](Json& j) { j["project"]["tracks"][4]["plugins"][0]["state"]["sha256"] = std::string(64, 'a'); }},
        {"inline state size mismatch",
         [](Json& j) {
             auto& s = j["project"]["tracks"][4]["plugins"][0]["state"];
             s["size"] = s["size"].get<std::int64_t>() + 1;
         }},
        {"inline state not base64", [](Json& j) { j["project"]["tracks"][4]["plugins"][0]["state"]["data"] = "!!!!"; }},
        {"name with a control character", [](Json& j) { j["project"]["tracks"][1]["name"] = "a\x01" "b"; }},
        {"audio clip on an instrument track",
         [](Json& j) {
             j["project"]["tracks"][4]["clips"].push_back(j["project"]["tracks"][1]["clips"][0]);
             j["project"]["tracks"][4]["clips"].back()["id"] = "clpMoved";
         }},
        {"extension repeats a schema member", [](Json&) {}},
    };
    for (std::size_t i = 0; i + 1 < cases.size(); ++i) {
        INFO(cases[i].what);
        const LoadResult r = load_edited(base, cases[i].edit);
        CHECK((r.error == LoadError::invalid || r.error == LoadError::limits));
        CHECK_FALSE(r.path.empty());
    }
    // A model built in code whose extension data repeats a schema member is refused on save.
    Project p = base;
    p.tracks[1].ext["gain"] = 2.0;
    const SerializeResult s = serialize_document(p);
    REQUIRE_FALSE(s.ok());
    CHECK(s.issue->path == "/project/tracks/1");
}

TEST_CASE("routing loops between buses are rejected", "[project][document]") {
    hp::test::FixtureSize size;
    size.buses = 3;
    const Project base = make_project(9, size);
    // Buses are tracks 0..2; 1 already feeds 0. Close a loop 0 -> 2 -> 1 -> 0.
    const LoadResult r = load_edited(base, [](Json& j) {
        auto& t = j["project"]["tracks"];
        t[0]["output"] = t[2]["id"];
        t[2]["output"] = t[1]["id"];
    });
    CHECK(r.error == LoadError::invalid);
    CHECK(r.message.find("loop") != std::string::npos);
    // A chain without a loop is fine.
    const LoadResult chain = load_edited(base, [](Json& j) {
        auto& t = j["project"]["tracks"];
        t[2]["output"] = t[1]["id"];
    });
    CHECK(chain.ok());
}

TEST_CASE("documents beyond the product maxima are rejected as limits", "[project][document]") {
    const Project base = make_project(10);
    const std::string text = serialize(base);
    auto with = [&](const std::function<void(ProductMaxima&)>& change) {
        LoadOptions o;
        change(o.maxima);
        o.limits = derive_decode_limits(o.maxima);
        return load_document(text, o);
    };
    CHECK(with([](ProductMaxima& m) { m.tracks = 2; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.notes = 10; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.clips = 3; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.automation_points = 4; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.media_references = 1; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.plugins_per_track = 1; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.name_bytes = 4; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.timeline_ticks = 1000; }).error == LoadError::limits);
    CHECK(with([](ProductMaxima& m) { m.document_bytes = 1000; }).error == LoadError::decode);
    CHECK(with([](ProductMaxima&) {}).ok());

    // The writer applies the same maxima.
    ProductMaxima small;
    small.notes = 10;
    CHECK_FALSE(serialize_document(base, small).ok());
}

TEST_CASE("a large project round-trips and stays within the default limits", "[project][document]") {
    hp::test::FixtureSize size;
    size.instrument_tracks = 8;
    size.clips_per_track = 8;
    size.notes_per_clip = 1500; // 96,000 notes
    size.points_per_lane = 2000;
    const Project p = make_project(12, size);
    const std::string text = serialize(p);
    CHECK(text.size() > 8'000'000);
    const LoadResult r = load_document(text);
    REQUIRE(r.ok());
    CHECK(serialize(r.project) == text);
}
