// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Built-in frame-time recorder for a QQuickWindow. For every frame it records
//   * the time stamp of the present (frameSwapped, render thread), giving frame-to-frame intervals;
//   * the render-thread time from beforeRendering to afterRendering;
//   * the frame's work time: from afterAnimating (GUI thread, start of the frame: animations,
//     polish, then synchronisation) to afterRendering of the same frame. It excludes the wait for
//     the display in the present call, so it says how long the frame took to make.

#pragma once

#include "frame_stats.hpp"

#include <QElapsedTimer>
#include <QObject>

#include <cstdint>
#include <mutex>
#include <vector>

class QQuickWindow;

namespace hp::ui {

class FrameRecorder final : public QObject {
    Q_OBJECT
public:
    explicit FrameRecorder(QObject* parent = nullptr);

    /// Starts recording the frames of `window` (GUI thread, once).
    void attach(QQuickWindow* window);

    /// Forgets every recorded frame (any thread).
    void reset();

    /// Frames presented since attach() (any thread).
    [[nodiscard]] std::uint64_t framesPresented() const;
    /// Intervals between consecutive presented frames since the last reset(), in milliseconds.
    [[nodiscard]] std::vector<double> intervalsMs() const;
    /// Render-thread time from beforeRendering to afterRendering of each frame since reset().
    [[nodiscard]] std::vector<double> renderMs() const;
    /// Work time of each frame since reset() (see above).
    [[nodiscard]] std::vector<double> workMs() const;
    [[nodiscard]] FrameStats stats(double stall_threshold_ms = 100.0) const;
    /// Milliseconds from process creation to the first presented frame (negative before it).
    [[nodiscard]] double firstFrameUptimeMs() const;

signals:
    /// Emitted once, on the GUI thread, after the first frame has been presented.
    void firstFramePresented();
    /// Emitted on the GUI thread after each presented frame (queued; may be coalesced by load).
    void framePresented();

private:
    void onAfterAnimating();
    void onAfterSynchronizing();
    void onBeforeRendering();
    void onAfterRendering();
    void onFrameSwapped();

    mutable std::mutex mutex_; // render thread versus GUI thread only; never the audio thread
    QElapsedTimer clock_;
    std::vector<std::int64_t> swaps_ns_;
    std::vector<double> render_ms_;
    std::vector<double> work_ms_;
    std::int64_t animating_ns_ = -1; // GUI thread: start of the frame being prepared
    std::int64_t synced_ns_ = -1;    // start of the frame that was synchronised last
    std::int64_t render_start_ns_ = -1;
    std::uint64_t presented_ = 0;
    bool first_signalled_ = false;
    double first_frame_uptime_ms_ = -1.0;
};

} // namespace hp::ui
