// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "measure.hpp"

#include "dense_view.hpp"
#include "frame_stats.hpp"
#include "main_window.hpp"
#include "quick_items.hpp"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSaveFile>
#include <QScreen>
#include <QTimer>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace hp::ui {

namespace {

QJsonObject stats_json(const FrameStats& s) {
    QJsonObject o;
    o.insert(QStringLiteral("count"), static_cast<qint64>(s.intervals));
    o.insert(QStringLiteral("p50_ms"), s.p50_ms);
    o.insert(QStringLiteral("p95_ms"), s.p95_ms);
    o.insert(QStringLiteral("p99_ms"), s.p99_ms);
    o.insert(QStringLiteral("max_ms"), s.max_ms);
    o.insert(QStringLiteral("mean_ms"), s.mean_ms);
    return o;
}

QString graphics_api_name(QSGRendererInterface::GraphicsApi api) {
    switch (api) {
    case QSGRendererInterface::Software: return QStringLiteral("software");
    case QSGRendererInterface::OpenGL: return QStringLiteral("opengl");
    case QSGRendererInterface::Direct3D11: return QStringLiteral("direct3d11");
    case QSGRendererInterface::Direct3D12: return QStringLiteral("direct3d12");
    case QSGRendererInterface::Vulkan: return QStringLiteral("vulkan");
    case QSGRendererInterface::Metal: return QStringLiteral("metal");
    case QSGRendererInterface::Null: return QStringLiteral("null");
    default: return QStringLiteral("other");
    }
}

} // namespace

MeasureDriver::MeasureDriver(MainWindow* window, MeasureOptions options, QObject* parent)
    : QObject(parent), window_(window), options_(std::move(options)) {}

void MeasureDriver::start() {
    FrameRecorder& rec = window_->denseView()->recorder();
    // Step the view once per frame of the render loop, before the frame is synchronised, so the
    // change shows in that frame and requests the next one (continuous redraw at the display's
    // pace, as during a real scroll).
    connect(window_->denseView()->quickWindow(), &QQuickWindow::afterAnimating, this, &MeasureDriver::onFrame);
    connect(&rec, &FrameRecorder::firstFramePresented, this, [this] {
        first_frame_ms_ = window_->denseView()->recorder().firstFrameUptimeMs();
        QTimer::singleShot(static_cast<int>(options_.warmup_seconds * 1000.0), this, &MeasureDriver::beginMeasuring);
    });
    // Give up if no frame arrives at all.
    QTimer::singleShot(static_cast<int>((options_.seconds + options_.warmup_seconds) * 1000.0) + options_.no_frame_timeout_ms, this, [this] {
        if (!measuring_ && !finished_) {
            finish();
        }
    });
    base_fpp_ = window_->denseView()->framesPerPixel();
    window_->play(); // animates the playhead and the meters; the engine renders to memory only
}

void MeasureDriver::beginMeasuring() {
    // Room for every frame of the run at up to 1000 frames per second; the recorder keeps no
    // samples outside a measurement.
    window_->denseView()->recorder().startRecording(static_cast<std::size_t>(options_.seconds * 1000.0) + 1024);
    measuring_ = true;
    QTimer::singleShot(static_cast<int>(options_.seconds * 1000.0), this, &MeasureDriver::finish);
    window_->denseView()->timelineItem()->invalidate();
}

void MeasureDriver::onFrame() {
    if (finished_) {
        return;
    }
    // One step per presented frame: scroll right, zoom in and out over about 8 seconds and move
    // the lanes up and down, so every frame needs new geometry.
    DenseView* view = window_->denseView();
    ++steps_;
    phase_ += 1.0 / 60.0;
    const double zoom = std::pow(2.0, 3.0 * std::sin(phase_ * 0.8));
    const double length = static_cast<double>(window_->model().length_frames);
    double first = view->firstFrame() + 4.0 * view->framesPerPixel();
    if (first > length * 0.8) {
        first = 0.0;
    }
    view->setFramesPerPixel(base_fpp_ * zoom);
    view->setFirstFrame(first);
    view->scrollVertically(static_cast<float>(3.0 * std::sin(phase_ * 1.7)));
}

void MeasureDriver::finish() {
    if (finished_) {
        return;
    }
    finished_ = true;
    window_->stop();
    DenseView* view = window_->denseView();
    FrameRecorder& rec = view->recorder();
    rec.stopRecording();
    const FrameStats frames = rec.stats(100.0);
    const FrameStats render = compute_frame_stats(rec.renderMs(), 100.0);
    const std::vector<double> work_ms = rec.workMs();
    const FrameStats work = compute_frame_stats(work_ms, 100.0);
    QQuickWindow* qw = view->quickWindow();

    report_ = QJsonObject{};
    report_.insert(QStringLiteral("tool"), QStringLiteral("handuphase --measure"));
    report_.insert(QStringLiteral("format_version"), 1);
    report_.insert(QStringLiteral("qt_version"), QString::fromLatin1(qVersion()));
    report_.insert(QStringLiteral("qt_scale_factor"), qEnvironmentVariable("QT_SCALE_FACTOR", QStringLiteral("unset")));
    report_.insert(QStringLiteral("platform"), QGuiApplication::platformName());
    report_.insert(QStringLiteral("graphics_api"),
                   qw->rendererInterface() != nullptr ? graphics_api_name(qw->rendererInterface()->graphicsApi())
                                                      : QStringLiteral("unknown"));
    report_.insert(QStringLiteral("window_mode"), options_.window_mode);
    const qreal dpr = qw->effectiveDevicePixelRatio();
    QJsonObject win;
    win.insert(QStringLiteral("main_logical_width"), window_->width());
    win.insert(QStringLiteral("main_logical_height"), window_->height());
    win.insert(QStringLiteral("main_device_width"), static_cast<qint64>(std::lround(window_->width() * window_->devicePixelRatioF())));
    win.insert(QStringLiteral("main_device_height"), static_cast<qint64>(std::lround(window_->height() * window_->devicePixelRatioF())));
    win.insert(QStringLiteral("dense_logical_width"), qw->width());
    win.insert(QStringLiteral("dense_logical_height"), qw->height());
    win.insert(QStringLiteral("dense_device_width"), static_cast<qint64>(std::lround(qw->width() * dpr)));
    win.insert(QStringLiteral("dense_device_height"), static_cast<qint64>(std::lround(qw->height() * dpr)));
    win.insert(QStringLiteral("device_pixel_ratio"), dpr);
    win.insert(QStringLiteral("fullscreen"), window_->isFullScreen());
    win.insert(QStringLiteral("dense_exposed"), qw->isExposed());
    win.insert(QStringLiteral("dense_visible"), qw->isVisible());
    report_.insert(QStringLiteral("window"), win);
    if (const QScreen* screen = window_->screen()) {
        QJsonObject s;
        s.insert(QStringLiteral("logical_width"), screen->geometry().width());
        s.insert(QStringLiteral("logical_height"), screen->geometry().height());
        s.insert(QStringLiteral("device_pixel_ratio"), screen->devicePixelRatio());
        s.insert(QStringLiteral("refresh_hz"), screen->refreshRate());
        report_.insert(QStringLiteral("screen"), s);
    }
    report_.insert(QStringLiteral("tracks"), static_cast<qint64>(window_->model().tracks.size()));
    report_.insert(QStringLiteral("duration_s"), options_.seconds);
    report_.insert(QStringLiteral("frames_presented_total"), static_cast<qint64>(rec.framesPresented()));
    report_.insert(QStringLiteral("samples_over_capacity"), static_cast<qint64>(rec.samplesDropped()));
    report_.insert(QStringLiteral("frame_interval"), stats_json(frames));
    report_.insert(QStringLiteral("render_thread_time"), stats_json(render));
    report_.insert(QStringLiteral("frame_work_time"), stats_json(work));
    report_.insert(QStringLiteral("frame_work_over_16_7ms"),
                   static_cast<qint64>(std::count_if(work_ms.begin(), work_ms.end(),
                                                     [](double v) { return v > 1000.0 / 60.0; })));
    report_.insert(QStringLiteral("stall_threshold_ms"), frames.stall_threshold_ms);
    report_.insert(QStringLiteral("stalls_over_threshold"), static_cast<qint64>(frames.stalls));
    report_.insert(QStringLiteral("timeline_updates"), static_cast<qint64>(view->timelineItem()->paintCount()));
    report_.insert(QStringLiteral("timeline_polishes"), static_cast<qint64>(view->timelineItem()->polishCount()));
    report_.insert(QStringLiteral("view_steps"), static_cast<qint64>(steps_));
    report_.insert(QStringLiteral("last_vertex_count"), static_cast<qint64>(view->timelineItem()->lastVertexCount()));
    QJsonObject cold;
    cold.insert(QStringLiteral("process_to_first_frame_ms"), first_frame_ms_);
    cold.insert(QStringLiteral("process_to_main_ms"), options_.main_uptime_ms);
    cold.insert(QStringLiteral("main_to_first_frame_ms"),
                first_frame_ms_ >= 0 && options_.main_uptime_ms >= 0 ? first_frame_ms_ - options_.main_uptime_ms : -1.0);
    report_.insert(QStringLiteral("cold_start"), cold);

    int code = rec.framesPresented() == 0 ? 4 : 0;
    QSaveFile out(options_.out);
    const QByteArray bytes = QJsonDocument(report_).toJson(QJsonDocument::Indented);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        code = 3;
    }
    QCoreApplication::exit(code);
}

} // namespace hp::ui
