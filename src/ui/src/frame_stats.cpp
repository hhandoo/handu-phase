// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "frame_stats.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace hp::ui {

namespace {

double nearest_rank(const std::vector<double>& sorted, double percent) {
    if (sorted.empty()) {
        return 0.0;
    }
    const double rank = std::ceil(percent / 100.0 * static_cast<double>(sorted.size()));
    const std::size_t index = rank < 1.0 ? 0 : std::min(sorted.size() - 1, static_cast<std::size_t>(rank) - 1);
    return sorted[index];
}

} // namespace

FrameStats compute_frame_stats(std::vector<double> intervals_ms, double stall_threshold_ms) {
    std::erase_if(intervals_ms, [](double v) { return !std::isfinite(v) || v < 0.0; });
    std::sort(intervals_ms.begin(), intervals_ms.end());
    FrameStats s;
    s.stall_threshold_ms = stall_threshold_ms;
    s.intervals = intervals_ms.size();
    if (intervals_ms.empty()) {
        return s;
    }
    s.p50_ms = nearest_rank(intervals_ms, 50.0);
    s.p95_ms = nearest_rank(intervals_ms, 95.0);
    s.p99_ms = nearest_rank(intervals_ms, 99.0);
    s.max_ms = intervals_ms.back();
    s.mean_ms = std::accumulate(intervals_ms.begin(), intervals_ms.end(), 0.0) / static_cast<double>(intervals_ms.size());
    s.stalls = static_cast<std::size_t>(std::count_if(intervals_ms.begin(), intervals_ms.end(),
                                                      [&](double v) { return v > stall_threshold_ms; }));
    return s;
}

} // namespace hp::ui
