// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Fuzz target: the latest-release response decoder of the update check (ADR 0012 item 8), with
// the production limits. The decoder must never crash, must report offsets inside the input,
// and an accepted response must carry a tag that formats back to a valid tag of the same version.

#include "hp/update/response.hpp"
#include "hp/update/version.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace hp::update;
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const ResponseResult r = parse_latest_release(text);
    if (r.offset > size) {
        std::fprintf(stderr, "error offset beyond the input\n");
        std::abort();
    }
    if (size > kMaxResponseBytes && r.error != ResponseError::too_large) {
        std::fprintf(stderr, "size limit not enforced\n");
        std::abort();
    }
    if (r.ok()) {
        const std::string tag = format_tag(r.version);
        const auto again = parse_tag(tag);
        if (!again || *again != r.version) {
            std::fprintf(stderr, "accepted version does not round-trip\n");
            std::abort();
        }
    }
    return 0;
}
