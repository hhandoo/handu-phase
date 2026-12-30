// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Checks every file of the seed corpora (tests/fuzz/corpus) against the result its name states.
// The same files seed the fuzz targets.

#include "hp/project/bundle_path.hpp"
#include "hp/project/document.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>

#ifndef HP_CORPUS_DIR
#error "HP_CORPUS_DIR must name tests/fuzz/corpus"
#endif

using namespace hp::project;
namespace fs = std::filesystem;

namespace {

std::string read_bytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::string data;
    if (in.seekg(0, std::ios::end)) {
        const auto size = static_cast<std::streamoff>(in.tellg());
        if (size > 0) {
            data.resize(static_cast<std::size_t>(size));
            in.seekg(0, std::ios::beg);
            in.read(data.data(), static_cast<std::streamsize>(size));
            data.resize(static_cast<std::size_t>(in.gcount()));
        }
    }
    return data;
}

std::string expectation(const fs::path& p) {
    const std::string stem = p.stem().string();
    const std::size_t sep = stem.find("--");
    return sep == std::string::npos ? std::string() : stem.substr(0, sep);
}

} // namespace

TEST_CASE("every document in the corpus gives the result its name states", "[project][corpus]") {
    const fs::path dir = fs::path(HP_CORPUS_DIR) / "document";
    REQUIRE(fs::is_directory(dir));
    std::size_t checked = 0;
    std::size_t valid = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() != ".json") {
            continue;
        }
        const std::string expected = expectation(entry.path());
        REQUIRE_FALSE(expected.empty());
        const std::string text = read_bytes(entry.path());
        const LoadResult r = load_document(text);
        std::string actual;
        if (r.ok()) {
            actual = "valid";
        } else if (r.error == LoadError::decode) {
            actual = "decode." + std::string(decode_error_name(r.decode_error));
        } else {
            actual = std::string(load_error_name(r.error));
        }
        INFO(entry.path().filename().string() << ": " << r.message << " at " << r.path);
        CHECK(actual == expected);
        if (r.ok() && r.read_only) {
            // Opened read-only (newer schema): never written by this build.
            CHECK_FALSE(serialize_document(r.project).ok());
            ++valid;
        } else if (r.ok()) {
            // Valid documents are stable after one canonical rewrite.
            const SerializeResult once = serialize_document(r.project);
            REQUIRE(once.ok());
            const LoadResult again = load_document(once.text);
            REQUIRE(again.ok());
            CHECK(serialize_document(again.project).text == once.text);
            ++valid;
        }
        ++checked;
    }
    CHECK(checked >= 40);
    CHECK(valid >= 3);
}

TEST_CASE("every path in the corpus gives the result its name states", "[project][corpus]") {
    const fs::path dir = fs::path(HP_CORPUS_DIR) / "bundle_path";
    REQUIRE(fs::is_directory(dir));
    std::size_t checked = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        const std::string expected = expectation(entry.path());
        const std::string path = read_bytes(entry.path());
        const PathError e = validate_bundle_path(path);
        const std::string actual = e == PathError::none ? "valid" : std::string(path_error_name(e));
        INFO(entry.path().filename().string());
        CHECK(actual == expected);
        ++checked;
    }
    CHECK(checked >= 20);
}
