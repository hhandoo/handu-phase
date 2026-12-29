// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The main window of handuPHASE: a Qt Widgets shell with four docks (transport, track list,
// mixer, timeline), menus, layout persistence and the session it shows.

#pragma once

#include "timeline_model.hpp"

#include <QMainWindow>
#include <QString>

#include <memory>
#include <vector>

class QDockWidget;
class QListView;
class QHBoxLayout;
class QTimer;

namespace hp::ui {

class DenseView;
class EngineRunner;
class LayoutStore;
class MixerStrip;
class TrackListModel;
class TransportBar;

struct MainWindowOptions {
    /// Where the layout is saved; null disables layout persistence.
    std::shared_ptr<LayoutStore> layout;
    /// Start the engine thread (off in tests that drive the engine by hand).
    bool run_engine = true;
};

class MainWindow final : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(MainWindowOptions options, QWidget* parent = nullptr);
    ~MainWindow() override;

    /// Replaces the session.
    void setModel(TimelineModel model);
    /// Opens a project bundle folder read-only and shows its tracks. Returns an empty string on
    /// success, otherwise a message for the user.
    QString openProject(const QString& folder);

    /// Restores the saved layout if there is one (see LayoutStore); returns the result name.
    QString restoreLayout();
    /// Saves the layout now; returns false on failure.
    bool saveLayout(QString* error = nullptr);
    /// Puts every dock back where it starts.
    void resetLayout();

    [[nodiscard]] const TimelineModel& model() const noexcept { return model_; }
    [[nodiscard]] DenseView* denseView() const noexcept { return dense_; }
    [[nodiscard]] TransportBar* transport() const noexcept { return transport_; }
    [[nodiscard]] QListView* trackList() const noexcept { return track_list_; }
    [[nodiscard]] const std::vector<MixerStrip*>& strips() const noexcept { return strips_; }
    [[nodiscard]] MixerStrip* masterStrip() const noexcept { return master_; }
    [[nodiscard]] EngineRunner* engine() const noexcept { return runner_.get(); }
    [[nodiscard]] QDockWidget* dock(const QString& object_name) const;

    /// Reads the meters and the playhead once (normally done by a timer).
    void pollEngine();

public slots:
    void play();
    void stop();
    void rewind();
    void showAbout();
    void showLicences();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildMenus();
    QDockWidget* addDock(const QString& object_name, const QString& title, QWidget* content, Qt::DockWidgetArea area);
    void rebuildMixer();
    void applyStripControls();
    void openProjectDialog();

    MainWindowOptions options_;
    TimelineModel model_;
    std::unique_ptr<EngineRunner> runner_;
    DenseView* dense_ = nullptr;
    TransportBar* transport_ = nullptr;
    QListView* track_list_ = nullptr;
    TrackListModel* track_model_ = nullptr;
    QWidget* mixer_panel_ = nullptr;
    QHBoxLayout* mixer_layout_ = nullptr;
    std::vector<MixerStrip*> strips_;
    MixerStrip* master_ = nullptr;
    QTimer* poll_ = nullptr;
    QByteArray default_state_;
    std::vector<float> peak_hold_;
    std::vector<float> rms_hold_;
};

} // namespace hp::ui
