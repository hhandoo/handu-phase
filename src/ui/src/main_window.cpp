// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "main_window.hpp"

#include "dense_view.hpp"
#include "engine_runner.hpp"
#include "layout_store.hpp"
#include "notices.hpp"
#include "shell_widgets.hpp"

#include "hp/platform/bundle_fs.hpp"
#include "hp/project/bundle.hpp"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDockWidget>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QListView>
#include <QMenuBar>
#include <QMessageBox>
#include <QScrollArea>
#include <QStatusBar>
#include <QTimer>

#include <algorithm>
#include <filesystem>
#include <string>
#include <utility>

namespace hp::ui {

MainWindow::MainWindow(MainWindowOptions options, QWidget* parent)
    : QMainWindow(parent), options_(std::move(options)) {
    setObjectName(QStringLiteral("mainWindow"));
    setWindowTitle(tr("handuPHASE"));
    setDockOptions(QMainWindow::AnimatedDocks | QMainWindow::AllowNestedDocks | QMainWindow::AllowTabbedDocks);

    // Every part of the window is a dock; the central widget is an empty, hidden placeholder.
    auto* central = new QWidget(this);
    central->setObjectName(QStringLiteral("centralPlaceholder"));
    central->setMaximumSize(0, 0);
    setCentralWidget(central);
    central->hide();

    transport_ = new TransportBar(this);
    track_model_ = new TrackListModel(this);
    track_list_ = new QListView(this);
    track_list_->setObjectName(QStringLiteral("trackList"));
    track_list_->setAccessibleName(tr("Tracks"));
    track_list_->setModel(track_model_);
    track_list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    track_list_->setSelectionMode(QAbstractItemView::SingleSelection);

    mixer_panel_ = new QWidget(this);
    mixer_panel_->setObjectName(QStringLiteral("mixerPanel"));
    mixer_panel_->setAccessibleName(tr("Mixer"));
    mixer_layout_ = new QHBoxLayout(mixer_panel_);
    mixer_layout_->setContentsMargins(4, 4, 4, 4);
    mixer_layout_->setSpacing(2);
    auto* mixer_scroll = new QScrollArea(this);
    mixer_scroll->setObjectName(QStringLiteral("mixerScroll"));
    mixer_scroll->setWidget(mixer_panel_);
    mixer_scroll->setWidgetResizable(true);

    dense_ = new DenseView(this);

    addDock(QStringLiteral("transportDock"), tr("Transport"), transport_, Qt::TopDockWidgetArea);
    addDock(QStringLiteral("tracksDock"), tr("Tracks"), track_list_, Qt::LeftDockWidgetArea);
    addDock(QStringLiteral("timelineDock"), tr("Timeline"), dense_, Qt::RightDockWidgetArea);
    addDock(QStringLiteral("mixerDock"), tr("Mixer"), mixer_scroll, Qt::BottomDockWidgetArea);
    resizeDocks({dock(QStringLiteral("tracksDock")), dock(QStringLiteral("timelineDock"))}, {180, 900}, Qt::Horizontal);
    resizeDocks({dock(QStringLiteral("timelineDock")), dock(QStringLiteral("mixerDock"))}, {420, 260}, Qt::Vertical);

    connect(transport_, &TransportBar::playRequested, this, &MainWindow::play);
    connect(transport_, &TransportBar::stopRequested, this, &MainWindow::stop);
    connect(transport_, &TransportBar::rewindRequested, this, &MainWindow::rewind);

    buildMenus();
    statusBar()->showMessage(tr("No audio device is used: the engine renders to memory only."));
    resize(1280, 800);
    default_state_ = saveState(LayoutStore::kDockStateVersion);

    poll_ = new QTimer(this);
    poll_->setTimerType(Qt::PreciseTimer);
    poll_->setInterval(16);
    connect(poll_, &QTimer::timeout, this, &MainWindow::pollEngine);
    poll_->start();
}

MainWindow::~MainWindow() {
    poll_->stop();
    dense_->setModel(nullptr);
    runner_.reset();
}

QDockWidget* MainWindow::addDock(const QString& object_name, const QString& title, QWidget* content,
                                 Qt::DockWidgetArea area) {
    auto* d = new QDockWidget(title, this);
    d->setObjectName(object_name);
    d->setWidget(content);
    d->setAccessibleName(title);
    d->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable |
                   QDockWidget::DockWidgetClosable);
    addDockWidget(area, d);
    return d;
}

QDockWidget* MainWindow::dock(const QString& object_name) const {
    return findChild<QDockWidget*>(object_name, Qt::FindDirectChildrenOnly);
}

void MainWindow::buildMenus() {
    QMenu* file = menuBar()->addMenu(tr("&File"));
    QAction* open = file->addAction(tr("&Open project folder..."), this, &MainWindow::openProjectDialog);
    open->setShortcut(QKeySequence::Open);
    file->addSeparator();
    QAction* quit = file->addAction(tr("&Quit"), this, &QWidget::close);
    quit->setShortcut(QKeySequence::Quit);

    QMenu* transport = menuBar()->addMenu(tr("&Transport"));
    QAction* toggle = transport->addAction(tr("Play/Stop"));
    toggle->setShortcut(Qt::Key_Space);
    connect(toggle, &QAction::triggered, this, [this] {
        if (runner_ && runner_->playing()) {
            stop();
        } else {
            play();
        }
    });
    QAction* home = transport->addAction(tr("Return to start"), this, &MainWindow::rewind);
    home->setShortcut(Qt::Key_Home);

    QMenu* view = menuBar()->addMenu(tr("&View"));
    for (QDockWidget* d : findChildren<QDockWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        view->addAction(d->toggleViewAction());
    }
    view->addSeparator();
    view->addAction(tr("&Reset layout"), this, &MainWindow::resetLayout);

    QMenu* help = menuBar()->addMenu(tr("&Help"));
    help->addAction(tr("&About handuPHASE"), this, &MainWindow::showAbout);
    help->addAction(tr("&Licences"), this, &MainWindow::showLicences);
    help->addAction(tr("About &Qt"), qApp, &QApplication::aboutQt);
}

void MainWindow::setModel(TimelineModel model) {
    dense_->setModel(nullptr);
    runner_.reset();
    model_ = std::move(model);
    runner_ = std::make_unique<EngineRunner>(model_);
    if (options_.run_engine) {
        runner_->start();
    }
    peak_hold_.assign(model_.tracks.size(), 0.0f);
    rms_hold_.assign(model_.tracks.size(), 0.0f);
    dense_->setModel(&model_);
    track_model_->setTracks(&model_);
    rebuildMixer();
    transport_->setPlaying(false);
    transport_->position()->setPosition(0, model_.sample_rate);
    setWindowTitle(tr("%1 - handuPHASE").arg(QString::fromStdString(model_.name)));
}

void MainWindow::rebuildMixer() {
    for (MixerStrip* s : strips_) {
        delete s;
    }
    strips_.clear();
    delete master_;
    master_ = nullptr;
    while (QLayoutItem* item = mixer_layout_->takeAt(0)) {
        delete item;
    }
    for (const TimelineTrack& t : model_.tracks) {
        auto* strip = new MixerStrip(QString::fromStdString(t.name), false, mixer_panel_);
        strip->fader()->setValue(Fader::tenthsForGain(t.gain));
        strip->muteButton()->setChecked(t.mute);
        strip->soloButton()->setChecked(t.solo);
        connect(strip, &MixerStrip::changed, this, &MainWindow::applyStripControls);
        mixer_layout_->addWidget(strip);
        strips_.push_back(strip);
    }
    master_ = new MixerStrip(tr("Master"), true, mixer_panel_);
    connect(master_, &MixerStrip::changed, this, &MainWindow::applyStripControls);
    mixer_layout_->addWidget(master_);
    mixer_layout_->addStretch(1);

    // Focus order: transport, track list, each strip's toggles and fader, master, timeline.
    QWidget* previous = transport_->position();
    setTabOrder(transport_->rewindButton(), transport_->playButton());
    setTabOrder(transport_->playButton(), transport_->stopButton());
    setTabOrder(transport_->stopButton(), transport_->recordButton());
    setTabOrder(transport_->recordButton(), transport_->position());
    setTabOrder(previous, track_list_);
    previous = track_list_;
    for (MixerStrip* s : strips_) {
        for (QWidget* w : {static_cast<QWidget*>(s->armButton()), static_cast<QWidget*>(s->muteButton()),
                           static_cast<QWidget*>(s->soloButton()), static_cast<QWidget*>(s->fader())}) {
            setTabOrder(previous, w);
            previous = w;
        }
    }
    setTabOrder(previous, master_->fader());
    setTabOrder(master_->fader(), dense_);
    applyStripControls();
}

void MainWindow::applyStripControls() {
    if (!runner_) {
        return;
    }
    std::vector<bool> mute;
    std::vector<bool> solo;
    for (MixerStrip* s : strips_) {
        mute.push_back(s->muteButton()->isChecked());
        solo.push_back(s->soloButton()->isChecked());
    }
    const std::vector<bool> audible = audible_tracks(mute, solo);
    for (std::size_t i = 0; i < strips_.size() && i < runner_->track_count(); ++i) {
        TrackControls& c = runner_->controls(i);
        c.gain.store(strips_[i]->fader()->linearGain(), std::memory_order_relaxed);
        c.audible.store(audible[i], std::memory_order_relaxed);
        track_model_->setFlags(static_cast<int>(i), strips_[i]->armButton()->isChecked(), mute[i], solo[i]);
    }
    if (master_ != nullptr) {
        runner_->set_master_gain(master_->fader()->linearGain());
    }
}

void MainWindow::pollEngine() {
    if (!runner_) {
        return;
    }
    bool changed = false;
    for (std::size_t i = 0; i < runner_->track_count() && i < peak_hold_.size(); ++i) {
        const engine::MeterReading r = runner_->track_meter(i).drain();
        const float peak = std::max(r.peak[0], r.peak[1]);
        const float rms = std::max(r.rms[0], r.rms[1]);
        // Fall back by about 20 dB per second at 60 polls per second.
        const float p = std::max(peak, peak_hold_[i] * 0.93f);
        const float q = std::max(rms, rms_hold_[i] * 0.93f);
        const float pf = p < 1.0e-4f ? 0.0f : p;
        const float qf = q < 1.0e-4f ? 0.0f : q;
        changed = changed || pf != peak_hold_[i] || qf != rms_hold_[i];
        peak_hold_[i] = pf;
        rms_hold_[i] = qf;
    }
    (void)runner_->master_meter().drain();
    if (changed) {
        dense_->setLevels(peak_hold_, rms_hold_);
    }
    const std::int64_t pos = runner_->position();
    dense_->setPlayhead(pos);
    transport_->position()->setPosition(pos, model_.sample_rate);
}

void MainWindow::play() {
    if (runner_) {
        runner_->set_playing(true);
    }
    transport_->setPlaying(true);
}

void MainWindow::stop() {
    if (runner_) {
        runner_->set_playing(false);
    }
    transport_->setPlaying(false);
}

void MainWindow::rewind() {
    if (runner_) {
        runner_->set_position(0);
    }
    dense_->setFirstFrame(0);
}

QString MainWindow::openProject(const QString& folder) {
    project::FsStatus status;
    std::unique_ptr<project::IBundleFileSystem> fs =
        platform::open_bundle_folder(std::filesystem::path(folder.toStdWString()), {}, status);
    if (!fs) {
        return tr("The folder could not be opened as a project (%1).").arg(QString::fromStdString(status.detail));
    }
    project::OpenOptions options;
    options.recover = false; // read-only view: never change the bundle
    project::OpenResult result = project::open_project(*fs, options);
    if (!result.usable()) {
        return tr("The project could not be opened: %1 %2")
            .arg(QString::fromUtf8(project::open_status_name(result.status).data(),
                                   static_cast<qsizetype>(project::open_status_name(result.status).size())),
                 QString::fromStdString(result.load.message));
    }
    setModel(make_project_model(result.load.project, 60.0));
    statusBar()->showMessage(tr("Opened %1 (read-only; waveforms are placeholders until media decoding exists)")
                                 .arg(QString::fromStdString(model_.name)));
    return {};
}

void MainWindow::openProjectDialog() {
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Open project folder"));
    if (folder.isEmpty()) {
        return;
    }
    const QString error = openProject(folder);
    if (!error.isEmpty()) {
        QMessageBox::warning(this, tr("Open project"), error);
    }
}

QString MainWindow::restoreLayout() {
    if (!options_.layout) {
        return QStringLiteral("disabled");
    }
    return QString::fromLatin1(restore_result_name(options_.layout->restore(*this)));
}

bool MainWindow::saveLayout(QString* error) {
    if (!options_.layout) {
        return true;
    }
    return options_.layout->save(*this, error);
}

void MainWindow::resetLayout() {
    restoreState(default_state_, LayoutStore::kDockStateVersion);
    for (QDockWidget* d : findChildren<QDockWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        d->show();
    }
}

void MainWindow::showAbout() { show_about(this); }

void MainWindow::showLicences() {
    auto* dialog = new LicenceDialog(load_notices(notices_candidates(QCoreApplication::applicationDirPath())), this);
    dialog->show();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    QString error;
    if (!saveLayout(&error)) {
        statusBar()->showMessage(tr("The window layout was not saved: %1").arg(error));
    }
    if (runner_) {
        runner_->stop();
    }
    QMainWindow::closeEvent(event);
}

} // namespace hp::ui
