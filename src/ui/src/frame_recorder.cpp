// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "frame_recorder.hpp"

#include "process_clock.hpp"

#include <QMetaObject>
#include <QQuickWindow>

namespace hp::ui {

FrameRecorder::FrameRecorder(QObject* parent) : QObject(parent) {
    clock_.start();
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

void FrameRecorder::startRecording(std::size_t capacity) {
    {
        const std::lock_guard lock(mutex_);
        capacity_ = capacity;
        dropped_ = 0;
        swaps_ns_.clear();
        render_ms_.clear();
        work_ms_.clear();
        swaps_ns_.reserve(capacity);
        render_ms_.reserve(capacity);
        work_ms_.reserve(capacity);
        animating_ns_ = -1;
        synced_ns_ = -1;
        render_start_ns_ = -1;
    }
    recording_.store(true, std::memory_order_relaxed);
}

void FrameRecorder::stopRecording() { recording_.store(false, std::memory_order_relaxed); }

std::uint64_t FrameRecorder::samplesDropped() const {
    const std::lock_guard lock(mutex_);
    return dropped_;
}

std::uint64_t FrameRecorder::framesPresented() const { return presented_.load(std::memory_order_relaxed); }

void FrameRecorder::pushSample(std::vector<double>& v, double value) {
    // mutex_ is held by the caller.
    if (v.size() < capacity_) {
        v.push_back(value); // within the reserved capacity: no reallocation
    } else {
        ++dropped_;
    }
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
    if (!recording()) {
        return;
    }
    const std::lock_guard lock(mutex_);
    animating_ns_ = clock_.nsecsElapsed();
}

void FrameRecorder::onAfterSynchronizing() {
    // Runs while the GUI thread waits for the synchronisation, so the frame started by the last
    // afterAnimating is the one being synchronised.
    if (!recording()) {
        return;
    }
    const std::lock_guard lock(mutex_);
    synced_ns_ = animating_ns_;
    animating_ns_ = -1;
}

void FrameRecorder::onBeforeRendering() {
    if (!recording()) {
        return;
    }
    const std::lock_guard lock(mutex_);
    render_start_ns_ = clock_.nsecsElapsed();
}

void FrameRecorder::onAfterRendering() {
    if (!recording()) {
        return;
    }
    const std::lock_guard lock(mutex_);
    if (render_start_ns_ >= 0) {
        const std::int64_t now = clock_.nsecsElapsed();
        pushSample(render_ms_, static_cast<double>(now - render_start_ns_) / 1.0e6);
        render_start_ns_ = -1;
        if (synced_ns_ >= 0) {
            pushSample(work_ms_, static_cast<double>(now - synced_ns_) / 1.0e6);
            synced_ns_ = -1;
        }
    }
}

void FrameRecorder::onFrameSwapped() {
    presented_.fetch_add(1, std::memory_order_relaxed);
    const bool first = !first_signalled_;
    if (first) {
        first_signalled_ = true;
        const double uptime = process_uptime_ms();
        const std::lock_guard lock(mutex_);
        first_frame_uptime_ms_ = uptime;
    }
    if (recording()) {
        const std::lock_guard lock(mutex_);
        if (swaps_ns_.size() < capacity_) {
            swaps_ns_.push_back(clock_.nsecsElapsed());
        } else {
            ++dropped_;
        }
    }
    if (first) {
        QMetaObject::invokeMethod(this, &FrameRecorder::firstFramePresented, Qt::QueuedConnection);
    }
    QMetaObject::invokeMethod(this, &FrameRecorder::framePresented, Qt::QueuedConnection);
}

} // namespace hp::ui
