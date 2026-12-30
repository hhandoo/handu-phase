// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "dense_view.hpp"

#include "quick_items.hpp"
#include "timeline_model.hpp"

#include <QColor>
#include <QQuickItem>
#include <QQuickWindow>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace hp::ui {

DenseView::DenseView(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("denseView"));
    // The view is the main window's central widget, so it carries the name a dock title gave it
    // before; the window container below is named too, for when it has focus.
    setAccessibleName(tr("Timeline"));
    setAccessibleDescription(tr("Waveforms of every track with level meters"));
    window_ = new QQuickWindow;
    window_->setColor(QColor(0x1B, 0x1D, 0x22));
    recorder_.attach(window_);

    meters_ = new RenderListItem(window_->contentItem());
    meters_->setObjectName(QStringLiteral("meterItem"));
    timeline_ = new RenderListItem(window_->contentItem());
    timeline_->setObjectName(QStringLiteral("timelineItem"));

    meters_->setBuilder([this](RenderList& list, float w, float h, float) {
        MeterView mv;
        mv.width = w;
        mv.height = h;
        mv.ruler_h = view_.ruler_h;
        mv.lane_h = view_.lane_h;
        mv.scroll_y = view_.scroll_y;
        build_meters(peak_, rms_, mv, list);
    });
    timeline_->setBuilder([this](RenderList& list, float w, float h, float dpr) {
        view_.width = w;
        view_.height = h;
        view_.dpr = dpr;
        if (model_ != nullptr) {
            build_timeline(*model_, view_, list);
        } else {
            list.clear();
        }
    });

    container_ = QWidget::createWindowContainer(window_, this);
    container_->setObjectName(QStringLiteral("timelineSurface"));
    container_->setAccessibleName(tr("Timeline"));
    container_->setAccessibleDescription(tr("Waveforms of every track with level meters"));
    container_->setFocusPolicy(Qt::StrongFocus);
    container_->setMinimumSize(200, 120);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(container_);
    setFocusProxy(container_);

    connect(window_, &QWindow::widthChanged, this, [this] { relayout(); });
    connect(window_, &QWindow::heightChanged, this, [this] { relayout(); });
    relayout();
}

DenseView::~DenseView() {
    // Destroy the Quick window (and its items, whose builders refer to this object) first.
    delete container_;
    container_ = nullptr;
    window_ = nullptr;
}

void DenseView::relayout() {
    const auto w = static_cast<qreal>(window_->width());
    const auto h = static_cast<qreal>(window_->height());
    meters_->setPosition(QPointF(0, 0));
    meters_->setSize(QSizeF(kMeterWidth, h));
    timeline_->setPosition(QPointF(kMeterWidth, 0));
    timeline_->setSize(QSizeF(std::max<qreal>(0, w - kMeterWidth), h));
    meters_->invalidate();
    timeline_->invalidate();
}

void DenseView::refreshTimeline() { timeline_->invalidate(); }

void DenseView::setModel(const TimelineModel* model) {
    model_ = model;
    peak_.assign(model != nullptr ? model->tracks.size() : 0, 0.0f);
    rms_.assign(peak_.size(), 0.0f);
    view_.first_frame = 0;
    view_.scroll_y = 0;
    if (model != nullptr && model->length_frames > 0) {
        // Show the first 20 seconds (or the whole timeline if shorter) across about 1000 px.
        const double shown = std::min(static_cast<double>(model->length_frames), 20.0 * model->sample_rate);
        view_.frames_per_pixel = std::max(1.0, shown / 1000.0);
    }
    container_->setAccessibleDescription(
        tr("Waveforms of %n track(s) with level meters", nullptr, model != nullptr ? static_cast<int>(model->tracks.size()) : 0));
    refreshTimeline();
    meters_->invalidate();
}

void DenseView::setPlayhead(std::int64_t frame) {
    if (frame == view_.playhead) {
        return;
    }
    view_.playhead = frame;
    refreshTimeline();
}

void DenseView::setFirstFrame(double frame) {
    view_.first_frame = std::isfinite(frame) ? std::max(0.0, frame) : 0.0;
    refreshTimeline();
}

void DenseView::setFramesPerPixel(double fpp) {
    view_.frames_per_pixel = std::isfinite(fpp) ? std::clamp(fpp, 0.05, 1.0e7) : 512.0;
    refreshTimeline();
}

void DenseView::scrollByPixels(double pixels) { setFirstFrame(view_.first_frame + pixels * view_.frames_per_pixel); }

void DenseView::zoomBy(double factor, double anchor) {
    if (!(factor > 0.0) || !std::isfinite(factor)) {
        return;
    }
    const double anchor_frame = view_.first_frame + anchor * view_.frames_per_pixel;
    const double fpp = std::clamp(view_.frames_per_pixel * factor, 0.05, 1.0e7);
    view_.frames_per_pixel = fpp;
    setFirstFrame(anchor_frame - anchor * fpp);
}

void DenseView::scrollVertically(float pixels) {
    const float content = model_ != nullptr ? static_cast<float>(model_->tracks.size()) * view_.lane_h : 0.0f;
    const float visible = std::max(0.0f, static_cast<float>(window_->height()) - view_.ruler_h);
    view_.scroll_y = std::clamp(view_.scroll_y + pixels, 0.0f, std::max(0.0f, content - visible));
    refreshTimeline();
    meters_->invalidate();
}

void DenseView::setLevels(const std::vector<float>& peak, const std::vector<float>& rms) {
    peak_ = peak;
    rms_ = rms;
    meters_->invalidate();
}

} // namespace hp::ui
