// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Fuzz target: bundle path validation. An accepted path must never be able to leave the
// bundle or name something else on another operating system. External media paths are checked
// on the same input.

#include "hp/project/bundle_path.hpp"
#include "hp/project/encoding.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {

[[noreturn]] void fail(const char* why) {
    std::fprintf(stderr, "accepted a bad path: %s\n", why);
    std::abort();
}

/// An accepted external path is absolute, local and free of "." and ".." components.
void check_external(std::string_view path) {
    using namespace hp::project;
    if (validate_external_path(path) != PathError::none) {
        return;
    }
    const auto sep = [](char c) { return c == '/' || c == '\\'; };
    if (path.size() < 2 || (sep(path[0]) && sep(path[1]))) {
        fail("external: network or namespace prefix");
    }
    const bool drive = path.size() >= 3 && path[1] == ':' && sep(path[2]);
    if (!drive && path[0] != '/') {
        fail("external: not absolute");
    }
    std::size_t start = drive ? 3 : 1;
    while (start <= path.size()) {
        std::size_t end = start;
        while (end < path.size() && !sep(path[end])) {
            ++end;
        }
        const std::string_view part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == "..") {
            fail("external: component");
        }
        start = end + 1;
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace hp::project;
    const std::string_view path(reinterpret_cast<const char*>(data), size);
    check_external(path);
    if (validate_bundle_path(path) != PathError::none) {
        return 0;
    }
    if (path.empty() || path.front() == '/' || path.back() == '/') {
        fail("empty, absolute or trailing separator");
    }
    if (!is_valid_utf8(path)) {
        fail("invalid UTF-8");
    }
    for (const char c : path) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|') {
            fail("forbidden character");
        }
    }
    for (const std::string_view part : split_bundle_path(path)) {
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') {
            fail("component");
        }
        if (validate_bundle_name(part) != PathError::none) {
            fail("component is not a valid name");
        }
    }
    return 0;
}
