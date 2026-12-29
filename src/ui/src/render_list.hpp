// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Project-owned render-list interface of the dense views (ADR 0001).
//
// View code describes a frame as a flat list of primitives in logical pixels: filled rectangles
// and runs of waveform columns (one min/max column per physical pixel). Layout, culling and the
// choice of peak level happen here; a drawing back end only converts the list into its own
// geometry. Today that is the Qt Quick scene graph (quick_items.cpp); the fallbacks named in the
// decision record would consume the same list.
//
// Qt-free. Builders reuse the capacity of the list they fill, so a steady view does not allocate
// once its list has grown to size.

#pragma once

#include "hp/peaks/peak_cache.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace hp::ui {

struct TimelineModel;

/// 0xRRGGBBAA, straight (not premultiplied) alpha.
using Rgba = std::uint32_t;

struct RlRect {
    float x = 0, y = 0, w = 0, h = 0;
    Rgba rgba = 0;
};

/// `count` waveform columns starting at x0, dx apart. Column i spans from y_mid - max * half_h to
/// y_mid - min * half_h, with min and max from RenderList::minmax[first + i].
struct RlColumns {
    float x0 = 0, dx = 1, y_mid = 0, half_h = 0;
    Rgba rgba = 0;
    std::uint32_t first = 0, count = 0;
};

struct RenderList {
    std::vector<RlRect> rects;     ///< painter order, below the waveforms
    std::vector<RlColumns> columns;
    std::vector<peaks::MinMax> minmax;
    std::vector<RlRect> overlay;   ///< drawn above the waveforms (playhead)

    void clear() noexcept {
        rects.clear();
        columns.clear();
        minmax.clear();
        overlay.clear();
    }
    /// Vertices the scene-graph back end needs (6 per rectangle, 2 per column).
    [[nodiscard]] std::size_t vertex_count() const noexcept {
        return (rects.size() + overlay.size()) * 6 + minmax.size() * 2;
    }
};

struct TimelineView {
    float width = 800, height = 400; ///< logical pixels
    float dpr = 1.0f;                 ///< device pixels per logical pixel
    float ruler_h = 20;               ///< height of the time ruler
    float lane_h = 56;                ///< height of one track lane
    float scroll_y = 0;               ///< logical pixels scrolled down
    double first_frame = 0;           ///< timeline frame at the left edge
    double frames_per_pixel = 512;    ///< per logical pixel
    std::int64_t playhead = 0;        ///< timeline frame of the playhead
};

/// Track colour for a track index (stable palette).
[[nodiscard]] Rgba track_colour(std::size_t index) noexcept;

/// Builds the timeline: lane backgrounds, a ruler with second ticks, one waveform run per visible
/// lane from the track's peak cache, and the playhead. Lanes outside the view are culled.
void build_timeline(const TimelineModel& model, const TimelineView& view, RenderList& out);

struct MeterView {
    float width = 14, height = 400; ///< logical pixels of the meter column
    float ruler_h = 20, lane_h = 56, scroll_y = 0;
};

/// Builds one horizontal-lane meter per track (peak bar and RMS bar, from 0..1 linear levels on a
/// -60..0 dB scale) aligned with the timeline lanes.
void build_meters(std::span<const float> peak, std::span<const float> rms, const MeterView& view, RenderList& out);

/// Linear level to the 0..1 position on a -60..0 dB meter scale.
[[nodiscard]] float meter_position(float linear) noexcept;

} // namespace hp::ui
