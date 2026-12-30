// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Frame-time statistics for the built-in frame recorder. Qt-free.

#pragma once

#include <cstddef>
#include <vector>

namespace hp::ui {

struct FrameStats {
    std::size_t intervals = 0; ///< frame-to-frame intervals measured
    double p50_ms = 0, p95_ms = 0, p99_ms = 0, max_ms = 0, mean_ms = 0;
    std::size_t stalls = 0;    ///< intervals longer than the stall threshold
    double stall_threshold_ms = 100.0;
};

/// Percentiles use the nearest-rank method on the sorted intervals. Non-finite or negative
/// intervals are ignored.
[[nodiscard]] FrameStats compute_frame_stats(std::vector<double> intervals_ms, double stall_threshold_ms = 100.0);

} // namespace hp::ui
