// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// libFuzzer entry point (built with HP_BUILD_FUZZERS=ON and a Clang-based compiler).
// "--write-seeds=<folder>" as the first argument writes the seed corpus there and exits.

#include "fuzz_targets.hpp"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv) {
    hp::fuzz::handle_seed_request(*argc, *argv, &hp::fuzz::seed_protocol);
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    hp::fuzz::scan_protocol(data, size);
    return 0;
}
