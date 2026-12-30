// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Child process for the kill test (kill_test.py). It saves the project in a loop on the real
// file system until the harness kills it, and afterwards checks that the bundle holds a
// complete document of the generation it expects.
//
//   hp_kill_child init   <folder> <bytes>        new bundle with generation 0
//   hp_kill_child write  <folder> <bytes> <gen>  take the bundle lock and save generations
//                                                gen, gen+1, ... forever; prints "ready",
//                                                then "committed N" after each
//   hp_kill_child verify <folder> <bytes>        take over the killed writer's lock, open
//                                                (with recovery) and print
//                                                "generation N <open status>"
//
// Exit codes: 0 success, 1 the bundle is corrupt or unexpected, 2 usage or setup error.

#include "hp/platform/bundle_fs.hpp"
#include "hp/project/autosave.hpp"
#include "hp/project/bundle.hpp"
#include "hp/test/project_fixtures.hpp"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

using namespace hp::project;

namespace {

bool parse_u64(std::string_view s, std::uint64_t& out) {
    const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    return ec == std::errc() && p == s.data() + s.size();
}

std::unique_ptr<IBundleFileSystem> open_folder(const char* folder, bool create) {
    FsStatus st;
    auto fs = hp::platform::open_bundle_folder(std::filesystem::path(folder), {create}, st);
    if (!fs) {
        std::fprintf(stderr, "cannot open the folder: %s %s\n", std::string(fs_error_name(st.error)).c_str(),
                     st.detail.c_str());
    }
    return fs;
}

int run_init(IBundleFileSystem& fs, std::uint64_t bytes) {
    if (!create_layout(fs).ok() || !save_project(fs, hp::test::make_generation(0, bytes)).ok()) {
        std::fprintf(stderr, "init failed\n");
        return 2;
    }
    std::puts("ok");
    return 0;
}

/// Lock owner texts. The writer holds the lock while it saves, as a session with the project
/// open does, so every kill leaves it behind for the verifier to take over.
constexpr std::string_view kWriterOwner = "hp_kill_child write";
constexpr std::string_view kVerifierOwner = "hp_kill_child verify";

int run_write(IBundleFileSystem& fs, std::uint64_t bytes, std::uint64_t first) {
    std::string holder;
    if (!acquire_lock(fs, kWriterOwner, holder).ok()) {
        std::fprintf(stderr, "lock held by %s\n", holder.c_str());
        return 2;
    }
    SaveOptions options;
    options.keep_backups = 3;
    std::puts("ready");
    std::fflush(stdout);
    for (std::uint64_t g = first;; ++g) {
        const Project p = hp::test::make_generation(g, bytes);
        // Every fourth generation also writes an autosave snapshot, so that kills land in
        // snapshot writing as well.
        if (g % 4 == 0) {
            std::string path;
            if (!write_snapshot(fs, p, 2, path).ok()) {
                std::fprintf(stderr, "snapshot failed at generation %llu\n", static_cast<unsigned long long>(g));
                return 1;
            }
        }
        const SaveResult r = save_project(fs, p, options);
        if (!r.ok()) {
            std::fprintf(stderr, "save failed at generation %llu: %s\n", static_cast<unsigned long long>(g),
                         std::string(fs_error_name(r.status.error)).c_str());
            return 1;
        }
        std::printf("committed %llu\n", static_cast<unsigned long long>(g));
        std::fflush(stdout);
    }
}

int run_verify(IBundleFileSystem& fs, std::uint64_t bytes) {
    // Recovery may only change the bundle while this session holds the lock. A killed writer
    // leaves its lock behind; the harness knows the writer is gone, so the lock is stale.
    std::string holder;
    FsStatus locked = acquire_lock(fs, kVerifierOwner, holder);
    if (locked.error == FsError::exists && holder == kWriterOwner) {
        locked = take_over_lock(fs, kWriterOwner, kVerifierOwner, holder);
    }
    if (!locked.ok()) {
        std::printf("corrupt lock held by %s\n", holder.c_str());
        return 1;
    }
    OpenOptions options;
    options.lock_owner = std::string(kVerifierOwner);
    const OpenResult r = open_project(fs, options);
    (void)release_lock(fs);
    if (!r.usable()) {
        std::printf("corrupt %s %s\n", std::string(open_status_name(r.status)).c_str(), r.load.message.c_str());
        return 1;
    }
    const std::int64_t g = hp::test::generation_of(r.load.project);
    if (g < 0) {
        std::puts("corrupt no-generation");
        return 1;
    }
    // The document must be exactly what the writer produced for that generation.
    std::string text;
    if (!fs.read_file(layout::document, 1u << 30, text).ok()) {
        std::puts("corrupt unreadable");
        return 1;
    }
    const SerializeResult expected = serialize_document(hp::test::make_generation(static_cast<std::uint64_t>(g), bytes));
    if (!expected.ok() || expected.text != text) {
        std::printf("corrupt mismatch %lld\n", static_cast<long long>(g));
        return 1;
    }
    // Snapshots left behind must be complete or be temporary files (removed on next write).
    std::vector<NumberedFile> snaps;
    if (list_numbered(fs, layout::snapshots, layout::snapshot_prefix, layout::snapshot_suffix, snaps).ok()) {
        for (const NumberedFile& s : snaps) {
            std::string snap;
            if (!fs.read_file(s.path, 1u << 30, snap).ok() || !load_document(snap).ok()) {
                std::printf("corrupt snapshot %s\n", s.path.c_str());
                return 1;
            }
        }
    }
    std::printf("generation %lld %s\n", static_cast<long long>(g), std::string(open_status_name(r.status)).c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: hp_kill_child init|write|verify <folder> <bytes> [generation]\n");
        return 2;
    }
    const std::string_view mode = argv[1];
    std::uint64_t bytes = 0;
    if (!parse_u64(argv[3], bytes)) {
        return 2;
    }
    auto fs = open_folder(argv[2], mode == "init");
    if (!fs) {
        return 2;
    }
    if (mode == "init") {
        return run_init(*fs, bytes);
    }
    if (mode == "write") {
        std::uint64_t first = 0;
        if (argc < 5 || !parse_u64(argv[4], first)) {
            return 2;
        }
        return run_write(*fs, bytes, first);
    }
    if (mode == "verify") {
        return run_verify(*fs, bytes);
    }
    return 2;
}
