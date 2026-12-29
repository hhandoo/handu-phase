// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp_peaks: the multi-resolution peak cache behind the timeline waveform view.

#include "hp/peaks/peak_cache.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

using hp::peaks::MinMax;
using hp::peaks::PeakCache;
using hp::peaks::PeakCacheOptions;

namespace {

// Deterministic test signal: a sawtooth plus a few isolated spikes.
std::vector<float> make_signal(std::size_t frames) {
    std::vector<float> s(frames);
    std::uint32_t state = 12345u;
    for (std::size_t i = 0; i < frames; ++i) {
        state = state * 1664525u + 1013904223u;
        const float noise = static_cast<float>(state >> 8) / static_cast<float>(1u << 24) - 0.5f;
        s[i] = 0.3f * noise;
    }
    if (frames > 1000) {
        s[777] = 0.99f;
        s[frames - 3] = -0.95f;
    }
    return s;
}

// The exact min/max of samples [a, b) clipped to the signal.
MinMax exact(const std::vector<float>& s, double a, double b) {
    const auto lo = static_cast<std::size_t>(std::max(0.0, std::floor(a)));
    const auto hi = static_cast<std::size_t>(std::min(static_cast<double>(s.size()), std::ceil(b)));
    MinMax mm{s[lo], s[lo]};
    for (std::size_t i = lo; i < hi; ++i) {
        mm.min = std::min(mm.min, s[i]);
        mm.max = std::max(mm.max, s[i]);
    }
    return mm;
}

} // namespace

TEST_CASE("peak cache levels shrink by the factor until one pair is left", "[peaks]") {
    const std::vector<float> s = make_signal(100000);
    const PeakCache cache = PeakCache::build(s, PeakCacheOptions{32, 4, 16});
    CHECK(cache.frames() == 100000);
    REQUIRE(cache.level_count() >= 2);
    CHECK(cache.level(0).size() == (100000 + 31) / 32);
    for (std::size_t l = 1; l < cache.level_count(); ++l) {
        CHECK(cache.level(l).size() == (cache.level(l - 1).size() + 3) / 4);
        CHECK(cache.bucket_frames(l) == cache.bucket_frames(l - 1) * 4);
    }
    CHECK(cache.level(cache.level_count() - 1).size() == 1);
    // The top pair holds the global extremes.
    const MinMax top = cache.level(cache.level_count() - 1)[0];
    CHECK(top.max == 0.99f);
    CHECK(top.min == -0.95f);
    CHECK(cache.bucket_frames(cache.level_count()) == 0);
    CHECK(cache.level(cache.level_count()).empty());
    CHECK(cache.memory_bytes() > 0);
}

TEST_CASE("peak cache honours max_levels", "[peaks]") {
    const std::vector<float> s = make_signal(100000);
    const PeakCache cache = PeakCache::build(s, PeakCacheOptions{16, 2, 3});
    CHECK(cache.level_count() == 3);
}

TEST_CASE("peak cache rejects options out of range", "[peaks]") {
    const std::vector<float> s(10, 0.0f);
    CHECK_THROWS_AS(PeakCache::build(s, PeakCacheOptions{0, 4, 4}), std::invalid_argument);
    CHECK_THROWS_AS(PeakCache::build(s, PeakCacheOptions{70000, 4, 4}), std::invalid_argument);
    CHECK_THROWS_AS(PeakCache::build(s, PeakCacheOptions{32, 1, 4}), std::invalid_argument);
    CHECK_THROWS_AS(PeakCache::build(s, PeakCacheOptions{32, 65, 4}), std::invalid_argument);
    CHECK_THROWS_AS(PeakCache::build(s, PeakCacheOptions{32, 4, 0}), std::invalid_argument);
    CHECK_THROWS_AS(PeakCache::build(s, PeakCacheOptions{32, 4, 33}), std::invalid_argument);
}

TEST_CASE("an empty cache answers every query with silence", "[peaks]") {
    const PeakCache cache = PeakCache::build(std::vector<float>{});
    CHECK(cache.frames() == 0);
    CHECK(cache.level_count() == 0);
    std::vector<MinMax> out(8, MinMax{1.0f, 1.0f});
    CHECK(cache.query(0.0, 10.0, out) == 0);
    for (const MinMax& mm : out) {
        CHECK(mm == MinMax{});
    }
    const PeakCache def;
    CHECK(def.query(0.0, 1.0, out) == 0);
}

TEST_CASE("choose_level picks the coarsest bucket no wider than a column", "[peaks]") {
    const std::vector<float> s = make_signal(1 << 20);
    const PeakCache cache = PeakCache::build(s, PeakCacheOptions{32, 4, 16});
    CHECK(cache.choose_level(1.0) == 0);
    CHECK(cache.choose_level(31.0) == 0);
    CHECK(cache.choose_level(127.9) == 0);
    CHECK(cache.choose_level(128.0) == 1);
    CHECK(cache.choose_level(600.0) == 2);
    CHECK(cache.choose_level(1e18) == cache.level_count() - 1);
}

TEST_CASE("every column contains the exact extremes of its frames at any zoom", "[peaks]") {
    const std::vector<float> s = make_signal(250000);
    const PeakCache cache = PeakCache::build(s, PeakCacheOptions{32, 4, 16});
    for (const double fpc : {1.0, 7.5, 32.0, 100.0, 1000.0, 4096.0, 33333.3}) {
        for (const double first : {0.0, 13.0, 1234.5, 100000.0}) {
            std::vector<MinMax> out(64);
            const std::size_t covered = cache.query(first, fpc, out);
            CHECK(covered > 0);
            for (std::size_t i = 0; i < out.size(); ++i) {
                const double a = first + static_cast<double>(i) * fpc;
                const double b = a + fpc;
                if (a >= static_cast<double>(s.size())) {
                    CHECK(out[i] == MinMax{});
                    continue;
                }
                const MinMax want = exact(s, a, b);
                INFO("fpc " << fpc << " first " << first << " column " << i);
                CHECK(out[i].min <= want.min);
                CHECK(out[i].max >= want.max);
                // Never wider than the buckets touching the column (one bucket each side).
                const double reach = static_cast<double>(cache.bucket_frames(cache.choose_level(fpc)));
                const MinMax bound = exact(s, std::max(0.0, a - reach), b + reach);
                CHECK(out[i].min >= bound.min);
                CHECK(out[i].max <= bound.max);
            }
        }
    }
}

TEST_CASE("an isolated spike stays visible when zoomed out", "[peaks]") {
    const std::vector<float> s = make_signal(250000);
    const PeakCache cache = PeakCache::build(s);
    std::vector<MinMax> out(10);
    cache.query(0.0, 25000.0, out);
    CHECK(out[0].max == 0.99f);
    CHECK(out[9].min == -0.95f);
}

TEST_CASE("columns outside the signal are silent and not counted", "[peaks]") {
    const std::vector<float> s(1000, 0.5f);
    const PeakCache cache = PeakCache::build(s, PeakCacheOptions{10, 2, 8});
    std::vector<MinMax> out(10);
    // Columns of 100 frames from -300: three before the start, seven inside.
    CHECK(cache.query(-300.0, 100.0, out) == 7);
    CHECK(out[0] == MinMax{});
    CHECK(out[2] == MinMax{});
    CHECK(out[3] == MinMax{0.5f, 0.5f});
    CHECK(out[9] == MinMax{0.5f, 0.5f});
    // Past the end.
    CHECK(cache.query(950.0, 100.0, out) == 1);
    CHECK(out[0] == MinMax{0.5f, 0.5f});
    CHECK(out[1] == MinMax{});
}

TEST_CASE("invalid query arguments give silence", "[peaks]") {
    const std::vector<float> s(1000, 0.25f);
    const PeakCache cache = PeakCache::build(s);
    std::vector<MinMax> out(4, MinMax{1.0f, 1.0f});
    CHECK(cache.query(0.0, 0.0, out) == 0);
    CHECK(cache.query(0.0, -1.0, out) == 0);
    CHECK(cache.query(std::numeric_limits<double>::quiet_NaN(), 10.0, out) == 0);
    CHECK(cache.query(0.0, std::numeric_limits<double>::infinity(), out) == 0);
    for (const MinMax& mm : out) {
        CHECK(mm == MinMax{});
    }
}

TEST_CASE("NaN samples are ignored", "[peaks]") {
    std::vector<float> s(64, std::numeric_limits<float>::quiet_NaN());
    s[40] = 0.5f;
    const PeakCache cache = PeakCache::build(s, PeakCacheOptions{32, 2, 4});
    REQUIRE(cache.level(0).size() == 2);
    CHECK(cache.level(0)[0] == MinMax{});
    CHECK(cache.level(0)[1] == MinMax{0.5f, 0.5f});
}
