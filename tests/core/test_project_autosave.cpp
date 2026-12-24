// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for autosave and crash recovery: the schedule, snapshots, the session marker, the
// recovery guard and the background writer.

#include "hp/project/autosave.hpp"
#include "hp/test/memory_fs.hpp"
#include "hp/test/project_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>

using namespace hp::project;
using hp::test::MemoryFs;
using namespace std::chrono_literals;

namespace {
using Clock = AutosaveSchedule::Clock;
} // namespace

TEST_CASE("the autosave schedule waits for changes and the interval", "[project][autosave]") {
    AutosaveSchedule s(120s);
    const Clock::time_point t0{};
    CHECK_FALSE(s.due(t0 + 1000s)); // nothing changed
    s.edited(t0 + 10s);
    CHECK(s.dirty());
    CHECK_FALSE(s.due(t0 + 129s));
    CHECK(s.due(t0 + 130s)); // 120 s after the first unsaved change
    s.edited(t0 + 125s);     // later edits do not postpone it
    CHECK(s.due(t0 + 130s));

    s.started(t0 + 130s);
    CHECK_FALSE(s.due(t0 + 1000s)); // one snapshot at a time
    s.edited(t0 + 140s);            // a change while the snapshot is written
    s.finished(t0 + 150s, true);
    CHECK(s.dirty());
    CHECK_FALSE(s.due(t0 + 259s));
    CHECK(s.due(t0 + 260s)); // interval counted from the change made during the run

    s.started(t0 + 260s);
    s.finished(t0 + 270s, true);
    CHECK_FALSE(s.dirty());

    s.edited(t0 + 300s);
    s.started(t0 + 420s);
    s.finished(t0 + 425s, false); // failed: retry one interval later
    CHECK(s.dirty());
    CHECK_FALSE(s.due(t0 + 544s));
    CHECK(s.due(t0 + 545s));

    s.saved(t0 + 546s); // a manual save clears pending changes
    CHECK_FALSE(s.dirty());
    CHECK_FALSE(s.due(t0 + 10'000s));
}

TEST_CASE("snapshots are numbered, thinned and never replace the document", "[project][autosave]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    const Project saved = hp::test::make_generation(1, 2000);
    REQUIRE(save_project(fs, saved).ok());
    const std::string document = fs.get("project.hdp.json");
    std::string path;
    for (std::uint64_t g = 2; g <= 9; ++g) {
        REQUIRE(write_snapshot(fs, hp::test::make_generation(g, 2000), 3, path).ok());
    }
    CHECK(path == "snapshots/autosave-000008.hdp.json");
    std::vector<NumberedFile> snaps;
    REQUIRE(list_numbered(fs, "snapshots", "autosave-", ".hdp.json", snaps).ok());
    CHECK(snaps.size() == 3);
    CHECK(fs.get("project.hdp.json") == document);
}

TEST_CASE("an abnormal exit is detected and the newest snapshot offered", "[project][autosave]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    REQUIRE(save_project(fs, hp::test::make_generation(1, 2000)).ok());

    // Clean session: marker written and removed.
    REQUIRE(write_session_marker(fs, SessionInfo{42, "2026-01-01 10:00", "studio"}).ok());
    REQUIRE(clear_session_marker(fs).ok());
    CHECK_FALSE(assess_previous_session(fs).abnormal_exit);

    // A session that died after writing two snapshots.
    REQUIRE(write_session_marker(fs, SessionInfo{43, "2026-01-01 11:00", "studio"}).ok());
    std::string path;
    REQUIRE(write_snapshot(fs, hp::test::make_generation(2, 2000), 5, path).ok());
    REQUIRE(write_snapshot(fs, hp::test::make_generation(3, 2000), 5, path).ok());
    fs.put("snapshots/autosave-000099.hdp.json", "{ torn"); // newest file is damaged

    const SessionAssessment a = assess_previous_session(fs);
    CHECK(a.abnormal_exit);
    REQUIRE(a.previous);
    CHECK(a.previous->process_id == 43);
    CHECK(a.previous->host == "studio");
    CHECK_FALSE(a.recovery_crashed);
    CHECK(a.newest_snapshot == "snapshots/autosave-000002.hdp.json");
    CHECK(a.snapshot_differs);

    // The user accepts the snapshot; the guard protects against a crash while doing so.
    REQUIRE(begin_recovery(fs).ok());
    CHECK(assess_previous_session(fs).recovery_crashed);
    const std::string before = fs.get("project.hdp.json");
    REQUIRE(restore_snapshot(fs, a.newest_snapshot).ok());
    REQUIRE(end_recovery(fs).ok());
    CHECK(fs.get("project.hdp.json") == fs.get(a.newest_snapshot));
    std::vector<NumberedFile> backups;
    REQUIRE(list_numbered(fs, "backups", "project-", ".hdp.json", backups).ok());
    REQUIRE_FALSE(backups.empty());
    CHECK(fs.get(backups.back().path) == before); // the replaced document is kept
    CHECK_FALSE(assess_previous_session(fs).recovery_crashed);
}

TEST_CASE("the background writer writes the newest submitted snapshot", "[project][autosave]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    {
        AutosaveWriter writer(fs, 4);
        for (std::uint64_t g = 1; g <= 20; ++g) {
            writer.submit(std::make_shared<const Project>(hp::test::make_generation(g, 1000)));
        }
        writer.flush();
        CHECK(writer.failed() == 0);
        CHECK(writer.written() >= 1);
        CHECK(writer.written() <= 20);
        CHECK(writer.last_status().ok());
        // An invalid project is reported as a failure, not thrown.
        Project bad = hp::test::make_generation(21, 1000);
        bad.tempo.bpm = -1.0;
        writer.submit(std::make_shared<const Project>(bad));
        writer.flush();
        CHECK(writer.failed() == 1);
    }
    std::vector<NumberedFile> snaps;
    REQUIRE(list_numbered(fs, "snapshots", "autosave-", ".hdp.json", snaps).ok());
    REQUIRE_FALSE(snaps.empty());
    const LoadResult newest = load_document(fs.get(snaps.back().path));
    REQUIRE(newest.ok());
    CHECK(hp::test::generation_of(newest.project) == 20); // the last valid submission
}
