// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the bundle save procedure and open-with-recovery, on the in-memory file system.
// The crash-consistency test stops a save after every possible number of primitive steps and
// checks that opening the bundle afterwards always yields the old or the new document.

#include "hp/project/autosave.hpp"
#include "hp/project/bundle.hpp"
#include "hp/project/sha256.hpp"
#include "hp/test/memory_fs.hpp"
#include "hp/test/project_fixtures.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

using namespace hp::project;
using hp::test::MemoryFs;

namespace {

std::string text_of(const Project& p) {
    const SerializeResult s = serialize_document(p);
    REQUIRE(s.ok());
    return s.text;
}

void put_file_states(MemoryFs& fs, std::uint64_t seed) {
    std::string sha;
    REQUIRE(put_state(fs, hp::test::file_state_bytes(seed), sha).ok());
}

std::size_t count_temps(const MemoryFs& fs) {
    std::size_t n = 0;
    for (const std::string& f : fs.files()) {
        const std::size_t slash = f.rfind('/');
        if (is_temp_name(slash == std::string::npos ? f : f.substr(slash + 1))) {
            ++n;
        }
    }
    return n;
}

constexpr std::string_view kSession = "test session";

/// Opens as the session that holds the bundle lock, so that recovery may change the bundle.
OpenResult open_locked(MemoryFs& fs) {
    if (!holds_lock(fs, kSession)) {
        std::string holder;
        REQUIRE(acquire_lock(fs, kSession, holder).ok());
    }
    OpenOptions options;
    options.lock_owner = std::string(kSession);
    return open_project(fs, options);
}

} // namespace

TEST_CASE("a new bundle gets the full layout and a first save", "[project][bundle]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    for (const char* folder : {"media", "media/recorded", "media/imported", "state", "snapshots", "backups",
                               "renders", "cache"}) {
        DirEntry e;
        REQUIRE(fs.stat(folder, e).ok());
        CHECK(e.kind == EntryKind::folder);
    }
    const Project p = hp::test::make_project(1);
    put_file_states(fs, 1);
    const SaveResult saved = save_project(fs, p);
    REQUIRE(saved.ok());
    CHECK(saved.backup.empty()); // nothing to back up yet
    CHECK(fs.get("project.hdp.json") == text_of(p));

    const OpenResult opened = open_project(fs);
    REQUIRE(opened.status == OpenStatus::ok);
    CHECK(opened.missing_state.empty());
    CHECK(text_of(opened.load.project) == text_of(p));
}

TEST_CASE("each save keeps the previous document as a numbered backup", "[project][bundle]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    SaveOptions options;
    options.keep_backups = 3;
    std::vector<std::string> texts;
    for (std::uint64_t g = 0; g < 6; ++g) {
        const Project p = hp::test::make_generation(g, 2000);
        texts.push_back(text_of(p));
        REQUIRE(save_project(fs, p, options).ok());
    }
    std::vector<NumberedFile> backups;
    REQUIRE(list_numbered(fs, "backups", "project-", ".hdp.json", backups).ok());
    REQUIRE(backups.size() == 3);
    CHECK(backups[0].path == "backups/project-000003.hdp.json");
    CHECK(backups[2].path == "backups/project-000005.hdp.json");
    CHECK(fs.get(backups[2].path) == texts[4]); // newest backup is the previous document
    CHECK(fs.get("project.hdp.json") == texts[5]);
    CHECK(count_temps(fs) == 0);
}

TEST_CASE("backup numbering survives gaps, strange names and taken names", "[project][bundle]") {
    const std::string gen1 = text_of(hp::test::make_generation(1, 2000));
    const Project gen2 = hp::test::make_generation(2, 2000);
    const auto backups_of = [](MemoryFs& fs) {
        std::vector<NumberedFile> out;
        REQUIRE(list_numbered(fs, "backups", "project-", ".hdp.json", out).ok());
        std::vector<std::string> paths;
        for (const NumberedFile& f : out) {
            paths.push_back(f.path);
        }
        return paths;
    };

    SECTION("gaps and names that are not numbers") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", gen1);
        fs.put("backups/project-000001.hdp.json", gen1);
        fs.put("backups/project-000007.hdp.json", gen1);
        fs.put("backups/project-abcdef.hdp.json", "x");
        fs.put("backups/project-12.hdp.json", "x");             // fewer than 6 digits
        fs.put("backups/project-+00009.hdp.json", "x");
        fs.put("backups/project-0000000000000000009.hdp.json", "x"); // 19 digits
        SaveOptions options;
        options.keep_backups = 2;
        const SaveResult r = save_project(fs, gen2, options);
        REQUIRE(r.ok());
        CHECK(r.backup == "backups/project-000008.hdp.json");
        CHECK(backups_of(fs) ==
              std::vector<std::string>{"backups/project-000007.hdp.json", "backups/project-000008.hdp.json"});
        CHECK(fs.has("backups/project-abcdef.hdp.json")); // not part of the series: never removed
        CHECK(fs.has("backups/project-12.hdp.json"));
    }
    SECTION("a folder or link holding the next number does not block saving") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", gen1);
        fs.put("backups/project-000001.hdp.json", gen1);
        fs.put_folder("backups/project-000002.hdp.json");
        fs.put_link("backups/project-000003.hdp.json");
        const SaveResult r = save_project(fs, gen2);
        REQUIRE(r.ok());
        CHECK(r.backup == "backups/project-000004.hdp.json");
        CHECK(fs.get("backups/project-000004.hdp.json") == gen1);
    }
    SECTION("an exhausted series is renumbered in order") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", gen1);
        fs.put("backups/project-000005.hdp.json", "oldest");
        fs.put("backups/project-999999999999999998.hdp.json", "older");
        fs.put("backups/project-999999999999999999.hdp.json", "newest");
        for (int round = 0; round < 2; ++round) {
            const SaveResult r = save_project(fs, gen2);
            REQUIRE(r.ok());
            CHECK(r.backup == (round == 0 ? "backups/project-000004.hdp.json" : "backups/project-000005.hdp.json"));
        }
        CHECK(backups_of(fs) == std::vector<std::string>{
                                    "backups/project-000001.hdp.json", "backups/project-000002.hdp.json",
                                    "backups/project-000003.hdp.json", "backups/project-000004.hdp.json",
                                    "backups/project-000005.hdp.json"});
        CHECK(fs.get("backups/project-000001.hdp.json") == "oldest");
        CHECK(fs.get("backups/project-000002.hdp.json") == "older");
        CHECK(fs.get("backups/project-000003.hdp.json") == "newest");
        CHECK(fs.get("backups/project-000004.hdp.json") == gen1);
    }
    SECTION("names with extra leading zeros are not part of the series") {
        // "project-0000002" and "project-000002" would both be number 2; renumbering an
        // exhausted series must never be sent onto a name that has not moved yet.
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", gen1);
        fs.put("backups/project-000001.hdp.json", "one");
        fs.put("backups/project-0000002.hdp.json", "alias");
        fs.put("backups/project-000002.hdp.json", "two");
        fs.put_folder("backups/project-0000003.hdp.json");
        fs.put("backups/project-000003.hdp.json", "three");
        fs.put("backups/project-999999999999999999.hdp.json", "newest");
        for (int round = 0; round < 2; ++round) {
            const SaveResult r = save_project(fs, gen2);
            INFO("round " << round);
            REQUIRE(r.ok());
            CHECK(r.backup == (round == 0 ? "backups/project-000005.hdp.json" : "backups/project-000006.hdp.json"));
        }
        CHECK(fs.get("backups/project-000002.hdp.json") == "two");
        CHECK(fs.get("backups/project-000003.hdp.json") == "three");
        CHECK(fs.get("backups/project-000004.hdp.json") == "newest");
        CHECK(fs.get("backups/project-0000002.hdp.json") == "alias"); // not of the form: never touched
    }
    SECTION("the last number held by a folder") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", gen1);
        fs.put_folder("backups/project-999999999999999999.hdp.json");
        fs.put_folder("backups/project-000001.hdp.json");
        const SaveResult r = save_project(fs, gen2);
        REQUIRE(r.ok());
        CHECK(r.backup == "backups/project-000002.hdp.json");
        CHECK(save_project(fs, gen2).backup == "backups/project-000003.hdp.json");
    }
}

TEST_CASE("snapshot numbering uses the same rules", "[project][bundle]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    fs.put_folder("snapshots/autosave-000001.hdp.json");
    fs.put("snapshots/autosave-999999999999999999.hdp.json", "planted");
    std::string path;
    REQUIRE(write_snapshot(fs, hp::test::make_generation(3, 1000), 5, path).ok());
    CHECK(path == "snapshots/autosave-000003.hdp.json");
    CHECK(fs.get("snapshots/autosave-000002.hdp.json") == "planted");
}

TEST_CASE("a project whose file-based state is missing is not saved", "[project][bundle]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    const SaveResult r = save_project(fs, hp::test::make_project(2));
    CHECK_FALSE(r.ok());
    CHECK_FALSE(fs.has("project.hdp.json"));
    put_file_states(fs, 2);
    CHECK(save_project(fs, hp::test::make_project(2)).ok());
    // A state file that disappears later is reported on open, not fatal.
    for (const std::string& f : fs.files()) {
        if (f.rfind("state/", 0) == 0) {
            REQUIRE(fs.remove_file(f).ok());
        }
    }
    const OpenResult opened = open_project(fs);
    CHECK(opened.status == OpenStatus::ok);
    CHECK(opened.missing_state.size() == 1);
}

TEST_CASE("state files are content-addressed and written once", "[project][bundle]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    std::string a;
    std::string b;
    REQUIRE(put_state(fs, "same bytes", a).ok());
    const auto steps = fs.steps_taken();
    REQUIRE(put_state(fs, "same bytes", b).ok());
    CHECK(a == b);
    CHECK(fs.steps_taken() == steps); // nothing written the second time
    CHECK(fs.get("state/" + a + ".bin") == "same bytes");
    // A link at the state file's name is refused, never written through.
    fs.put_link("state/" + sha256_hex("other") + ".bin");
    std::string c;
    CHECK(put_state(fs, "other", c).error == FsError::link);
}

TEST_CASE("a crash at any step of a save leaves the old or the new document", "[project][bundle][crash]") {
    MemoryFs base;
    REQUIRE(create_layout(base).ok());
    const Project old_project = hp::test::make_generation(1, 4000);
    const Project new_project = hp::test::make_generation(2, 4000);
    REQUIRE(save_project(base, old_project).ok());
    const std::string old_text = text_of(old_project);
    const std::string new_text = text_of(new_project);

    std::size_t crashes = 0;
    std::size_t saw_old = 0;
    std::size_t saw_new = 0;
    for (std::int64_t k = 0;; ++k) {
        MemoryFs fs;
        fs.assign_from(base);
        fs.crash_after(k);
        const SaveResult r = save_project(fs, new_project);
        if (!fs.crashed()) {
            REQUIRE(r.ok());
            CHECK(fs.get("project.hdp.json") == new_text);
            break;
        }
        ++crashes;
        fs.restart();
        const OpenResult opened = open_locked(fs);
        INFO("crash after " << k << " steps: " << open_status_name(opened.status));
        REQUIRE(opened.status == OpenStatus::ok);
        const std::string now = fs.get("project.hdp.json");
        REQUIRE((now == old_text || now == new_text));
        (now == old_text ? saw_old : saw_new) += 1;
        CHECK(count_temps(fs) == 0); // recovery cleaned up
        REQUIRE(k < 1000);
    }
    CHECK(crashes >= 8); // backup (4 steps), document (4 steps), plus folder and pruning
    CHECK(saw_old > 0);
}

TEST_CASE("a crash during the first save of a new bundle is recovered", "[project][bundle][crash]") {
    const Project p = hp::test::make_generation(7, 3000);
    const std::string text = text_of(p);
    std::size_t recovered = 0;
    for (std::int64_t k = 0;; ++k) {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.crash_after(k);
        (void)save_project(fs, p);
        if (!fs.crashed()) {
            break;
        }
        fs.restart();
        const OpenResult opened = open_locked(fs);
        INFO("crash after " << k << " steps: " << open_status_name(opened.status));
        if (opened.status == OpenStatus::not_found) {
            // Crashed before the temporary file was complete: there is no document yet.
            CHECK_FALSE(fs.has("project.hdp.json"));
        } else {
            // Crashed after the temporary file was complete but before the rename: recovery
            // finishes the rename.
            REQUIRE(opened.status == OpenStatus::recovered);
            CHECK(fs.get("project.hdp.json") == text);
            CHECK(count_temps(fs) == 0);
            ++recovered;
        }
        REQUIRE(k < 100);
    }
    CHECK(recovered == 1);
}

TEST_CASE("a missing document is restored from a complete temporary file or a backup", "[project][bundle]") {
    const std::string gen1 = text_of(hp::test::make_generation(1, 2000));
    const std::string gen2 = text_of(hp::test::make_generation(2, 2000));

    SECTION("one complete temporary file") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("backups/project-000001.hdp.json", gen1);
        fs.put(temp_name_for("project.hdp.json", 0xabc), gen2);
        fs.put(temp_name_for("project.hdp.json", 0xdef), gen2.substr(0, 100)); // torn, ignored
        const OpenResult r = open_locked(fs);
        REQUIRE(r.status == OpenStatus::recovered);
        CHECK(r.recovered_from == temp_name_for("project.hdp.json", 0xabc));
        CHECK(fs.get("project.hdp.json") == gen2);
        CHECK(count_temps(fs) == 0);
    }
    SECTION("only backups") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("backups/project-000001.hdp.json", gen1);
        fs.put("backups/project-000002.hdp.json", gen2);
        fs.put("backups/project-000003.hdp.json", "{ damaged");
        const OpenResult r = open_locked(fs);
        REQUIRE(r.status == OpenStatus::recovered);
        CHECK(r.recovered_from == "backups/project-000002.hdp.json"); // newest that loads
        CHECK(fs.get("project.hdp.json") == gen2);
    }
    SECTION("two complete temporary files are ambiguous") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put(temp_name_for("project.hdp.json", 1), gen1);
        fs.put(temp_name_for("project.hdp.json", 2), gen2);
        const OpenResult r = open_project(fs);
        CHECK(r.status == OpenStatus::needs_decision);
        CHECK(r.candidates.size() == 2);
        CHECK_FALSE(fs.has("project.hdp.json"));
    }
    SECTION("nothing at all") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        CHECK(open_project(fs).status == OpenStatus::not_found);
    }
}

TEST_CASE("a damaged or newer document is never replaced automatically", "[project][bundle]") {
    const std::string gen1 = text_of(hp::test::make_generation(1, 2000));

    SECTION("damaged") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", "{\"format\": \"handuphase.project\", \"schema\": 1, oops");
        fs.put("backups/project-000004.hdp.json", gen1);
        const OpenResult r = open_project(fs);
        REQUIRE(r.status == OpenStatus::needs_decision);
        REQUIRE(r.candidates.size() == 1);
        CHECK(fs.get("project.hdp.json").find("oops") != std::string::npos); // untouched

        std::string aside;
        CHECK(restore_document(fs, r.candidates.front(), kSession, aside).error == FsError::access_denied);
        CHECK(fs.get("project.hdp.json").find("oops") != std::string::npos); // lock not held: untouched
        std::string holder;
        REQUIRE(acquire_lock(fs, kSession, holder).ok());
        REQUIRE(restore_document(fs, r.candidates.front(), kSession, aside).ok());
        CHECK(aside == "project.hdp.json.damaged-1");
        CHECK(fs.get(aside).find("oops") != std::string::npos); // kept for the user
        CHECK(fs.get("project.hdp.json") == gen1);
        CHECK(open_project(fs).status == OpenStatus::ok);
    }
    SECTION("newer version") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        DecodeResult d = decode_json(gen1);
        REQUIRE(d.ok());
        d.value["schema"] = 50;
        d.value["minReader"] = 40;
        const std::string newer = canonical_text(d.value);
        fs.put("project.hdp.json", newer);
        fs.put("backups/project-000001.hdp.json", gen1);
        fs.put(temp_name_for("project.hdp.json", 9), "partial");
        const OpenResult r = open_project(fs);
        CHECK(r.status == OpenStatus::newer_version);
        CHECK(fs.get("project.hdp.json") == newer);
        CHECK(count_temps(fs) == 1); // nothing touched, not even stale files
    }
    SECTION("restoring requires a candidate that loads") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", "broken");
        fs.put("backups/project-000001.hdp.json", "also broken");
        std::string holder;
        REQUIRE(acquire_lock(fs, kSession, holder).ok());
        std::string aside;
        CHECK_FALSE(restore_document(fs, "backups/project-000001.hdp.json", kSession, aside).ok());
        CHECK(fs.get("project.hdp.json") == "broken");
        CHECK_FALSE(restore_document(fs, "project.hdp.json", kSession, aside).ok());
        CHECK_FALSE(restore_document(fs, "../elsewhere.json", kSession, aside).ok());
    }
}

TEST_CASE("a project opened read-only is not saved or snapshotted", "[project][bundle]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    const std::string gen1 = text_of(hp::test::make_generation(1, 2000));
    DecodeResult d = decode_json(gen1);
    REQUIRE(d.ok());
    d.value["schema"] = kSchemaVersion + 1; // newer schema, but readable: opens read-only
    const std::string newer = canonical_text(d.value);
    fs.put("project.hdp.json", newer);
    const OpenResult opened = open_project(fs);
    REQUIRE(opened.status == OpenStatus::ok);
    REQUIRE(opened.load.read_only);
    const auto files_before = fs.files();

    const SaveResult saved = save_project(fs, opened.load.project);
    CHECK_FALSE(saved.ok());
    REQUIRE(saved.issue.has_value());
    CHECK(saved.issue->kind == LoadError::too_new);
    CHECK(fs.get("project.hdp.json") == newer); // untouched
    CHECK(fs.files() == files_before);          // no backup taken either
    std::string snapshot;
    CHECK_FALSE(write_snapshot(fs, opened.load.project, 3, snapshot).ok());
    CHECK(fs.files() == files_before);
}

TEST_CASE("a crash at any step of a restore leaves a recoverable bundle", "[project][bundle][crash]") {
    const std::string damaged = "{\"format\": \"handuphase.project\", \"schema\": 1, oops";
    const std::string chosen = text_of(hp::test::make_generation(5, 3000));
    const std::string other = text_of(hp::test::make_generation(6, 3000));
    // Candidates that open_project() would not find by itself (a snapshot, with no backup at
    // all), one it would (a backup), and a complete temporary document; each alone, and each
    // beside a second complete temporary document, so that a crash while the document is
    // aside leaves a choice for the user instead of an automatic recovery.
    const std::string temp_candidate = temp_name_for("project.hdp.json", 0x42);
    const std::string other_temp = temp_name_for("project.hdp.json", 0x43);
    const std::vector<std::string> candidates = {"snapshots/autosave-000001.hdp.json",
                                                 "backups/project-000003.hdp.json", temp_candidate};
    std::size_t asked_again = 0;
    for (const bool second_temp : {false, true}) {
        for (const std::string& candidate : candidates) {
            MemoryFs base;
            REQUIRE(create_layout(base).ok());
            base.put("project.hdp.json", damaged);
            base.put(candidate, chosen);
            if (second_temp) {
                base.put(other_temp, other);
            }
            std::string holder;
            REQUIRE(acquire_lock(base, kSession, holder).ok());
            std::size_t crashes = 0;
            for (std::int64_t k = 0;; ++k) {
                MemoryFs fs;
                fs.assign_from(base);
                fs.crash_after(k);
                std::string aside;
                const FsStatus st = restore_document(fs, candidate, kSession, aside);
                INFO(candidate << (second_temp ? " beside another temporary" : "") << ", crash after " << k
                               << " steps");
                if (!fs.crashed()) {
                    REQUIRE(st.ok());
                    CHECK(aside == "project.hdp.json.damaged-1");
                    CHECK(fs.get(aside) == damaged);
                    CHECK(fs.get("project.hdp.json") == chosen);
                    break;
                }
                ++crashes;
                fs.restart();
                // The damaged document is never lost.
                CHECK((fs.get("project.hdp.json") == damaged || fs.get("project.hdp.json.damaged-1") == damaged));
                const bool document_aside = !fs.has("project.hdp.json");

                // A session without the lock changes nothing, and is asked to decide when the
                // document is aside.
                const auto files_before = fs.files();
                const OpenResult unlocked = open_project(fs);
                CHECK(unlocked.lock_not_held);
                CHECK(fs.files() == files_before);
                if (document_aside) {
                    CHECK(unlocked.status == OpenStatus::needs_decision);
                }

                const OpenResult r = open_locked(fs);
                INFO(open_status_name(r.status));
                if (r.usable()) {
                    CHECK(fs.get("project.hdp.json") == chosen);
                    CHECK_FALSE((second_temp && document_aside)); // several temporaries: never automatic
                } else {
                    // Nothing was lost: the document is still the damaged one or is aside, the
                    // user is asked again, and the choice is still there (as a listed
                    // candidate, or where it was).
                    REQUIRE(r.status == OpenStatus::needs_decision);
                    if (document_aside) {
                        CHECK(second_temp);
                        CHECK_FALSE(fs.has("project.hdp.json"));
                        CHECK(std::find(r.candidates.begin(), r.candidates.end(), other_temp) != r.candidates.end());
                        ++asked_again;
                    } else {
                        CHECK(fs.get("project.hdp.json") == damaged);
                    }
                    std::string retry = candidate;
                    for (const std::string& c : r.candidates) {
                        if (fs.get(c) == chosen) {
                            retry = c;
                            break;
                        }
                    }
                    REQUIRE(fs.get(retry) == chosen);
                    std::string again;
                    REQUIRE(restore_document(fs, retry, kSession, again).ok());
                    CHECK(fs.get("project.hdp.json") == chosen);
                    CHECK(open_locked(fs).status == OpenStatus::ok);
                }
                REQUIRE(k < 100);
            }
            CHECK(crashes >= 1);
        }
    }
    CHECK(asked_again >= 3); // each candidate, crashed while the document was aside
}

TEST_CASE("links in the bundle are refused by the bundle layer", "[project][bundle]") {
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    fs.put_link("project.hdp.json");
    const OpenResult r = open_project(fs);
    CHECK(r.status == OpenStatus::io_error);
    CHECK(r.fs.error == FsError::link);
    CHECK(save_project(fs, hp::test::make_generation(1, 1000), SaveOptions{product_maxima(), 0}).status.error ==
          FsError::link);
}

TEST_CASE("recovery changes nothing unless this session holds the lock", "[project][bundle]") {
    const std::string gen1 = text_of(hp::test::make_generation(1, 2000));
    const std::string gen2 = text_of(hp::test::make_generation(2, 2000));
    const std::string in_flight = temp_name_for("project.hdp.json", 0x5a5a);
    const std::string backup_temp = "backups/" + temp_name_for("project-000003.hdp.json", 0x77);

    SECTION("another session is saving") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        std::string holder;
        REQUIRE(acquire_lock(fs, "session A", holder).ok());
        fs.put("project.hdp.json", gen1);
        fs.put(in_flight, gen2);          // session A's save, written but not yet renamed
        fs.put(backup_temp, gen1.substr(0, 10));

        OpenOptions options;
        options.lock_owner = "session B";
        const OpenResult r = open_project(fs, options);
        CHECK(r.status == OpenStatus::ok);
        CHECK(r.lock_not_held);
        CHECK(r.removed.empty());
        CHECK(fs.has(in_flight)); // session A can still finish its save
        CHECK(fs.has(backup_temp));
        REQUIRE(fs.rename(in_flight, "project.hdp.json", true).ok());

        std::vector<std::string> removed;
        CHECK(remove_stale_temporaries(fs, "session B", removed).error == FsError::access_denied);
        CHECK(remove_stale_temporaries(fs, "", removed).error == FsError::access_denied);
        CHECK(fs.has(backup_temp));
        CHECK(removed.empty());
    }
    SECTION("no session holds the lock") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put(in_flight, gen2); // a document that is missing, with one complete temporary file
        const OpenResult r = open_project(fs);
        CHECK(r.status == OpenStatus::needs_decision);
        CHECK(r.lock_not_held);
        CHECK(r.candidates == std::vector<std::string>{in_flight});
        CHECK_FALSE(fs.has("project.hdp.json")); // not renamed into place
        CHECK(fs.has(in_flight));
    }
    SECTION("this session holds the lock") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        fs.put("project.hdp.json", gen1);
        fs.put(backup_temp, "torn");
        const OpenResult r = open_locked(fs);
        CHECK(r.status == OpenStatus::ok);
        CHECK_FALSE(r.lock_not_held);
        CHECK(r.removed == std::vector<std::string>{backup_temp});
        CHECK(count_temps(fs) == 0);
    }
}

TEST_CASE("a session cannot restore while another session holds the lock", "[project][bundle]") {
    // Session A is saving over a damaged document: its temporary document is complete but not
    // yet renamed. Session B, without the lock, is offered it as a candidate but must not use it.
    const std::string gen1 = text_of(hp::test::make_generation(1, 2000));
    const std::string in_flight = temp_name_for("project.hdp.json", 0x5a5a);
    MemoryFs fs;
    REQUIRE(create_layout(fs).ok());
    std::string holder;
    REQUIRE(acquire_lock(fs, "session A", holder).ok());
    fs.put("project.hdp.json", "{ damaged");
    fs.put(in_flight, gen1);
    OpenOptions options;
    options.lock_owner = "session B";
    const OpenResult r = open_project(fs, options);
    REQUIRE(r.status == OpenStatus::needs_decision);
    REQUIRE(r.candidates == std::vector<std::string>{in_flight});
    std::string aside;
    CHECK(restore_document(fs, in_flight, "session B", aside).error == FsError::access_denied);
    CHECK(restore_document(fs, in_flight, "", aside).error == FsError::access_denied);
    CHECK(aside.empty());
    CHECK(fs.get("project.hdp.json") == "{ damaged");
    CHECK(fs.has(in_flight)); // session A's rename can still happen
    CHECK(fs.rename(in_flight, "project.hdp.json", true).ok());
}

TEST_CASE("a lock left behind by a crashed session can be taken over", "[project][bundle]") {
    const std::string gen1 = text_of(hp::test::make_generation(1, 2000));

    SECTION("a crash during the first save, while holding the lock") {
        MemoryFs fs;
        REQUIRE(create_layout(fs).ok());
        std::string holder;
        REQUIRE(acquire_lock(fs, "session A", holder).ok());
        fs.put(temp_name_for("project.hdp.json", 0x11), gen1); // complete, not yet renamed
        fs.put("backups/" + temp_name_for("project-000001.hdp.json", 0x22), "torn");

        CHECK(acquire_lock(fs, "session B", holder).error == FsError::exists);
        REQUIRE(holder == "session A");
        // The user confirms that session A is gone.
        std::string now;
        REQUIRE(take_over_lock(fs, holder, "session B", now).ok());
        CHECK(holds_lock(fs, "session B"));
        CHECK_FALSE(holds_lock(fs, "session A"));
        OpenOptions options;
        options.lock_owner = "session B";
        const OpenResult r = open_project(fs, options);
        REQUIRE(r.status == OpenStatus::recovered);
        CHECK_FALSE(r.lock_not_held);
        CHECK(fs.get("project.hdp.json") == gen1);
        CHECK(count_temps(fs) == 0);
    }
    SECTION("only the lock that was judged stale is taken over") {
        MemoryFs fs;
        std::string holder;
        REQUIRE(acquire_lock(fs, "session C", holder).ok()); // not the holder the user saw
        CHECK(take_over_lock(fs, "session A", "session B", holder).error == FsError::exists);
        CHECK(holder == "session C");
        CHECK(holds_lock(fs, "session C"));
        CHECK(take_over_lock(fs, "session C", "", holder).error == FsError::invalid_path);
        CHECK(take_over_lock(fs, "session C", "session C", holder).error == FsError::invalid_path);
        CHECK(holds_lock(fs, "session C"));
    }
    SECTION("a lock that is gone by then is simply acquired") {
        MemoryFs fs;
        std::string holder;
        REQUIRE(take_over_lock(fs, "session A", "session B", holder).ok());
        CHECK(holds_lock(fs, "session B"));
    }
    SECTION("a crash at any step leaves a lock that can be taken or one already taken") {
        MemoryFs base;
        std::string holder;
        REQUIRE(acquire_lock(base, "session A", holder).ok());
        for (std::int64_t k = 0;; ++k) {
            MemoryFs fs;
            fs.assign_from(base);
            fs.crash_after(k);
            const FsStatus st = take_over_lock(fs, "session A", "session B", holder);
            INFO("crash after " << k << " steps");
            if (!fs.crashed()) {
                REQUIRE(st.ok());
                CHECK(holds_lock(fs, "session B"));
                CHECK(count_temps(fs) == 0);
                break;
            }
            fs.restart();
            if (!holds_lock(fs, "session B")) {
                // Starting again succeeds: the lock is still the stale one, or gone (moved
                // aside), or empty (the crash came while creating the new one, which a crash
                // in acquire_lock() can leave as well).
                std::string seen;
                const FsStatus again = acquire_lock(fs, "session B", seen);
                if (again.error == FsError::exists) {
                    CHECK((seen == "session A" || seen.empty()));
                    REQUIRE(take_over_lock(fs, seen, "session B", holder).ok());
                } else {
                    REQUIRE(again.ok());
                }
            }
            std::vector<std::string> removed;
            REQUIRE(remove_stale_temporaries(fs, "session B", removed).ok());
            CHECK(count_temps(fs) == 0);
            REQUIRE(k < 100);
        }
    }
}

TEST_CASE("the lock file is exclusive", "[project][bundle]") {
    MemoryFs fs;
    std::string holder;
    REQUIRE(acquire_lock(fs, "session A", holder).ok());
    CHECK(acquire_lock(fs, "session B", holder).error == FsError::exists);
    CHECK(holder == "session A");
    REQUIRE(release_lock(fs).ok());
    CHECK(acquire_lock(fs, "session B", holder).ok());
}
