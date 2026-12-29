// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the scan cache: encoding, the total decoder, atomic save and fingerprints.

#include "hp/scan/cache.hpp"
#include "hp/scan/fingerprint.hpp"
#include "hp/scan/sha256.hpp"
#include "support/temp_dir.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

using namespace hp::scan;

namespace {

CacheEntry sample_entry(const std::string& path, EntryState state) {
    CacheEntry entry;
    entry.path = path;
    entry.fingerprint.size = 1234;
    entry.fingerprint.mtime = -5;
    for (std::size_t i = 0; i < entry.fingerprint.sha256.size(); ++i) {
        entry.fingerprint.sha256[i] = static_cast<std::uint8_t>(i * 7);
    }
    entry.state = state;
    if (state == EntryState::Ok) {
        PluginInfo info;
        info.descriptor.id = "org.example.a";
        info.descriptor.name = "A";
        info.descriptor.features = {"instrument"};
        info.layout.outputs = {2};
        info.flags = kInfoInstantiated;
        info.format_major = 1;
        entry.plugins.push_back(info);
    } else {
        entry.result = ProbeResult::LoadFailed;
        entry.os_error = 193;
        entry.exit_code = 0xC0000005u;
        entry.detail = "reason";
    }
    return entry;
}

ScanCache sample_cache() {
    ScanCache cache;
    cache.put(sample_entry("/plugins/a.clap", EntryState::Ok));
    cache.put(sample_entry("/plugins/b.clap", EntryState::Crashed));
    cache.put(sample_entry("/plugins/c.clap", EntryState::Hung));
    return cache;
}

} // namespace

TEST_CASE("the cache encodes and decodes losslessly", "[scan][cache]") {
    const ScanCache cache = sample_cache();
    std::vector<std::byte> data;
    REQUIRE(cache.encode(data));
    ScanCache copy;
    REQUIRE(copy.decode(data));
    CHECK(copy.entries() == cache.entries());

    // Encoding is deterministic.
    std::vector<std::byte> again;
    REQUIRE(copy.encode(again));
    CHECK(again == data);
}

TEST_CASE("a damaged cache is rejected as a whole", "[scan][cache]") {
    std::vector<std::byte> data;
    REQUIRE(sample_cache().encode(data));
    ScanCache cache;
    SECTION("every single-byte change is caught") {
        for (std::size_t i = 0; i < data.size(); ++i) {
            std::vector<std::byte> damaged = data;
            damaged[i] ^= std::byte{0x01};
            REQUIRE_FALSE(cache.decode(damaged));
            REQUIRE(cache.size() == 0);
        }
    }
    SECTION("every truncation is caught") {
        for (std::size_t length = 0; length < data.size(); ++length) {
            REQUIRE_FALSE(cache.decode(std::span<const std::byte>(data).first(length)));
        }
    }
    SECTION("appended bytes are caught") {
        data.push_back(std::byte{0});
        CHECK_FALSE(cache.decode(data));
    }
}

TEST_CASE("only the canonical encoding is accepted", "[scan][cache]") {
    // Two single-entry files give the bytes of each entry: everything between the 16-byte
    // header (magic, format version, count) and the 16-byte checksum.
    const auto encode_one = [](const CacheEntry& entry) {
        ScanCache one;
        one.put(entry);
        std::vector<std::byte> data;
        REQUIRE(one.encode(data));
        return data;
    };
    const std::vector<std::byte> a = encode_one(sample_entry("/plugins/a.clap", EntryState::Ok));
    const std::vector<std::byte> b = encode_one(sample_entry("/plugins/b.clap", EntryState::Hung));
    const auto file_of = [&](std::initializer_list<const std::vector<std::byte>*> entries) {
        std::vector<std::byte> body(a.begin(), a.begin() + 16);
        body[12] = static_cast<std::byte>(entries.size()); // count, little-endian u32
        for (const auto* e : entries) {
            body.insert(body.end(), e->begin() + 16, e->end() - 16);
        }
        const Digest digest = Sha256::of(body);
        for (std::size_t i = 0; i < 16; ++i) {
            body.push_back(static_cast<std::byte>(digest[i]));
        }
        return body;
    };
    ScanCache cache;
    REQUIRE(cache.decode(file_of({&a, &b})));
    CHECK(cache.size() == 2);
    CHECK_FALSE(cache.decode(file_of({&b, &a}))); // out of order
    CHECK_FALSE(cache.decode(file_of({&a, &a}))); // duplicate
    CHECK(cache.size() == 0);
}

TEST_CASE("the encoder refuses entries over the limits", "[scan][cache]") {
    ScanCache cache;
    CacheEntry entry = sample_entry("/plugins/a.clap", EntryState::Ok);
    entry.detail.assign(kMaxDetailBytes + 1, 'd');
    cache.put(entry);
    std::vector<std::byte> data;
    CHECK_FALSE(cache.encode(data));
    cache.clear();
    entry = sample_entry("/plugins/a.clap", EntryState::Ok);
    entry.plugins.front().descriptor.id.clear();
    cache.put(entry);
    CHECK_FALSE(cache.encode(data));
}

TEST_CASE("the cache is saved atomically and loaded back", "[scan][cache]") {
    const hp::test::TempDir dir("cache");
    const std::filesystem::path file = dir.path() / "scan.cache";
    ScanCache loaded;
    CHECK(loaded.load(file) == CacheLoadStatus::Missing);

    const ScanCache cache = sample_cache();
    REQUIRE(cache.save(file));
    REQUIRE(loaded.load(file) == CacheLoadStatus::Loaded);
    CHECK(loaded.entries() == cache.entries());

    // Saving again replaces the file and leaves no temporary files behind.
    ScanCache smaller;
    smaller.put(sample_entry("/plugins/z.clap", EntryState::Ok));
    REQUIRE(smaller.save(file));
    REQUIRE(loaded.load(file) == CacheLoadStatus::Loaded);
    CHECK(loaded.size() == 1);
    std::size_t files = 0;
    for (const auto& item : std::filesystem::directory_iterator(dir.path())) {
        (void)item;
        ++files;
    }
    CHECK(files == 1);

    // A foreign file is rejected and leaves the cache empty.
    dir.write("scan.cache", "not a cache");
    CHECK(loaded.load(file) == CacheLoadStatus::Rejected);
    CHECK(loaded.size() == 0);
    // A directory in its place is rejected too.
    std::filesystem::remove(file);
    std::filesystem::create_directory(file);
    CHECK(loaded.load(file) == CacheLoadStatus::Rejected);
}

TEST_CASE("fingerprints see content changes and ignore time stamps when asked to verify", "[scan][cache]") {
    const hp::test::TempDir dir("fingerprint");
    const std::filesystem::path file = dir.write("m.clap", "module content");
    const auto first = fingerprint_file(file);
    REQUIRE(first);
    CHECK(first->size == 14);
    CHECK(verify_fingerprint(file, *first));

    // Same content, new time stamp: the hash still verifies.
    std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) + std::chrono::hours(1));
    CHECK(verify_fingerprint(file, *first));
    const auto touched = fingerprint_file(file);
    REQUIRE(touched);
    CHECK(touched->sha256 == first->sha256);
    CHECK(touched->mtime != first->mtime);

    // Same size, different content: the hash does not verify.
    dir.write("m.clap", "module CONTENT");
    CHECK_FALSE(verify_fingerprint(file, *first));
    CHECK_FALSE(fingerprint_file(dir.path() / "missing.clap"));
    CHECK_FALSE(stat_file(dir.path()));
}

TEST_CASE("UTF-8 paths round-trip", "[scan][cache]") {
    const std::string text = "/plugins/\xE6\x97\xA5\xE6\x9C\xAC/caf\xC3\xA9.clap";
    CHECK(path_to_utf8(path_from_utf8(text)) == text);
}
