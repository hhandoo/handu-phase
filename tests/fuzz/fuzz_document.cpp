// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Fuzz target: project document loading. Any input must be either rejected with an error or
// loaded into a project that serialises, reloads and serialises again to the same bytes.

#include "hp/project/document.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace hp::project;
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    const LoadResult r = load_document(text);
    if (r.error == LoadError::internal) {
        std::fprintf(stderr, "internal error: %s\n", r.message.c_str());
        std::abort();
    }
    if (!r.ok()) {
        return 0;
    }
    const SerializeResult once = serialize_document(r.project);
    if (!once.ok()) {
        // Only documents opened read-only (newer schema) may carry content this build would
        // not write; everything else that loads must also save.
        if (!r.read_only) {
            std::fprintf(stderr, "loaded but cannot be saved: %s\n", once.issue ? once.issue->message.c_str() : "");
            std::abort();
        }
        return 0;
    }
    const LoadResult again = load_document(once.text);
    if (!again.ok()) {
        std::fprintf(stderr, "saved text does not load: %s at %s\n", again.message.c_str(), again.path.c_str());
        std::abort();
    }
    const SerializeResult twice = serialize_document(again.project);
    if (!twice.ok() || twice.text != once.text) {
        std::fprintf(stderr, "serialisation is not stable\n");
        std::abort();
    }
    return 0;
}
