// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/peaks/peak_cache.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace hp::peaks {

std::string_view library_name() noexcept { return "hp_peaks"; }

namespace {

void combine(MinMax& into, const MinMax& from) noexcept {
    into.min = std::min(into.min, from.min);
    into.max = std::max(into.max, from.max);
}

} // namespace

PeakCache PeakCache::build(std::span<const float> samples, const PeakCacheOptions& options) {
    if (options.base_bucket < 1 || options.base_bucket > 65536) {
        throw std::invalid_argument("PeakCache: base_bucket must be 1..65536");
    }
    if (options.factor < 2 || options.factor > 64) {
        throw std::invalid_argument("PeakCache: factor must be 2..64");
    }
    if (options.max_levels < 1 || options.max_levels > 32) {
        throw std::invalid_argument("PeakCache: max_levels must be 1..32");
    }

    PeakCache cache;
    cache.frames_ = samples.size();
    cache.base_bucket_ = options.base_bucket;
    cache.factor_ = options.factor;
    if (samples.empty()) {
        return cache;
    }

    // Level 0 straight from the samples.
    const std::size_t base = options.base_bucket;
    std::vector<MinMax> level0((samples.size() + base - 1) / base);
    for (std::size_t b = 0; b < level0.size(); ++b) {
        const std::size_t begin = b * base;
        const std::size_t end = std::min(samples.size(), begin + base);
        bool any = false;
        MinMax mm{};
        for (std::size_t i = begin; i < end; ++i) {
            const float s = samples[i];
            if (std::isnan(s)) {
                continue;
            }
            if (!any) {
                mm = MinMax{s, s};
                any = true;
            } else {
                mm.min = std::min(mm.min, s);
                mm.max = std::max(mm.max, s);
            }
        }
        level0[b] = mm;
    }
    cache.levels_.push_back(std::move(level0));

    // Every further level combines `factor` pairs of the one below.
    while (cache.levels_.size() < options.max_levels && cache.levels_.back().size() > 1) {
        const std::vector<MinMax>& below = cache.levels_.back();
        const std::size_t f = options.factor;
        std::vector<MinMax> next((below.size() + f - 1) / f);
        for (std::size_t b = 0; b < next.size(); ++b) {
            const std::size_t begin = b * f;
            const std::size_t end = std::min(below.size(), begin + f);
            MinMax mm = below[begin];
            for (std::size_t i = begin + 1; i < end; ++i) {
                combine(mm, below[i]);
            }
            next[b] = mm;
        }
        cache.levels_.push_back(std::move(next));
    }
    return cache;
}

std::uint64_t PeakCache::bucket_frames(std::size_t level) const noexcept {
    if (level >= levels_.size()) {
        return 0;
    }
    std::uint64_t frames = base_bucket_;
    for (std::size_t i = 0; i < level; ++i) {
        frames *= factor_;
    }
    return frames;
}

std::span<const MinMax> PeakCache::level(std::size_t level) const noexcept {
    if (level >= levels_.size()) {
        return {};
    }
    return levels_[level];
}

std::size_t PeakCache::choose_level(double frames_per_column) const noexcept {
    std::size_t chosen = 0;
    for (std::size_t l = 1; l < levels_.size(); ++l) {
        if (static_cast<double>(bucket_frames(l)) <= frames_per_column) {
            chosen = l;
        } else {
            break;
        }
    }
    return chosen;
}

std::size_t PeakCache::query(double first_frame, double frames_per_column, std::span<MinMax> out) const noexcept {
    std::fill(out.begin(), out.end(), MinMax{});
    if (!std::isfinite(first_frame) || !std::isfinite(frames_per_column) || frames_per_column <= 0.0 ||
        levels_.empty()) {
        return 0;
    }
    const std::size_t lvl = choose_level(frames_per_column);
    const std::vector<MinMax>& pairs = levels_[lvl];
    const double bucket = static_cast<double>(bucket_frames(lvl));
    const double total = static_cast<double>(frames_);
    const double last_bucket = static_cast<double>(pairs.size());

    std::size_t covered = 0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        double a = first_frame + static_cast<double>(i) * frames_per_column;
        double b = a + frames_per_column;
        if (b <= 0.0 || a >= total) {
            continue;
        }
        a = std::max(a, 0.0);
        b = std::min(b, total);
        // Buckets overlapped by [a, b): floor(a / bucket) .. ceil(b / bucket) - 1.
        const double lo_d = std::floor(a / bucket);
        const double hi_d = std::min(std::ceil(b / bucket), last_bucket);
        if (!(hi_d > lo_d)) {
            continue;
        }
        const auto lo = static_cast<std::size_t>(lo_d);
        const auto hi = static_cast<std::size_t>(hi_d);
        MinMax mm = pairs[lo];
        for (std::size_t k = lo + 1; k < hi; ++k) {
            combine(mm, pairs[k]);
        }
        out[i] = mm;
        ++covered;
    }
    return covered;
}

std::size_t PeakCache::memory_bytes() const noexcept {
    std::size_t bytes = 0;
    for (const auto& l : levels_) {
        bytes += l.size() * sizeof(MinMax);
    }
    return bytes;
}

} // namespace hp::peaks
