// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the scan driver (run_scan, AsyncScan) against the in-process fake scanner: crash,
// hang and in-progress attribution, cache reuse on rescans, retries, cancellation.

#include "hp/scan/fingerprint.hpp"
#include "hp/scan/scanner.hpp"
#include "support/fake_scanner.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace hp::scan;
using hp::test::FakeLauncher;
using hp::test::TempDir;

namespace {

ScanOptions fast_options() {
    ScanOptions options;
    options.probe_timeout = std::chrono::milliseconds(400);
    options.heartbeat_timeout = std::chrono::milliseconds(60);
    options.startup_timeout = std::chrono::milliseconds(500);
    options.exit_timeout = std::chrono::milliseconds(50);
    return options;
}

std::string key(const TempDir& dir, const std::string& name) {
    return path_to_utf8((dir.path() / name).lexically_normal());
}

const ModuleReport& module(const ScanReport& report, const std::string& path) {
    const ModuleReport* found = report.find(path);
    REQUIRE(found != nullptr);
    return *found;
}

} // namespace

TEST_CASE("a first scan attributes every failure to the module that caused it", "[scan][driver]") {
    const TempDir dir("driver");
    for (const char* name : {"ok_a", "empty_b", "fail_c", "crash_d", "hang_e", "silent_f", "slow_g", "garbage_h",
                             "toomany_i"}) {
        dir.write(std::string(name) + ".clap", name);
    }
    dir.write("subdir/ok_j.CLAP", "ok_j");
    dir.write("notes.txt", "not a module");
    const std::vector<std::filesystem::path> roots = {dir.path()};

    FakeLauncher launcher;
    ScanCache cache;
    ScanOptions options = fast_options();
    std::uint32_t persisted = 0;
    std::uint32_t persisted_with_mark = 0;
    options.persist = [&](const ScanCache& snapshot) {
        ++persisted;
        std::uint32_t marks = 0;
        for (const auto& [path, entry] : snapshot.entries()) {
            marks += entry.state == EntryState::InProgress ? 1u : 0u;
        }
        CHECK(marks <= 1);
        persisted_with_mark += marks;
    };
    const ScanReport report = run_scan(roots, cache, launcher, options);

    REQUIRE(report.modules.size() == 10);
    CHECK(report.probes == 10);
    CHECK(report.hashed == 10);
    // One process for the first module, and a new one after each crash, hang or protocol error
    // that is followed by another module.
    CHECK(report.processes_started == 5);
    CHECK(launcher.stats->launches == 5);
    CHECK(launcher.stats->alive == 0);
    CHECK(persisted == 11);           // before every probe, and once at the end
    CHECK(persisted_with_mark == 10); // each probe was marked in progress while it ran

    const auto state = [&](const char* name) { return module(report, key(dir, name)).state; };
    CHECK(state("ok_a.clap") == EntryState::Ok);
    CHECK(state("empty_b.clap") == EntryState::Empty);
    CHECK(state("fail_c.clap") == EntryState::Failed);
    CHECK(state("crash_d.clap") == EntryState::Crashed);
    CHECK(state("hang_e.clap") == EntryState::Hung);
    CHECK(state("silent_f.clap") == EntryState::Hung);
    CHECK(state("slow_g.clap") == EntryState::Ok);
    CHECK(state("garbage_h.clap") == EntryState::ProtocolError);
    CHECK(state("toomany_i.clap") == EntryState::ProtocolError);
    CHECK(state("subdir/ok_j.CLAP") == EntryState::Ok);

    const CacheEntry* crash = cache.find(key(dir, "crash_d.clap"));
    REQUIRE(crash != nullptr);
    CHECK(crash->exit_code == 0xC0000005u);
    CHECK(crash->detail.find("0xC0000005") != std::string::npos);
    CHECK(cache.find(key(dir, "hang_e.clap"))->detail.find("did not finish") != std::string::npos);
    CHECK(cache.find(key(dir, "silent_f.clap"))->detail.find("no heartbeat") != std::string::npos);
    CHECK(cache.find(key(dir, "fail_c.clap"))->detail.find("load-failed") != std::string::npos);
    CHECK(cache.find(key(dir, "fail_c.clap"))->os_error == 193);
    CHECK(cache.find(key(dir, "ok_a.clap"))->plugins.size() == 1);
    CHECK(cache.find(key(dir, "toomany_i.clap"))->plugins.empty());
    for (const auto& [path, entry] : cache.entries()) {
        CHECK(entry.state != EntryState::InProgress);
    }

    SECTION("a rescan of the unchanged folder starts no process and hashes nothing") {
        const ScanReport again = run_scan(roots, cache, launcher, options);
        CHECK(again.processes_started == 0);
        CHECK(again.probes == 0);
        CHECK(again.hashed == 0);
        CHECK(launcher.stats->launches == 5);
        CHECK(module(again, key(dir, "ok_a.clap")).outcome == Outcome::Cached);
        CHECK(module(again, key(dir, "crash_d.clap")).outcome == Outcome::SkippedFailed);
        CHECK(module(again, key(dir, "crash_d.clap")).state == EntryState::Crashed);
        CHECK(module(again, key(dir, "hang_e.clap")).outcome == Outcome::SkippedFailed);
    }

    SECTION("retrying failures probes only the failed modules") {
        options.retry_failed = true;
        const ScanReport again = run_scan(roots, cache, launcher, options);
        CHECK(again.probes == 6); // fail, crash, hang, silent, garbage, toomany
        CHECK(module(again, key(dir, "ok_a.clap")).outcome == Outcome::Cached);
        CHECK(module(again, key(dir, "crash_d.clap")).outcome == Outcome::Scanned);
        CHECK(module(again, key(dir, "crash_d.clap")).state == EntryState::Crashed);
    }

    SECTION("a touched but unchanged module is hashed and not probed") {
        const auto file = dir.path() / "ok_a.clap";
        std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) + std::chrono::hours(2));
        const ScanReport again = run_scan(roots, cache, launcher, options);
        CHECK(again.hashed == 1);
        CHECK(again.probes == 0);
        CHECK(module(again, key(dir, "ok_a.clap")).outcome == Outcome::Cached);
        CHECK(cache.find(key(dir, "ok_a.clap"))->fingerprint.mtime == stat_file(file)->mtime);
    }

    SECTION("a changed module is probed again, a removed one is dropped") {
        dir.write("ok_a.clap", "ok_a, version 2");
        std::filesystem::remove(dir.path() / "empty_b.clap");
        const ScanReport again = run_scan(roots, cache, launcher, options);
        CHECK(again.probes == 1);
        CHECK(module(again, key(dir, "ok_a.clap")).outcome == Outcome::Scanned);
        REQUIRE(again.removed.size() == 1);
        CHECK(again.removed.front() == key(dir, "empty_b.clap"));
        CHECK(cache.find(key(dir, "empty_b.clap")) == nullptr);
    }
}

TEST_CASE("a module left in progress by an interrupted scan is marked as crashed", "[scan][driver]") {
    const TempDir dir("interrupted");
    const auto file = dir.write("ok_victim.clap", "content");
    ScanCache cache;
    CacheEntry entry;
    entry.path = key(dir, "ok_victim.clap");
    entry.fingerprint = *fingerprint_file(file);
    entry.state = EntryState::InProgress;
    cache.put(entry);
    const std::vector<std::filesystem::path> roots = {dir.path()};
    FakeLauncher launcher;

    const ScanReport report = run_scan(roots, cache, launcher, fast_options());
    CHECK(report.probes == 0);
    CHECK(module(report, entry.path).outcome == Outcome::Interrupted);
    CHECK(cache.find(entry.path)->state == EntryState::Crashed);

    // Until the user retries, it stays out of the scan.
    const ScanReport again = run_scan(roots, cache, launcher, fast_options());
    CHECK(module(again, entry.path).outcome == Outcome::SkippedFailed);

    ScanOptions retry = fast_options();
    retry.retry_failed = true;
    const ScanReport retried = run_scan(roots, cache, launcher, retry);
    CHECK(retried.probes == 1);
    CHECK(cache.find(entry.path)->state == EntryState::Ok);
}

TEST_CASE("a module replaced since an interrupted scan is probed, not blamed", "[scan][driver]") {
    const TempDir dir("replaced");
    const auto file = dir.write("ok_victim.clap", "content");
    ScanCache cache;
    CacheEntry entry;
    entry.path = key(dir, "ok_victim.clap");
    entry.fingerprint = *fingerprint_file(file);
    entry.state = EntryState::InProgress;
    cache.put(entry);
    dir.write("ok_victim.clap", "a new version of the module");
    const std::vector<std::filesystem::path> roots = {dir.path()};
    FakeLauncher launcher;

    const ScanReport report = run_scan(roots, cache, launcher, fast_options());
    CHECK(report.probes == 1);
    CHECK(module(report, entry.path).outcome == Outcome::Scanned);
    CHECK(cache.find(entry.path)->state == EntryState::Ok);
}

TEST_CASE("a re-probe that does not happen keeps what the cache knew", "[scan][driver]") {
    const TempDir dir("keep");
    dir.write("crash_a.clap", "a");
    dir.write("ok_b.clap", "b");
    const std::vector<std::filesystem::path> roots = {dir.path()};
    FakeLauncher launcher;
    ScanCache cache;
    (void)run_scan(roots, cache, launcher, fast_options());
    REQUIRE(cache.find(key(dir, "crash_a.clap"))->state == EntryState::Crashed);
    REQUIRE(cache.find(key(dir, "ok_b.clap"))->state == EntryState::Ok);
    const Fingerprint old_b = cache.find(key(dir, "ok_b.clap"))->fingerprint;

    // The crash is retried and ok_b has changed, but no scanner process can be started.
    dir.write("ok_b.clap", "b, version 2");
    launcher.fail = true;
    ScanOptions retry = fast_options();
    retry.retry_failed = true;
    const ScanReport failed = run_scan(roots, cache, launcher, retry);
    CHECK(module(failed, key(dir, "crash_a.clap")).outcome == Outcome::LaunchFailed);
    CHECK(module(failed, key(dir, "ok_b.clap")).outcome == Outcome::LaunchFailed);
    REQUIRE(cache.find(key(dir, "crash_a.clap")) != nullptr);
    CHECK(cache.find(key(dir, "crash_a.clap"))->state == EntryState::Crashed);
    CHECK(module(failed, key(dir, "crash_a.clap")).state == EntryState::Crashed);
    REQUIRE(cache.find(key(dir, "ok_b.clap")) != nullptr);
    CHECK(cache.find(key(dir, "ok_b.clap"))->fingerprint.sha256 == old_b.sha256);

    // Without a retry the crash is skipped again, and the changed module is probed.
    launcher.fail = false;
    const ScanReport again = run_scan(roots, cache, launcher, fast_options());
    CHECK(again.probes == 1);
    CHECK(module(again, key(dir, "crash_a.clap")).outcome == Outcome::SkippedFailed);
    CHECK(module(again, key(dir, "ok_b.clap")).outcome == Outcome::Scanned);
    CHECK(cache.find(key(dir, "ok_b.clap"))->fingerprint.sha256 != old_b.sha256);
}

TEST_CASE("entries under a root that cannot be listed are kept", "[scan][driver]") {
    const TempDir dir("unplugged");
    dir.write("present/ok_a.clap", "a");
    ScanCache cache;
    CacheEntry kept;
    kept.path = path_to_utf8((dir.path() / "unplugged" / "crash_x.clap").lexically_normal());
    kept.state = EntryState::Crashed;
    cache.put(kept);
    CacheEntry gone;
    gone.path = key(dir, "present/ok_gone.clap");
    gone.state = EntryState::Ok;
    cache.put(gone);
    const std::vector<std::filesystem::path> roots = {dir.path() / "present", dir.path() / "unplugged"};
    FakeLauncher launcher;

    const ScanReport report = run_scan(roots, cache, launcher, fast_options());
    CHECK_FALSE(report.truncated);
    REQUIRE(report.removed.size() == 1);
    CHECK(report.removed.front() == gone.path);
    CHECK(cache.find(gone.path) == nullptr);
    REQUIRE(cache.find(kept.path) != nullptr);
    CHECK(cache.find(kept.path)->state == EntryState::Crashed);
}

#ifndef _WIN32
// The Windows variant of this test (an access-control list that denies listing) is in
// tests/platform/test_scanner_win.cpp.
TEST_CASE("entries under a folder that cannot be listed are kept", "[scan][driver]") {
    namespace fs = std::filesystem;
    const TempDir dir("locked");
    dir.write("root/open/ok_a.clap", "a");
    dir.write("root/locked/crash_x.clap", "x");
    const fs::path locked = dir.path() / "root" / "locked";
    ScanCache cache;
    CacheEntry kept;
    kept.path = key(dir, "root/locked/crash_x.clap");
    kept.state = EntryState::Crashed;
    cache.put(kept);
    CacheEntry gone;
    gone.path = key(dir, "root/open/ok_gone.clap");
    gone.state = EntryState::Ok;
    cache.put(gone);

    fs::permissions(locked, fs::perms::none);
    struct Restore {
        fs::path path;
        ~Restore() {
            std::error_code ec;
            fs::permissions(path, fs::perms::owner_all, ec);
        }
    } restore{locked};
    std::error_code probe_ec;
    const fs::directory_iterator probe(locked, probe_ec);
    if (!probe_ec) {
        SKIP("permissions do not stop this user from listing a folder");
    }

    const std::vector<fs::path> roots = {dir.path() / "root"};
    FakeLauncher launcher;
    const ScanReport report = run_scan(roots, cache, launcher, fast_options());
    CHECK_FALSE(report.truncated);
    REQUIRE(report.modules.size() == 1);
    CHECK(report.modules.front().path == key(dir, "root/open/ok_a.clap"));
    REQUIRE(report.removed.size() == 1);
    CHECK(report.removed.front() == gone.path);
    REQUIRE(cache.find(kept.path) != nullptr);
    CHECK(cache.find(kept.path)->state == EntryState::Crashed);
}
#endif

TEST_CASE("a scanner that exits between probes is not blamed on the next module", "[scan][driver]") {
    const TempDir dir("between");
    dir.write("a_exitafter.clap", "1");
    dir.write("b_ok.clap", "2");
    // The prefixes decide the script, so name them accordingly.
    std::filesystem::rename(dir.path() / "a_exitafter.clap", dir.path() / "exitafter_a.clap");
    std::filesystem::rename(dir.path() / "b_ok.clap", dir.path() / "ok_b.clap");
    FakeLauncher launcher;
    ScanCache cache;
    const std::vector<std::filesystem::path> roots = {dir.path()};
    const ScanReport report = run_scan(roots, cache, launcher, fast_options());
    CHECK(module(report, key(dir, "exitafter_a.clap")).state == EntryState::Ok);
    CHECK(module(report, key(dir, "ok_b.clap")).state == EntryState::Ok);
    CHECK(report.processes_started == 2);
}

TEST_CASE("a heartbeat that crosses its probe's End is not blamed on the next module", "[scan][driver]") {
    const TempDir dir("latebeat");
    dir.write("latebeat_a.clap", "1");
    dir.write("ok_b.clap", "2");
    FakeLauncher launcher;
    ScanCache cache;
    const std::vector<std::filesystem::path> roots = {dir.path()};
    const ScanReport report = run_scan(roots, cache, launcher, fast_options());
    CHECK(module(report, key(dir, "latebeat_a.clap")).state == EntryState::Ok);
    CHECK(module(report, key(dir, "ok_b.clap")).state == EntryState::Ok);
    CHECK(report.processes_started == 1);
}

TEST_CASE("a launch failure leaves no in-progress marks behind", "[scan][driver]") {
    const TempDir dir("nolaunch");
    dir.write("ok_a.clap", "a");
    dir.write("ok_b.clap", "b");
    FakeLauncher launcher;
    launcher.fail = true;
    ScanCache cache;
    const std::vector<std::filesystem::path> roots = {dir.path()};
    const ScanReport report = run_scan(roots, cache, launcher, fast_options());
    CHECK(report.launch_error == "launch refused by the test");
    REQUIRE(report.modules.size() == 2);
    for (const ModuleReport& m : report.modules) {
        CHECK(m.outcome == Outcome::LaunchFailed);
    }
    CHECK(cache.size() == 0);
}

TEST_CASE("module listing is bounded and case-insensitive", "[scan][driver]") {
    const TempDir dir("listing");
    for (int i = 0; i < 5; ++i) {
        dir.write("m" + std::to_string(i) + (i % 2 == 0 ? ".clap" : ".Clap"), "x");
    }
    dir.write("deep/a/b/c/m.clap", "x");
    const std::vector<std::filesystem::path> roots = {dir.path(), dir.path() / "missing"};
    ScanOptions options;
    bool truncated = true;
    CHECK(list_modules(roots, options, &truncated).size() == 6);
    CHECK_FALSE(truncated);
    options.max_depth = 2;
    CHECK(list_modules(roots, options, &truncated).size() == 5);
    options.max_depth = 16;
    options.max_modules = 3;
    CHECK(list_modules(roots, options, &truncated).size() == 3);
    CHECK(truncated);

    // A truncated listing never drops cache entries.
    ScanCache cache;
    CacheEntry entry;
    entry.path = key(dir, "zz_gone.clap");
    entry.state = EntryState::Ok;
    cache.put(entry);
    FakeLauncher launcher;
    const ScanReport report = run_scan(roots, cache, launcher, options);
    CHECK(report.truncated);
    CHECK(report.removed.empty());
    CHECK(cache.find(entry.path) != nullptr);
}

TEST_CASE("an asynchronous scan returns at once, reports progress and can be cancelled", "[scan][driver][threads]") {
    const TempDir dir("async");
    dir.write("slow_a.clap", "a");
    dir.write("slow_b.clap", "b");
    const std::vector<std::filesystem::path> roots = {dir.path()};

    SECTION("completes") {
        auto launcher = std::make_shared<FakeLauncher>();
        const auto start = std::chrono::steady_clock::now();
        AsyncScan scan(roots, ScanCache{}, launcher, fast_options());
        const auto returned = std::chrono::steady_clock::now() - start;
        CHECK(returned < std::chrono::milliseconds(100)); // two slow modules take 300 ms
        AsyncScan::Result result = scan.wait();
        CHECK(scan.done());
        CHECK(scan.progress().total == 2);
        CHECK(scan.progress().done == 2);
        CHECK(result.report.probes == 2);
        CHECK(result.cache.size() == 2);
        CHECK(result.cache.find(key(dir, "slow_a.clap"))->state == EntryState::Ok);
    }

    SECTION("cancelled while a module hangs") {
        dir.write("hang_c.clap", "c");
        auto launcher = std::make_shared<FakeLauncher>();
        ScanOptions options = fast_options();
        options.probe_timeout = std::chrono::seconds(30);
        AsyncScan scan(roots, ScanCache{}, launcher, options);
        while (scan.progress().probing == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        // hang_c sorts first, so it is the module being probed now.
        scan.cancel();
        const auto start = std::chrono::steady_clock::now();
        AsyncScan::Result result = scan.wait();
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
        CHECK(result.report.cancelled);
        CHECK(module(result.report, key(dir, "hang_c.clap")).outcome == Outcome::Cancelled);
        CHECK(result.cache.find(key(dir, "hang_c.clap")) == nullptr);
        CHECK(launcher->stats->alive == 0);
    }
}
