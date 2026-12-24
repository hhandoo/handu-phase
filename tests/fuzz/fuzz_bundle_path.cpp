// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Fuzz target: bundle path validation. An accepted path must never be able to leave the
// bundle or name something else on another operating system.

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

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace hp::project;
    const std::string_view path(reinterpret_cast<const char*>(data), size);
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
