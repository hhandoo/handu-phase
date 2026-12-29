// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The update check in the UI (ADR 0012): the stored on/off choice, the controller that runs the
// check on a background thread, the first-start question and the settings page.
//
//   * Off by default. The first start asks one neutral question with two equal buttons, "Turn on"
//     and "Leave off"; neither is the default button and the keyboard focus starts on the text,
//     so nothing is pre-selected. Closing the question without an answer leaves the check off,
//     and the question is asked again at the next start.
//   * The settings page has the same switch; turning it off takes effect immediately (a check
//     still in flight finishes, but its result is not shown and no further check is started).
//   * "Check now" sends one request whether or not automatic checks are on. "Open releases page"
//     opens the user's browser on the fixed releases address and sends nothing from the
//     application.
//   * The automatic check runs once start-up has finished, on a background thread
//     (hp::update::BackgroundCheck), at most once per start and once a day (hp::update::RunPolicy).
//   * The result is a notice only. The "View release" button opens an address the application
//     assembles from the fixed repository address and the validated version tag; no text or
//     address from the response is shown or opened. A failed automatic check is silent apart
//     from one log line (Qt's message handler, category hp.update; nothing is written to disk).
//
// The probe (the only part that touches the network) comes from a factory, so that tests use a
// fake and only the application executable links the WinHTTP probe. No probe is created before
// the first check is actually started.

#pragma once

#include "hp/project/file_system.hpp"
#include "hp/update/checker.hpp"
#include "hp/update/policy.hpp"
#include "hp/update/version.hpp"

#include <QDialog>
#include <QObject>
#include <QString>
#include <QUrl>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

class QCheckBox;
class QLabel;
class QPushButton;

namespace hp::ui {

/// The user's answer about automatic update checks.
enum class UpdateChoice : std::uint8_t {
    unanswered, ///< never answered (or the settings file is missing or damaged): off, ask again
    on,
    off,
};

/// The application settings file (settings.json in the settings folder):
///
///   {"format":"handuPHASE-settings","version":1,"updateCheck":"on"}
///
/// "updateCheck" is "on" or "off". A missing file, a file that is not exactly this shape or a
/// file larger than kMaxSettingsBytes counts as unanswered. Written atomically (QSaveFile).
class AppSettings {
public:
    static constexpr qint64 kMaxSettingsBytes = 4096;

    explicit AppSettings(QString folder);

    /// The per-user settings folder (QStandardPaths::AppDataLocation).
    [[nodiscard]] static QString defaultFolder();

    [[nodiscard]] const QString& folder() const noexcept { return folder_; }
    [[nodiscard]] QString file() const;

    [[nodiscard]] UpdateChoice loadUpdateChoice() const;
    bool saveUpdateChoice(UpdateChoice choice, QString* error = nullptr) const;

private:
    QString folder_;
};

using ProbeFactory = std::function<std::unique_ptr<update::IUpdateProbe>()>;

struct UpdateControllerOptions {
    /// Folder of settings.json and update-state.txt (created when first needed).
    QString settings_folder;
    /// Creates the probe for the first check; null makes every check fail with ProbeError::setup.
    ProbeFactory probe_factory;
    /// The running version.
    update::Version current = update::current_version();
    /// Seconds since 1970-01-01 UTC; null uses the system clock.
    std::function<std::int64_t()> now;
};

/// Runs update checks for the UI. Lives on the main thread; the check itself runs on a
/// background thread and its result comes back to the main thread through a queued call.
class UpdateController final : public QObject {
    Q_OBJECT
public:
    explicit UpdateController(UpdateControllerOptions options, QObject* parent = nullptr);
    /// Waits for a check that is still running (bounded by the probe's time limits).
    ~UpdateController() override;

    [[nodiscard]] UpdateChoice choice() const noexcept { return choice_; }
    [[nodiscard]] bool enabled() const noexcept { return choice_ == UpdateChoice::on; }
    /// Stores the choice; turning the check off takes effect immediately.
    bool setChoice(UpdateChoice choice, QString* error = nullptr);

    /// The automatic check at start-up: does nothing unless the check is on and the policy
    /// allows it. Returns true if a background check was started.
    bool startAutomatic();
    /// "Check now". Returns true if a background check was started.
    bool checkNow();

    [[nodiscard]] bool running() const noexcept;
    /// Probes created so far (0 until a check is actually started; at most 1).
    [[nodiscard]] int probesCreated() const noexcept { return probes_created_; }
    /// Result of the most recent finished check.
    [[nodiscard]] const std::optional<update::CheckResult>& lastResult() const noexcept { return last_; }
    /// Trigger of the most recent finished check.
    [[nodiscard]] update::Trigger lastTrigger() const noexcept { return last_trigger_; }
    /// Waits until a running check has delivered its result (tests and shutdown only).
    void waitForIdle();

    /// The releases overview, a fixed address.
    [[nodiscard]] static QUrl releasesPageUrl();
    /// The release page of `v`, assembled from the fixed repository address and the tag.
    [[nodiscard]] static QUrl releasePageUrl(const update::Version& v);
    /// Text for the user describing `result` (contains no text from the response).
    [[nodiscard]] static QString describe(const update::CheckResult& result);
    /// Opens `url` in the user's browser (QDesktopServices); the application sends nothing.
    static bool openInBrowser(const QUrl& url);

signals:
    /// A check finished; lastResult() and lastTrigger() hold its outcome. Emitted on the main
    /// thread. `show` is false for an automatic check whose result is not to be shown (the
    /// check was turned off while it ran).
    void checkFinished(bool show);

private:
    bool start(update::Trigger trigger);
    void deliver(const update::CheckResult& result, update::Trigger trigger);

    UpdateControllerOptions options_;
    AppSettings settings_;
    UpdateChoice choice_ = UpdateChoice::unanswered;
    int probes_created_ = 0;
    std::optional<update::CheckResult> last_;
    update::Trigger last_trigger_ = update::Trigger::automatic;
    bool delivering_ = false;
    // Destroyed in reverse order: the background thread is joined before the objects it uses.
    std::unique_ptr<update::IUpdateProbe> probe_;
    std::unique_ptr<project::IBundleFileSystem> folder_;
    update::RunPolicy policy_;
    update::BackgroundCheck background_;
};

/// The first-start question: one neutral text and two equal buttons. done(Accepted) is never
/// used: the result is answered(on/off), or rejected() when closed without an answer.
class UpdateQuestionDialog final : public QDialog {
    Q_OBJECT
public:
    explicit UpdateQuestionDialog(QWidget* parent = nullptr);

    [[nodiscard]] QPushButton* turnOnButton() const noexcept { return on_; }
    [[nodiscard]] QPushButton* leaveOffButton() const noexcept { return off_; }
    [[nodiscard]] QLabel* message() const noexcept { return text_; }

signals:
    void answered(hp::ui::UpdateChoice choice);

protected:
    void showEvent(QShowEvent* event) override;

private:
    QLabel* text_ = nullptr;
    QPushButton* on_ = nullptr;
    QPushButton* off_ = nullptr;
};

/// The settings page: the update-check switch, "Check now", "Open releases page" and the result
/// of the most recent check.
class SettingsDialog final : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(UpdateController& controller, QWidget* parent = nullptr);

    [[nodiscard]] QCheckBox* updateSwitch() const noexcept { return switch_; }
    [[nodiscard]] QPushButton* checkNowButton() const noexcept { return check_now_; }
    [[nodiscard]] QPushButton* releasesButton() const noexcept { return releases_; }
    [[nodiscard]] QPushButton* viewReleaseButton() const noexcept { return view_release_; }
    [[nodiscard]] QLabel* status() const noexcept { return status_; }

private:
    void refresh();

    UpdateController& controller_;
    QCheckBox* switch_ = nullptr;
    QPushButton* check_now_ = nullptr;
    QPushButton* releases_ = nullptr;
    QPushButton* view_release_ = nullptr;
    QLabel* status_ = nullptr;
};

} // namespace hp::ui
