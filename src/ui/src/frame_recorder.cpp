// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "frame_recorder.hpp"

#include "process_clock.hpp"

#include <QMetaObject>
#include <QQuickWindow>

namespace hp::ui {

FrameRecorder::FrameRecorder(QObject* parent) : QObject(parent) {
    clock_.start();
    swaps_ns_.reserve(1 << 16);
    render_ms_.reserve(1 << 16);
    work_ms_.reserve(1 << 16);
}

void FrameRecorder::attach(QQuickWindow* window) {
    // Direct connections: the slots run on the render thread at the moment of the event.
    connect(window, &QQuickWindow::afterAnimating, this, &FrameRecorder::onAfterAnimating, Qt::DirectConnection);
    connect(window, &QQuickWindow::afterSynchronizing, this, &FrameRecorder::onAfterSynchronizing,
            Qt::DirectConnection);
    connect(window, &QQuickWindow::beforeRendering, this, &FrameRecorder::onBeforeRendering, Qt::DirectConnection);
    connect(window, &QQuickWindow::afterRendering, this, &FrameRecorder::onAfterRendering, Qt::DirectConnection);
    connect(window, &QQuickWindow::frameSwapped, this, &FrameRecorder::onFrameSwapped, Qt::DirectConnection);
}

void FrameRecorder::reset() {
    const std::lock_guard lock(mutex_);
    swaps_ns_.clear();
    render_ms_.clear();
    work_ms_.clear();
}

std::uint64_t FrameRecorder::framesPresented() const {
    const std::lock_guard lock(mutex_);
    return presented_;
}

std::vector<double> FrameRecorder::intervalsMs() const {
    const std::lock_guard lock(mutex_);
    std::vector<double> out;
    if (swaps_ns_.size() > 1) {
        out.reserve(swaps_ns_.size() - 1);
        for (std::size_t i = 1; i < swaps_ns_.size(); ++i) {
            out.push_back(static_cast<double>(swaps_ns_[i] - swaps_ns_[i - 1]) / 1.0e6);
        }
    }
    return out;
}

std::vector<double> FrameRecorder::renderMs() const {
    const std::lock_guard lock(mutex_);
    return render_ms_;
}

std::vector<double> FrameRecorder::workMs() const {
    const std::lock_guard lock(mutex_);
    return work_ms_;
}

FrameStats FrameRecorder::stats(double stall_threshold_ms) const {
    return compute_frame_stats(intervalsMs(), stall_threshold_ms);
}

double FrameRecorder::firstFrameUptimeMs() const {
    const std::lock_guard lock(mutex_);
    return first_frame_uptime_ms_;
}

void FrameRecorder::onAfterAnimating() {
    const std::lock_guard lock(mutex_);
    animating_ns_ = clock_.nsecsElapsed();
}

void FrameRecorder::onAfterSynchronizing() {
    // Runs while the GUI thread waits for the synchronisation, so the frame started by the last
    // afterAnimating is the one being synchronised.
    const std::lock_guard lock(mutex_);
    synced_ns_ = animating_ns_;
    animating_ns_ = -1;
}

void FrameRecorder::onBeforeRendering() {
    const std::lock_guard lock(mutex_);
    render_start_ns_ = clock_.nsecsElapsed();
}

void FrameRecorder::onAfterRendering() {
    const std::lock_guard lock(mutex_);
    if (render_start_ns_ >= 0) {
        const std::int64_t now = clock_.nsecsElapsed();
        render_ms_.push_back(static_cast<double>(now - render_start_ns_) / 1.0e6);
        render_start_ns_ = -1;
        if (synced_ns_ >= 0) {
            work_ms_.push_back(static_cast<double>(now - synced_ns_) / 1.0e6);
            synced_ns_ = -1;
        }
    }
}

void FrameRecorder::onFrameSwapped() {
    bool first = false;
    {
        const std::lock_guard lock(mutex_);
        swaps_ns_.push_back(clock_.nsecsElapsed());
        ++presented_;
        if (!first_signalled_) {
            first_signalled_ = true;
            first_frame_uptime_ms_ = process_uptime_ms();
            first = true;
        }
    }
    if (first) {
        QMetaObject::invokeMethod(this, &FrameRecorder::firstFramePresented, Qt::QueuedConnection);
    }
    QMetaObject::invokeMethod(this, &FrameRecorder::framePresented, Qt::QueuedConnection);
}

} // namespace hp::ui
