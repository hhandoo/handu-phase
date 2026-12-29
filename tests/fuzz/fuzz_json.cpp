// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Fuzz target: the bounded JSON decoder, with small limits so that every limit is reachable.
// Accepted input must stay within the limits and its canonical text must decode to the same
// tree.

#include "hp/project/json.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {

std::uint32_t depth_of(const hp::project::Json& j) {
    std::uint32_t d = 0;
    if (j.is_array() || j.is_object()) {
        for (const auto& child : j) {
            const std::uint32_t c = depth_of(child);
            d = c > d ? c : d;
        }
        return d + 1;
    }
    return 0;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace hp::project;
    DecodeLimits limits;
    limits.max_document_bytes = 1 << 16;
    limits.max_depth = 16;
    limits.max_string_bytes = 256;
    limits.max_array_elements = 64;
    limits.max_object_members = 32;
    limits.max_values = 2048;
    limits.max_memory_bytes = 1 << 20;
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const DecodeResult r = decode_json(text, limits);
    if (!r.ok()) {
        if (r.offset > size) {
            std::fprintf(stderr, "error offset beyond the input\n");
            std::abort();
        }
        return 0;
    }
    if (depth_of(r.value) > limits.max_depth) {
        std::fprintf(stderr, "depth limit not enforced\n");
        std::abort();
    }
    const std::string canonical = canonical_text(r.value);
    DecodeLimits roomy = limits;
    roomy.max_document_bytes = canonical.size() + 1;
    const DecodeResult again = decode_json(canonical, roomy);
    if (!again.ok() || again.value != r.value || canonical_text(again.value) != canonical) {
        std::fprintf(stderr, "canonical text does not round-trip\n");
        std::abort();
    }
    return 0;
}
