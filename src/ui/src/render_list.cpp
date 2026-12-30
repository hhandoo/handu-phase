// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "render_list.hpp"

#include "timeline_model.hpp"

#include <algorithm>
#include <cmath>

namespace hp::ui {

namespace {

constexpr Rgba kBackground = 0x1B1D22FFu;
constexpr Rgba kLaneEven = 0x23262DFFu;
constexpr Rgba kLaneOdd = 0x262A32FFu;
constexpr Rgba kLaneLine = 0x15171BFFu;
constexpr Rgba kRuler = 0x2E323BFFu;
constexpr Rgba kTick = 0x8A90A0FFu;
constexpr Rgba kTickMinor = 0x555B68FFu;
constexpr Rgba kCentre = 0x3A3F4AFFu;
constexpr Rgba kPlayhead = 0xF2F2F2FFu;
constexpr Rgba kMeterBack = 0x121418FFu;
constexpr Rgba kMeterRms = 0x2F8F5BFFu;
constexpr Rgba kMeterPeak = 0x5FE08EFFu;
constexpr Rgba kMeterHot = 0xE0B040FFu;
constexpr Rgba kMeterClip = 0xE5484DFFu;

} // namespace

Rgba track_colour(std::size_t index) noexcept {
    static constexpr Rgba kPalette[] = {0x7FB8E8FFu, 0x8ED6A0FFu, 0xE8C878FFu, 0xE8968FFFu,
                                        0xBCA8E8FFu, 0x84DCD4FFu, 0xE8A8CCFFu, 0xC0CC84FFu};
    return kPalette[index % std::size(kPalette)];
}

void build_timeline(const TimelineModel& model, const TimelineView& view, RenderList& out) {
    out.clear();
    const float w = std::max(0.0f, view.width);
    const float h = std::max(0.0f, view.height);
    const float dpr = view.dpr > 0.0f ? view.dpr : 1.0f;
    const double fpp = view.frames_per_pixel > 0.0 ? view.frames_per_pixel : 1.0;
    out.rects.push_back(RlRect{0, 0, w, h, kBackground});
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }

    // Lanes.
    const float lanes_top = view.ruler_h;
    for (std::size_t i = 0; i < model.tracks.size(); ++i) {
        const float y = lanes_top + static_cast<float>(i) * view.lane_h - view.scroll_y;
        if (y + view.lane_h <= lanes_top || y >= h) {
            continue; // culled
        }
        out.rects.push_back(RlRect{0, y, w, view.lane_h, (i % 2) == 0 ? kLaneEven : kLaneOdd});
        out.rects.push_back(RlRect{0, y + view.lane_h - 1.0f, w, 1.0f, kLaneLine});
        const float mid = y + view.lane_h * 0.5f;
        out.rects.push_back(RlRect{0, mid, w, 1.0f / dpr, kCentre});

        const TimelineTrack& track = model.tracks[i];
        if (!track.peaks) {
            continue;
        }
        // One column per physical pixel.
        const auto count = static_cast<std::uint32_t>(std::ceil(w * dpr));
        RlColumns run;
        run.x0 = 0.0f;
        run.dx = 1.0f / dpr;
        run.y_mid = mid;
        run.half_h = view.lane_h * 0.5f - 3.0f;
        run.rgba = track_colour(i);
        run.first = static_cast<std::uint32_t>(out.minmax.size());
        run.count = count;
        out.minmax.resize(out.minmax.size() + count);
        const std::span<peaks::MinMax> dst(out.minmax.data() + run.first, count);
        track.peaks->query(view.first_frame, fpp / static_cast<double>(dpr), dst);
        out.columns.push_back(run);
    }

    // Ruler with a tick per second (minor ticks per beat when zoomed in), drawn over the lanes and
    // their waveforms so that a lane scrolled under it is hidden.
    out.overlay.push_back(RlRect{0, 0, w, view.ruler_h, kRuler});
    const double rate = model.sample_rate > 0.0 ? model.sample_rate : 48000.0;
    const double visible = static_cast<double>(w) * fpp;
    double step = rate;
    while (visible / step > 40.0) {
        step *= 2.0; // at most about 40 major ticks
    }
    const double first_tick = std::ceil(view.first_frame / step) * step;
    for (double f = first_tick; f < view.first_frame + visible; f += step) {
        const auto x = static_cast<float>((f - view.first_frame) / fpp);
        out.overlay.push_back(RlRect{x, 4.0f, 1.0f, view.ruler_h - 4.0f, kTick});
    }
    if (model.beat_frames > 0 && visible / model.beat_frames <= 160.0) {
        const double beat = model.beat_frames;
        const double first_beat = std::ceil(view.first_frame / beat) * beat;
        for (double f = first_beat; f < view.first_frame + visible; f += beat) {
            const auto x = static_cast<float>((f - view.first_frame) / fpp);
            out.overlay.push_back(RlRect{x, view.ruler_h - 6.0f, 1.0f, 6.0f, kTickMinor});
        }
    }

    // Playhead.
    const double px = (static_cast<double>(view.playhead) - view.first_frame) / fpp;
    if (px >= 0.0 && px < w) {
        out.overlay.push_back(RlRect{static_cast<float>(px), 0, std::max(1.0f, 1.5f / dpr), h, kPlayhead});
    }
}

float meter_position(float linear) noexcept {
    if (!(linear > 0.0f)) {
        return 0.0f;
    }
    const float db = 20.0f * std::log10(linear);
    return std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
}

void build_meters(std::span<const float> peak, std::span<const float> rms, const MeterView& view, RenderList& out) {
    out.clear();
    const float w = std::max(0.0f, view.width);
    const float h = std::max(0.0f, view.height);
    out.rects.push_back(RlRect{0, 0, w, h, kBackground});
    const std::size_t n = std::min(peak.size(), rms.size());
    for (std::size_t i = 0; i < n; ++i) {
        const float y = view.ruler_h + static_cast<float>(i) * view.lane_h - view.scroll_y;
        if (y + view.lane_h <= view.ruler_h || y >= h) {
            continue;
        }
        const float top = y + 3.0f;
        const float full = std::max(0.0f, view.lane_h - 6.0f);
        const float bar_w = std::max(1.0f, (w - 6.0f) * 0.5f);
        out.rects.push_back(RlRect{2.0f, top, w - 4.0f, full, kMeterBack});
        const float rh = full * meter_position(rms[i]);
        const float ph = full * meter_position(peak[i]);
        out.rects.push_back(RlRect{3.0f, top + full - rh, bar_w, rh, kMeterRms});
        const Rgba peak_colour = peak[i] >= 1.0f ? kMeterClip : (peak[i] >= 0.5f ? kMeterHot : kMeterPeak);
        out.rects.push_back(RlRect{3.0f + bar_w, top + full - ph, bar_w, ph, peak_colour});
    }
}

} // namespace hp::ui
