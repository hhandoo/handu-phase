// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The --measure mode: scrolls and zooms the dense view programmatically (method calls on the
// view, no operating-system input) for a fixed time, then writes frame-time statistics and the
// cold-start time as JSON and quits the application.

#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <cstdint>

class QTimer;

namespace hp::ui {

class MainWindow;

struct MeasureOptions {
    double seconds = 10.0;
    double warmup_seconds = 1.0;  ///< frames before this are not counted (except the first frame)
    QString out;                  ///< JSON file to write
    QString window_mode;          ///< description of the window size, for the report
    double main_uptime_ms = -1.0; ///< process uptime when main() started
    int no_frame_timeout_ms = 20000; ///< give up this long after the planned end if no frame came
};

class MeasureDriver final : public QObject {
    Q_OBJECT
public:
    MeasureDriver(MainWindow* window, MeasureOptions options, QObject* parent = nullptr);

    /// Connects to the frame recorder and starts the timers. The application exits with 0 after
    /// writing the report, 3 if the report cannot be written, 4 if no frame was ever presented.
    void start();

    /// The report as written (valid after the run).
    [[nodiscard]] const QJsonObject& report() const noexcept { return report_; }

private:
    void onFrame();
    void beginMeasuring();
    void finish();

    MainWindow* window_;
    MeasureOptions options_;
    bool measuring_ = false;
    bool finished_ = false;
    double phase_ = 0.0;
    std::uint64_t steps_ = 0;
    double base_fpp_ = 512.0;
    double first_frame_ms_ = -1.0;
    QJsonObject report_;
};

} // namespace hp::ui
