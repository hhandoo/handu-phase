// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// A deterministic, seeded mutation run through the decoder fuzz targets, so that every build
// exercises them even without libFuzzer. A broken invariant aborts the test binary.

#include "fuzz_targets.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace {

using Corpus = std::vector<std::vector<std::uint8_t>>;

void collect(const std::uint8_t* data, std::size_t size, void* user) {
    static_cast<Corpus*>(user)->emplace_back(data, data + size);
}

std::vector<std::uint8_t> mutate(const std::vector<std::uint8_t>& seed, std::mt19937& engine) {
    // mt19937 yields 32-bit values in a type that is wider on some platforms.
    const auto random = [&engine] { return static_cast<std::uint32_t>(engine() & 0xFFFFFFFFu); };
    const auto below = [&random](std::size_t n) { return static_cast<std::size_t>(random()) % n; };
    std::vector<std::uint8_t> data = seed;
    const std::uint32_t edits = random() % 4u + 1u;
    for (std::uint32_t e = 0; e < edits; ++e) {
        const std::uint32_t kind = random() % 5u;
        if (data.empty() || kind == 0) {
            const std::size_t at = data.empty() ? 0 : below(data.size());
            data.insert(data.begin() + static_cast<std::ptrdiff_t>(at), static_cast<std::uint8_t>(random() & 0xFFu));
        } else if (kind == 1) {
            data[below(data.size())] ^= static_cast<std::uint8_t>(1u << (random() % 8u));
        } else if (kind == 2) {
            data[below(data.size())] = static_cast<std::uint8_t>(random() & 0xFFu);
        } else if (kind == 3) {
            data.resize(below(data.size()));
        } else {
            // Interesting values for length fields.
            constexpr std::uint8_t kValues[] = {0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF};
            data[below(data.size())] = kValues[below(sizeof kValues)];
        }
    }
    return data;
}

void run(void (*target)(const std::uint8_t*, std::size_t), const Corpus& seeds, std::uint32_t iterations) {
    std::mt19937 random(0x5eed1234u);
    for (const auto& seed : seeds) {
        target(seed.data(), seed.size());
    }
    for (std::uint32_t i = 0; i < iterations; ++i) {
        const std::vector<std::uint8_t> data = mutate(seeds[i % seeds.size()], random);
        target(data.data(), data.size());
    }
}

} // namespace

TEST_CASE("the scanner protocol decoder survives a seeded mutation run", "[scan][fuzz]") {
    Corpus seeds;
    hp::fuzz::seed_protocol(&collect, &seeds);
    REQUIRE(seeds.size() == 8);
    run(&hp::fuzz::scan_protocol, seeds, 20000);
}

TEST_CASE("the scan cache decoder survives a seeded mutation run", "[scan][fuzz]") {
    Corpus seeds;
    hp::fuzz::seed_cache(&collect, &seeds);
    REQUIRE(seeds.size() == 2);
    run(&hp::fuzz::scan_cache, seeds, 20000);
}
