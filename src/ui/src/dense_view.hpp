// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The dense view of M2.5: the timeline (waveform peaks of every track) with a column of level
// meters, drawn on the Qt Quick scene graph and embedded in the Widgets shell through a window
// container. The view state (scroll, zoom, playhead) lives here; scrolling and zooming are plain
// method calls, so the measurement mode and the tests drive the view without any input
// injection.

#pragma once

#include "frame_recorder.hpp"
#include "render_list.hpp"

#include <QWidget>

#include <cstdint>
#include <vector>

class QQuickWindow;

namespace hp::ui {

struct TimelineModel;
class RenderListItem;

class DenseView final : public QWidget {
    Q_OBJECT
public:
    explicit DenseView(QWidget* parent = nullptr);
    ~DenseView() override;

    /// The model must outlive the view or be replaced before it is destroyed.
    void setModel(const TimelineModel* model);

    void setPlayhead(std::int64_t frame);
    /// Scrolls horizontally by `pixels` logical pixels (negative: left). Clamped at 0.
    void scrollByPixels(double pixels);
    /// Multiplies frames-per-pixel by `factor` (< 1 zooms in) around logical x `anchor`.
    void zoomBy(double factor, double anchor = 0.0);
    void scrollVertically(float pixels);
    void setFirstFrame(double frame);
    void setFramesPerPixel(double fpp);
    [[nodiscard]] double firstFrame() const noexcept { return view_.first_frame; }
    [[nodiscard]] double framesPerPixel() const noexcept { return view_.frames_per_pixel; }

    /// Latest linear levels per track (peak and RMS).
    void setLevels(const std::vector<float>& peak, const std::vector<float>& rms);

    [[nodiscard]] QQuickWindow* quickWindow() const noexcept { return window_; }
    [[nodiscard]] FrameRecorder& recorder() noexcept { return recorder_; }
    [[nodiscard]] RenderListItem* timelineItem() const noexcept { return timeline_; }
    [[nodiscard]] RenderListItem* meterItem() const noexcept { return meters_; }

    static constexpr float kMeterWidth = 16.0f;

private:
    void relayout();
    void refreshTimeline();

    QQuickWindow* window_ = nullptr;
    QWidget* container_ = nullptr;
    RenderListItem* timeline_ = nullptr;
    RenderListItem* meters_ = nullptr;
    const TimelineModel* model_ = nullptr;
    TimelineView view_;
    std::vector<float> peak_;
    std::vector<float> rms_;
    FrameRecorder recorder_;
};

} // namespace hp::ui
