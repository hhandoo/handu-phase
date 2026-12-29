// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_peaks: multi-resolution waveform peak cache.
//
// A waveform view draws one vertical column per pixel: the smallest and largest sample under that
// pixel. Reading every sample for every frame is too slow once a column covers thousands of
// samples, so the cache stores the (min, max) pairs of fixed-size buckets at several resolutions:
// level 0 has one pair per `base_bucket` frames, and every further level combines `factor` pairs
// of the level below. A query picks the coarsest level whose bucket is no wider than one column
// and combines the buckets each column overlaps. The result for a column always contains the true
// minimum and maximum of the frames it covers (it may be slightly wider at bucket edges, never
// narrower), so peaks are never hidden by zooming out.
//
// The cache is built once, off the real-time thread, from the decoded samples of one channel, and
// is immutable afterwards: any number of threads may query it at the same time. query() neither
// allocates nor throws.
//
// Core library: C++20 standard library only.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace hp::peaks {

/// Name of this library as used in build checks and diagnostics.
[[nodiscard]] std::string_view library_name() noexcept;

struct MinMax {
    float min = 0.0f;
    float max = 0.0f;

    friend bool operator==(const MinMax&, const MinMax&) = default;
};

struct PeakCacheOptions {
    std::uint32_t base_bucket = 32; ///< frames per pair at level 0, 1..65536
    std::uint32_t factor = 4;       ///< pairs of one level combined into one pair of the next, 2..64
    std::uint32_t max_levels = 16;  ///< upper bound on the number of levels, 1..32
};

class PeakCache {
public:
    /// An empty cache (no frames, no levels).
    PeakCache() = default;

    /// Not real-time. Builds every level from `samples` (one channel). Levels are added until a
    /// level has a single pair or `max_levels` is reached. NaN samples are ignored (a bucket of
    /// NaNs only is {0, 0}). Throws std::invalid_argument for options out of range and
    /// std::bad_alloc if memory runs out.
    [[nodiscard]] static PeakCache build(std::span<const float> samples, const PeakCacheOptions& options = {});

    [[nodiscard]] std::uint64_t frames() const noexcept { return frames_; }
    [[nodiscard]] std::size_t level_count() const noexcept { return levels_.size(); }
    /// Frames covered by one pair at `level` (0 for a level that does not exist).
    [[nodiscard]] std::uint64_t bucket_frames(std::size_t level) const noexcept;
    /// The pairs of one level (empty for a level that does not exist).
    [[nodiscard]] std::span<const MinMax> level(std::size_t level) const noexcept;
    /// Index of the coarsest level whose bucket is no wider than `frames_per_column` (level 0 when
    /// a column is narrower than one level-0 bucket).
    [[nodiscard]] std::size_t choose_level(double frames_per_column) const noexcept;

    /// Fills out[i] with the peaks of the frames [first + i * fpc, first + (i + 1) * fpc), where
    /// fpc is `frames_per_column` (> 0). Parts of columns outside [0, frames()) are ignored; a
    /// column that covers no frame at all is {0, 0}. Returns the number of columns
    /// that cover at least one frame. Real-time safe: no allocation, no exceptions. Returns 0 and
    /// writes silence for a non-finite or non-positive `frames_per_column`.
    std::size_t query(double first_frame, double frames_per_column, std::span<MinMax> out) const noexcept;

    /// Bytes held by the levels.
    [[nodiscard]] std::size_t memory_bytes() const noexcept;

private:
    std::uint64_t frames_ = 0;
    std::uint32_t base_bucket_ = 32;
    std::uint32_t factor_ = 4;
    std::vector<std::vector<MinMax>> levels_;
};

} // namespace hp::peaks
