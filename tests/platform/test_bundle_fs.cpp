// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the platform project file-system layer on the real file system: basic operations,
// AtomicFile, and the junction / symbolic link / hard link / path traversal matrix. Every test
// works inside its own scratch folder under the system's temporary folder; links are created
// only there, and each test checks that a "victim" folder next to the bundle is unchanged.

#include "hp/platform/bundle_fs.hpp"
#include "hp/project/bundle.hpp"
#include "hp/test/project_fixtures.hpp"
#include "support/links.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace hp::project;
using hp::platform::BundleFolderOptions;
using hp::platform::open_bundle_folder;
using hp::test::LinkKind;
namespace fs = std::filesystem;

namespace {

/// A scratch folder with "bundle/" (the project) and "outside/" (must never change).
class Sandbox {
public:
    Sandbox() : root_(hp::test::make_scratch_folder("fs")) {
        fs::create_directory(outside());
        hp::test::write_text(outside() / "secret.txt", "outside data");
        FsStatus st;
        fs_ = open_bundle_folder(bundle(), BundleFolderOptions{true}, st);
        INFO(fs_error_name(st.error) << " " << st.detail);
        REQUIRE(fs_);
        snapshot_ = contents(outside());
    }
    ~Sandbox() {
        fs_.reset();
        hp::test::remove_scratch_folder(root_);
    }
    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;
    Sandbox(Sandbox&&) = delete;
    Sandbox& operator=(Sandbox&&) = delete;

    [[nodiscard]] fs::path root() const { return root_; }
    [[nodiscard]] fs::path bundle() const { return root_ / "bundle"; }
    [[nodiscard]] fs::path outside() const { return root_ / "outside"; }
    IBundleFileSystem& fs() { return *fs_; }

    /// Every file under `dir` with its content.
    static std::map<std::string, std::string> contents(const fs::path& dir) {
        std::map<std::string, std::string> out;
        for (const auto& e : fs::recursive_directory_iterator(dir)) {
            if (e.is_regular_file()) {
                out[fs::relative(e.path(), dir).generic_string()] = hp::test::read_text(e.path());
            }
        }
        return out;
    }
    void check_outside_unchanged() const { CHECK(contents(outside()) == snapshot_); }

    bool link(LinkKind kind, const std::string& in_bundle, const fs::path& target) {
        std::string why;
        if (!hp::test::make_link(kind, bundle() / in_bundle, target, why)) {
            WARN("link not created, case skipped: " << why);
            return false;
        }
        return true;
    }

private:
    fs::path root_;
    std::unique_ptr<IBundleFileSystem> fs_;
    std::map<std::string, std::string> snapshot_;
};

std::size_t temps_in(const fs::path& dir) {
    std::size_t n = 0;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (is_temp_name(e.path().filename().string())) {
            ++n;
        }
    }
    return n;
}

} // namespace

TEST_CASE("basic operations on a real project folder", "[platform][fs]") {
    Sandbox s;
    IBundleFileSystem& f = s.fs();
    REQUIRE(f.create_folder("media").ok());
    REQUIRE(f.create_folder("media").ok()); // existing real folder is fine
    REQUIRE(f.write_atomic("media/a.txt", "first").ok());
    REQUIRE(f.write_atomic("media/a.txt", "second, longer").ok());
    std::string text;
    REQUIRE(f.read_file("media/a.txt", 1024, text).ok());
    CHECK(text == "second, longer");
    CHECK(f.read_file("media/a.txt", 5, text).error == FsError::too_large);
    CHECK(f.read_file("media/missing.txt", 1024, text).error == FsError::not_found);
    CHECK(f.read_file("missing/a.txt", 1024, text).error == FsError::not_found);

    DirEntry e;
    REQUIRE(f.stat("media/a.txt", e).ok());
    CHECK(e.kind == EntryKind::file);
    CHECK(e.size == 14);
    CHECK(e.link_count == 1);
    REQUIRE(f.stat("media", e).ok());
    CHECK(e.kind == EntryKind::folder);

    CHECK(f.create_exclusive("media/b.txt", "x").ok());
    CHECK(f.create_exclusive("media/b.txt", "y").error == FsError::exists);
    CHECK(f.rename("media/b.txt", "media/a.txt", false).error == FsError::exists);
    REQUIRE(f.rename("media/b.txt", "media/c.txt", false).ok());
    REQUIRE(f.rename("media/c.txt", "media/a.txt", true).ok());
    REQUIRE(f.read_file("media/a.txt", 1024, text).ok());
    CHECK(text == "x");

    std::vector<DirEntry> list;
    REQUIRE(f.list("media", list).ok());
    REQUIRE(list.size() == 1);
    CHECK(list[0].name == "a.txt");
    REQUIRE(f.list("", list).ok());
    REQUIRE(list.size() == 1);
    CHECK(list[0].name == "media");
    CHECK(list[0].kind == EntryKind::folder);

    CHECK(f.write_atomic("media", "x").error == FsError::not_a_file);
    CHECK(f.remove_file("media").error == FsError::not_a_file);
    REQUIRE(f.remove_file("media/a.txt").ok());
    CHECK(f.remove_file("media/a.txt").error == FsError::not_found);
    CHECK(temps_in(s.bundle() / "media") == 0);

    // Non-ASCII names go through UTF-16 (Windows) or bytes (POSIX), never a code page.
    REQUIRE(f.write_atomic("\xC3\xA9t\xC3\xA9 \xE2\x99\xAB.txt", "unicode").ok());
    REQUIRE(f.read_file("\xC3\xA9t\xC3\xA9 \xE2\x99\xAB.txt", 64, text).ok());
    CHECK(text == "unicode");
    s.check_outside_unchanged();
}

TEST_CASE("AtomicFile replaces large files completely and leaves no temporary files", "[platform][fs]") {
    Sandbox s;
    IBundleFileSystem& f = s.fs();
    std::string big(3 << 20, 'a');
    for (int round = 0; round < 5; ++round) {
        big[static_cast<std::size_t>(round)] = static_cast<char>('0' + round);
        REQUIRE(f.write_atomic("doc.json", big).ok());
        std::string back;
        REQUIRE(f.read_file("doc.json", big.size(), back).ok());
        REQUIRE(back == big);
    }
    REQUIRE(f.write_atomic("doc.json", "").ok()); // empty content is valid
    std::string back = "x";
    REQUIRE(f.read_file("doc.json", 10, back).ok());
    CHECK(back.empty());
    CHECK(temps_in(s.bundle()) == 0);
}

TEST_CASE("path traversal never reaches outside the project folder", "[platform][fs][matrix]") {
    Sandbox s;
    IBundleFileSystem& f = s.fs();
    REQUIRE(f.create_folder("media").ok());
    const std::vector<std::string> paths = {
        "../outside/secret.txt", "media/../../outside/secret.txt", "..", "../outside",
        "/etc/passwd", "\\\\?\\C:\\Windows\\win.ini", "C:/Windows/win.ini", "C:secret.txt",
        "media\\..\\..\\outside\\secret.txt", "media/secret.txt:stream", "media/CON", "media/nul.txt",
        "media/./../x", "media//x", "media/x.", "media/x ", "media/PROGRA~1",
        std::string("media/a\0b", 9), "media/\xC0\xAE\xC0\xAE/outside"};
    for (const std::string& p : paths) {
        INFO(p);
        std::string text;
        DirEntry e;
        std::vector<DirEntry> list;
        CHECK(f.read_file(p, 1 << 20, text).error == FsError::invalid_path);
        CHECK(f.write_atomic(p, "x").error == FsError::invalid_path);
        CHECK(f.create_exclusive(p, "x").error == FsError::invalid_path);
        CHECK(f.create_folder(p).error == FsError::invalid_path);
        CHECK(f.stat(p, e).error == FsError::invalid_path);
        CHECK(f.remove_file(p).error == FsError::invalid_path);
        CHECK(f.rename(p, "media/y", true).error == FsError::invalid_path);
        CHECK(f.rename("media/y", p, true).error == FsError::invalid_path);
        CHECK(f.list(p, list).error == FsError::invalid_path);
    }
    s.check_outside_unchanged();
    CHECK(Sandbox::contents(s.bundle()).empty());
}

TEST_CASE("folder links (junctions, symbolic links) are refused in every position", "[platform][fs][matrix]") {
    for (const LinkKind kind : {LinkKind::junction, LinkKind::dir_symlink}) {
        Sandbox s;
        IBundleFileSystem& f = s.fs();
        REQUIRE(f.create_folder("state").ok());
        if (!s.link(kind, "media", s.outside()) || !s.link(kind, "state/deep", s.outside())) {
            continue;
        }
        INFO((kind == LinkKind::junction ? "junction" : "directory symbolic link"));
        REQUIRE(f.write_atomic("a.txt", "inside").ok());
        for (const std::string base : {"media", "state/deep"}) {
            INFO(base);
            std::string text;
            DirEntry e;
            std::vector<DirEntry> list;
            CHECK(f.read_file(base + "/secret.txt", 1024, text).error == FsError::link);
            CHECK(f.write_atomic(base + "/secret.txt", "overwritten").error == FsError::link);
            CHECK(f.write_atomic(base + "/new.txt", "planted").error == FsError::link);
            CHECK(f.create_exclusive(base + "/new.txt", "planted").error == FsError::link);
            CHECK(f.create_folder(base + "/sub").error == FsError::link);
            CHECK(f.create_folder(base).error == FsError::link);
            CHECK(f.list(base, list).error == FsError::link);
            CHECK(f.stat(base + "/secret.txt", e).error == FsError::link);
            CHECK(f.remove_file(base + "/secret.txt").error == FsError::link);
            CHECK(f.rename(base + "/secret.txt", "stolen.txt", false).error == FsError::link);
            CHECK(f.rename("a.txt", base + "/a.txt", false).error == FsError::link);
            REQUIRE(f.stat(base, e).ok());
            CHECK(e.kind == EntryKind::link);
        }
        std::vector<DirEntry> root;
        REQUIRE(f.list("", root).ok());
        bool saw_link = false;
        for (const DirEntry& e : root) {
            saw_link = saw_link || (e.name == "media" && e.kind == EntryKind::link);
        }
        CHECK(saw_link);
        // The bundle layer refuses to use such a folder: create_layout() reports the link.
        CHECK(create_layout(f).error == FsError::link);
        // Removing the link removes the link itself, never what it points to.
        REQUIRE(f.remove_file("media").ok());
        CHECK_FALSE(fs::exists(s.bundle() / "media"));
        s.check_outside_unchanged();
    }
}

TEST_CASE("file symbolic links are refused", "[platform][fs][matrix]") {
    Sandbox s;
    IBundleFileSystem& f = s.fs();
    if (!s.link(LinkKind::file_symlink, "project.hdp.json", s.outside() / "secret.txt")) {
        SKIP("file symbolic links cannot be created here");
    }
    std::string text;
    CHECK(f.read_file("project.hdp.json", 1024, text).error == FsError::link);
    CHECK(f.write_atomic("project.hdp.json", "overwritten").error == FsError::link);
    CHECK(f.rename("project.hdp.json", "x.json", false).error == FsError::link);
    DirEntry e;
    REQUIRE(f.stat("project.hdp.json", e).ok());
    CHECK(e.kind == EntryKind::link);
    const OpenResult opened = open_project(f);
    CHECK(opened.status == OpenStatus::io_error);
    CHECK(opened.fs.error == FsError::link);
    s.check_outside_unchanged();
}

TEST_CASE("hard links are never written through", "[platform][fs][matrix]") {
    Sandbox s;
    IBundleFileSystem& f = s.fs();
    REQUIRE(create_layout(f).ok());
    // The document and a backup slot are hard links to files outside the bundle.
    hp::test::write_text(s.outside() / "victim.json", "outside data");
    hp::test::write_text(s.outside() / "victim2.json", "outside data 2");
    if (!s.link(LinkKind::hard_link, "project.hdp.json", s.outside() / "victim.json") ||
        !s.link(LinkKind::hard_link, "backups/project-000001.hdp.json", s.outside() / "victim2.json")) {
        SKIP("hard links cannot be created here");
    }
    const auto before = Sandbox::contents(s.outside());
    DirEntry e;
    REQUIRE(f.stat("project.hdp.json", e).ok());
    CHECK(e.link_count == 2);

    const Project p = hp::test::make_generation(1, 5000);
    SaveOptions options;
    options.keep_backups = 5;
    const SaveResult saved = save_project(f, p, options);
    REQUIRE(saved.ok());
    CHECK(Sandbox::contents(s.outside()) == before); // both outside files untouched
    REQUIRE(f.stat("project.hdp.json", e).ok());
    CHECK(e.link_count == 1); // the document is a new file now
    const OpenResult opened = open_project(f);
    REQUIRE(opened.status == OpenStatus::ok);
    CHECK(hp::test::generation_of(opened.load.project) == 1);
    // The backup that was a hard link was not reused: a new number was taken.
    CHECK(saved.backup == "backups/project-000002.hdp.json");
    CHECK(hp::test::read_text(s.bundle() / "backups" / "project-000002.hdp.json") == "outside data");
}

TEST_CASE("a project folder that is itself a link cannot be opened", "[platform][fs][matrix]") {
    const fs::path scratch = hp::test::make_scratch_folder("fsroot");
    fs::create_directory(scratch / "real");
    std::string why;
    for (const LinkKind kind : {LinkKind::junction, LinkKind::dir_symlink}) {
        const fs::path link = scratch / (kind == LinkKind::junction ? "junction" : "symlink");
        if (!hp::test::make_link(kind, link, scratch / "real", why)) {
            WARN("link not created, case skipped: " << why);
            continue;
        }
        FsStatus st;
        const auto opened = open_bundle_folder(link, BundleFolderOptions{}, st);
        CHECK_FALSE(opened);
        CHECK(st.error == FsError::link);
    }
    FsStatus st;
    CHECK_FALSE(open_bundle_folder(scratch / "missing", BundleFolderOptions{}, st));
    CHECK(st.error == FsError::not_found);
    hp::test::write_text(scratch / "file", "x");
    CHECK_FALSE(open_bundle_folder(scratch / "file", BundleFolderOptions{}, st));
    hp::test::remove_scratch_folder(scratch);
}

TEST_CASE("save, recovery and autosave work on the real file system", "[platform][fs]") {
    Sandbox s;
    IBundleFileSystem& f = s.fs();
    REQUIRE(create_layout(f).ok());
    const Project p = hp::test::make_project(3);
    std::string sha;
    REQUIRE(put_state(f, hp::test::file_state_bytes(3), sha).ok());
    REQUIRE(save_project(f, p).ok());
    REQUIRE(save_project(f, p).ok());
    // Leftovers of an interrupted save are cleaned up on open.
    hp::test::write_text(s.bundle() / temp_name_for("project.hdp.json", 0x0123456789abcdefull), "torn");
    hp::test::write_text(s.bundle() / "backups" / temp_name_for("project-000009.hdp.json", 7), "torn");
    // A lock left behind by a crashed session is taken over (renamed aside, then created).
    std::string holder;
    REQUIRE(acquire_lock(f, "crashed session", holder).ok());
    CHECK(acquire_lock(f, "platform test", holder).error == FsError::exists);
    CHECK(holder == "crashed session");
    std::string now;
    REQUIRE(take_over_lock(f, holder, "platform test", now).ok());
    REQUIRE(holds_lock(f, "platform test"));
    OpenOptions options;
    options.verify_state_hashes = true;
    options.lock_owner = "platform test";
    const OpenResult opened = open_project(f, options);
    REQUIRE(release_lock(f).ok());
    REQUIRE(opened.status == OpenStatus::ok);
    CHECK(opened.removed.size() == 2);
    CHECK(opened.missing_state.empty());
    CHECK(serialize_document(opened.load.project).text == serialize_document(p).text);
    CHECK(temps_in(s.bundle()) == 0);
    // The second save made a byte-identical backup of the first.
    CHECK(hp::test::read_text(s.bundle() / "backups" / "project-000001.hdp.json") ==
          hp::test::read_text(s.bundle() / "project.hdp.json"));
}

TEST_CASE("concurrent operations on one bundle object are safe", "[platform][fs]") {
    Sandbox s;
    IBundleFileSystem& f = s.fs();
    REQUIRE(f.create_folder("cache").ok());
    std::vector<std::thread> threads;
    std::vector<int> failures(4, 0);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 50; ++i) {
                const std::string name = "cache/t" + std::to_string(t) + ".bin";
                const std::string data(static_cast<std::size_t>(1000 + i), static_cast<char>('a' + t));
                std::string back;
                if (!f.write_atomic(name, data).ok() || !f.read_file(name, 1 << 20, back).ok() || back != data) {
                    ++failures[static_cast<std::size_t>(t)];
                }
                std::vector<DirEntry> list;
                if (!f.list("cache", list).ok()) {
                    ++failures[static_cast<std::size_t>(t)];
                }
            }
        });
    }
    for (std::thread& th : threads) {
        th.join();
    }
    for (const int n : failures) {
        CHECK(n == 0);
    }
}
