// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the schema migration framework. The shipped registry has no steps yet (schema 1 is
// the first schema), so the framework is exercised with test registries whose steps reshape the
// tree and then restore the layout this build reads.

#include "hp/project/document.hpp"
#include "hp/project/migrations.hpp"
#include "hp/test/project_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace hp::project;

namespace {

// 1 -> 2: tracks call "gain" "volume".
bool rename_gain_to_volume(Json& root, std::vector<std::string>& changes, std::string& error) {
    if (!root.contains("project") || !root["project"].contains("tracks")) {
        error = "no tracks";
        return false;
    }
    std::size_t n = 0;
    for (Json& t : root["project"]["tracks"]) {
        if (t.contains("gain")) {
            Json g = t["gain"];
            t.erase("gain");
            t["volume"] = g;
            ++n;
        }
    }
    changes.push_back("renamed \"gain\" to \"volume\" on " + std::to_string(n) + " tracks");
    return true;
}

// 2 -> 3: back to "gain", placed where this build expects it, and a marker for the test.
bool rename_volume_to_gain(Json& root, std::vector<std::string>& changes, std::string&) {
    std::size_t n = 0;
    for (Json& t : root["project"]["tracks"]) {
        if (t.contains("volume")) {
            Json rebuilt = Json::object();
            for (auto& [k, v] : t.items()) {
                if (k == "volume") {
                    continue;
                }
                rebuilt[k] = v;
                if (k == "kind") {
                    rebuilt["gain"] = t["volume"];
                }
            }
            t = std::move(rebuilt);
            ++n;
        }
    }
    root["project"]["x.migrated"] = true;
    changes.push_back("renamed \"volume\" to \"gain\" on " + std::to_string(n) + " tracks");
    return true;
}

bool always_fails(Json&, std::vector<std::string>&, std::string& error) {
    error = "deliberate failure";
    return false;
}

bool throws(Json&, std::vector<std::string>&, std::string&) {
    throw std::runtime_error("deliberate exception");
}

bool breaks_root(Json& root, std::vector<std::string>&, std::string&) {
    root = Json::array();
    return true;
}

Json fixture_tree() {
    const SerializeResult s = serialize_document(hp::test::make_project(21));
    REQUIRE(s.ok());
    DecodeResult d = decode_json(s.text);
    REQUIRE(d.ok());
    return std::move(d.value);
}

} // namespace

TEST_CASE("the shipped registry is complete for the current schema", "[project][migrations]") {
    const MigrationRegistry& r = builtin_migrations();
    CHECK(r.current_schema() == kSchemaVersion);
    CHECK(r.oldest_schema() == kOldestReadableSchema);
    CHECK(r.complete());
    // A current document loads with an empty report.
    const LoadResult loaded = load_document(serialize_document(hp::test::make_project(1)).text);
    REQUIRE(loaded.ok());
    CHECK_FALSE(loaded.migration.migrated());
    CHECK(loaded.migration.changes.empty());
}

TEST_CASE("registries refuse steps outside their range and report gaps", "[project][migrations]") {
    MigrationRegistry r(4, 1);
    CHECK_FALSE(r.complete());
    CHECK(r.add({1, "one", &rename_gain_to_volume}));
    CHECK_FALSE(r.add({1, "again", &rename_gain_to_volume})); // duplicate
    CHECK_FALSE(r.add({0, "too old", &rename_gain_to_volume}));
    CHECK_FALSE(r.add({4, "too new", &rename_gain_to_volume}));
    CHECK_FALSE(r.add({2, "null", nullptr}));
    CHECK(r.add({3, "three", &rename_volume_to_gain}));
    CHECK_FALSE(r.complete()); // 2 -> 3 is missing

    Json root = fixture_tree();
    MigrationReport report;
    const MigrationOutcome o = r.migrate(root, 1, report);
    CHECK(o.status == MigrationStatus::too_old);
    CHECK(o.error.find("from schema 2") != std::string::npos);
}

TEST_CASE("migrations run one step at a time and report each change", "[project][migrations]") {
    MigrationRegistry r(3, 1);
    REQUIRE(r.add({2, "rename volume back to gain", &rename_volume_to_gain}));
    REQUIRE(r.add({1, "rename gain to volume", &rename_gain_to_volume}));
    REQUIRE(r.complete());

    Json root = fixture_tree();
    MigrationReport report;
    const MigrationOutcome o = r.migrate(root, 1, report);
    REQUIRE(o.status == MigrationStatus::ok);
    CHECK(report.from_schema == 1);
    CHECK(report.to_schema == 3);
    CHECK(root["schema"].get<std::int64_t>() == 3);
    REQUIRE(report.changes.size() == 4);
    CHECK(report.changes[0] == "schema 1 to 2: rename gain to volume");
    CHECK(report.changes[1].find("renamed \"gain\" to \"volume\"") != std::string::npos);
    CHECK(report.changes[2] == "schema 2 to 3: rename volume back to gain");

    // Starting in the middle runs only the remaining step.
    Json mid = fixture_tree();
    std::vector<std::string> ignored;
    std::string err;
    REQUIRE(rename_gain_to_volume(mid, ignored, err));
    MigrationReport mid_report;
    REQUIRE(r.migrate(mid, 2, mid_report).status == MigrationStatus::ok);
    CHECK(mid_report.changes.size() == 2);
    CHECK(mid == root);
}

TEST_CASE("loading migrates through the registry and keeps the data", "[project][migrations]") {
    MigrationRegistry r(3, 1);
    REQUIRE(r.add({1, "rename gain to volume", &rename_gain_to_volume}));
    REQUIRE(r.add({2, "rename volume back to gain", &rename_volume_to_gain}));
    LoadOptions options;
    options.migrations = &r;

    const hp::project::Project original = hp::test::make_project(21);
    const LoadResult loaded = load_document(serialize_document(original).text, options);
    REQUIRE(loaded.ok());
    CHECK(loaded.migration.migrated());
    CHECK(loaded.migration.to_schema == 3);
    CHECK(loaded.project.ext.contains("x.migrated"));
    REQUIRE(loaded.project.tracks.size() == original.tracks.size());
    for (std::size_t i = 0; i < original.tracks.size(); ++i) {
        CHECK(loaded.project.tracks[i].gain == original.tracks[i].gain);
    }
    // A document whose minReader is beyond this registry is refused.
    Json tree = fixture_tree();
    tree["schema"] = 5;
    tree["minReader"] = 4;
    CHECK(load_document(canonical_text(tree), options).error == LoadError::too_new);
}

TEST_CASE("a failing step stops the migration with an error", "[project][migrations]") {
    for (auto* step : {&always_fails, &throws, &breaks_root}) {
        MigrationRegistry r(2, 1);
        REQUIRE(r.add({1, "broken", step}));
        LoadOptions options;
        options.migrations = &r;
        const LoadResult loaded = load_document(serialize_document(hp::test::make_project(2)).text, options);
        CHECK(loaded.error == LoadError::migration);
        CHECK(loaded.message.find("schema 1") != std::string::npos);
    }
}

TEST_CASE("documents older than the oldest readable schema are refused", "[project][migrations]") {
    MigrationRegistry r(3, 2);
    REQUIRE(r.add({2, "rename volume back to gain", &rename_volume_to_gain}));
    LoadOptions options;
    options.migrations = &r;
    const LoadResult loaded = load_document(serialize_document(hp::test::make_project(2)).text, options);
    CHECK(loaded.error == LoadError::too_old);
}
