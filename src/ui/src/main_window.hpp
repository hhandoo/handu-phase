// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The main window of handuPHASE: a Qt Widgets shell with four docks (transport, track list,
// mixer, timeline), menus, layout persistence and the session it shows.

#pragma once

#include "timeline_model.hpp"

#include <QMainWindow>
#include <QString>
#include <QUrl>

#include <memory>
#include <vector>

class QDockWidget;
class QLabel;
class QListView;
class QHBoxLayout;
class QPushButton;
class QTimer;

namespace hp::ui {

class DenseView;
class EngineRunner;
class LayoutStore;
class MixerStrip;
class SettingsDialog;
class TrackListModel;
class TransportBar;
class UpdateController;
class UpdateQuestionDialog;

struct MainWindowOptions {
    /// Where the layout is saved; null disables layout persistence.
    std::shared_ptr<LayoutStore> layout;
    /// Start the engine thread (off in tests that drive the engine by hand).
    bool run_engine = true;
    /// The update check (ADR 0012); null leaves it out (measure mode and most tests): then there
    /// is no question, no settings switch and no check.
    std::shared_ptr<UpdateController> update;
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

    /// Called once start-up has finished: asks the first-start question if the update check was
    /// never answered, otherwise starts the automatic check (which does nothing while it is off).
    void startUpdateServices();
    [[nodiscard]] UpdateController* updateController() const noexcept { return options_.update.get(); }
    [[nodiscard]] UpdateQuestionDialog* updateQuestion() const noexcept { return question_; }
    [[nodiscard]] SettingsDialog* settingsDialog() const noexcept { return settings_; }
    /// The notice shown in the status bar when a newer version was found.
    [[nodiscard]] QWidget* updateNotice() const noexcept { return notice_; }
    [[nodiscard]] QPushButton* viewReleaseButton() const noexcept { return notice_view_; }

public slots:
    void play();
    void stop();
    void rewind();
    void showAbout();
    void showLicences();
    void showSettings();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildMenus();
    QDockWidget* addDock(const QString& object_name, const QString& title, QWidget* content, Qt::DockWidgetArea area);
    void rebuildMixer();
    void applyStripControls();
    void openProjectDialog();
    void onUpdateFinished(bool show);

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
    UpdateQuestionDialog* question_ = nullptr;
    SettingsDialog* settings_ = nullptr;
    QWidget* notice_ = nullptr;
    QLabel* notice_text_ = nullptr;
    QPushButton* notice_view_ = nullptr;
    QUrl notice_url_;
};

} // namespace hp::ui
