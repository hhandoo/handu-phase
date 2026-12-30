// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "update_ui.hpp"

#include "hp/platform/bundle_fs.hpp"
#include "hp/update/endpoint.hpp"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QLoggingCategory>
#include <QPushButton>
#include <QSaveFile>
#include <QShowEvent>
#include <QStandardPaths>
#include <QVBoxLayout>

#include <chrono>
#include <filesystem>
#include <string>
#include <utility>

namespace hp::ui {

namespace {

Q_LOGGING_CATEGORY(lcUpdate, "hp.update")

constexpr auto kSettingsFormat = "handuPHASE-settings";
constexpr int kSettingsVersion = 1;

QString qs(std::string_view s) {
    return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size()));
}

std::int64_t system_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

// ---- AppSettings -------------------------------------------------------------------------------

AppSettings::AppSettings(QString folder) : folder_(std::move(folder)) {}

QString AppSettings::defaultFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

QString AppSettings::file() const {
    return QDir(folder_).filePath(QStringLiteral("settings.json"));
}

UpdateChoice AppSettings::loadUpdateChoice() const {
    QFile f(file());
    if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxSettingsBytes) {
        return UpdateChoice::unanswered;
    }
    const QByteArray bytes = f.read(kMaxSettingsBytes + 1);
    if (bytes.size() > kMaxSettingsBytes) {
        return UpdateChoice::unanswered;
    }
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        return UpdateChoice::unanswered;
    }
    const QJsonObject o = doc.object();
    if (o.size() != 3 || o.value(QStringLiteral("format")).toString() != QLatin1StringView(kSettingsFormat) ||
        !o.value(QStringLiteral("version")).isDouble() || o.value(QStringLiteral("version")).toDouble() != kSettingsVersion) {
        return UpdateChoice::unanswered;
    }
    const QJsonValue v = o.value(QStringLiteral("updateCheck"));
    if (v == QJsonValue(QStringLiteral("on"))) {
        return UpdateChoice::on;
    }
    if (v == QJsonValue(QStringLiteral("off"))) {
        return UpdateChoice::off;
    }
    return UpdateChoice::unanswered;
}

bool AppSettings::saveUpdateChoice(UpdateChoice choice, QString* error) const {
    if (choice == UpdateChoice::unanswered) {
        if (error != nullptr) {
            *error = QObject::tr("an answer is required");
        }
        return false;
    }
    if (!QDir().mkpath(folder_)) {
        if (error != nullptr) {
            *error = QObject::tr("cannot create %1").arg(QDir::toNativeSeparators(folder_));
        }
        return false;
    }
    QJsonObject o;
    o.insert(QStringLiteral("format"), QLatin1StringView(kSettingsFormat));
    o.insert(QStringLiteral("version"), kSettingsVersion);
    o.insert(QStringLiteral("updateCheck"), choice == UpdateChoice::on ? QStringLiteral("on") : QStringLiteral("off"));
    const QByteArray bytes = QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
    QSaveFile out(file());
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        if (error != nullptr) {
            *error = out.errorString();
        }
        return false;
    }
    return true;
}

// ---- UpdateController --------------------------------------------------------------------------

UpdateController::UpdateController(UpdateControllerOptions options, QObject* parent)
    : QObject(parent), options_(std::move(options)), settings_(options_.settings_folder) {
    setObjectName(QStringLiteral("updateController"));
    choice_ = settings_.loadUpdateChoice();
}

UpdateController::~UpdateController() {
    background_.wait();
}

bool UpdateController::setChoice(UpdateChoice choice, QString* error) {
    if (!settings_.saveUpdateChoice(choice, error)) {
        return false;
    }
    choice_ = choice;
    return true;
}

bool UpdateController::running() const noexcept {
    return background_.running() || policy_.in_flight();
}

bool UpdateController::startAutomatic() {
    if (!enabled()) {
        return false; // nothing is created or read while the check is off
    }
    return start(update::Trigger::automatic);
}

bool UpdateController::checkNow() {
    return start(update::Trigger::manual);
}

bool UpdateController::start(update::Trigger trigger) {
    if (running()) {
        return false;
    }
    if (folder_ == nullptr) {
        if (!QDir().mkpath(options_.settings_folder)) {
            qCInfo(lcUpdate, "update check: the settings folder cannot be created");
            return false;
        }
        project::FsStatus status;
        folder_ = platform::open_bundle_folder(std::filesystem::path(options_.settings_folder.toStdWString()),
                                               platform::BundleFolderOptions{.create = true}, status);
        if (folder_ == nullptr) {
            qCInfo(lcUpdate, "update check: the settings folder cannot be opened");
            return false;
        }
    }
    if (probe_ == nullptr) {
        if (!options_.probe_factory) {
            qCInfo(lcUpdate, "update check: no probe in this program");
            return false;
        }
        probe_ = options_.probe_factory();
        ++probes_created_;
        if (probe_ == nullptr) {
            return false;
        }
    }
    update::CheckRequest request;
    request.trigger = trigger;
    request.enabled = enabled();
    request.current = options_.current;
    request.now = options_.now ? options_.now() : system_now();
    return background_.start(*probe_, *folder_, policy_, request, [this, trigger](const update::CheckResult& r) {
        // Background thread: hand the result to the main thread. If this object is gone by then,
        // Qt drops the call.
        QMetaObject::invokeMethod(this, [this, r, trigger] { deliver(r, trigger); }, Qt::QueuedConnection);
    });
}

void UpdateController::deliver(const update::CheckResult& result, update::Trigger trigger) {
    qCInfo(lcUpdate, "%s", result.log_line().c_str());
    last_ = result;
    last_trigger_ = trigger;
    const bool show = trigger == update::Trigger::manual || enabled();
    emit checkFinished(show);
}

void UpdateController::waitForIdle() {
    background_.wait();
    QCoreApplication::sendPostedEvents(this, QEvent::MetaCall);
}

QUrl UpdateController::releasesPageUrl() {
    return QUrl(qs(update::kReleasesPageUrl), QUrl::StrictMode);
}

QUrl UpdateController::releasePageUrl(const update::Version& v) {
    return QUrl(QString::fromStdString(update::release_page_url(v)), QUrl::StrictMode);
}

QString UpdateController::describe(const update::CheckResult& result) {
    switch (result.outcome) {
    case update::Outcome::newer_available:
        return tr("A newer version, %1, has been published.")
            .arg(result.latest ? QString::fromStdString(update::format_tag(*result.latest)) : QString());
    case update::Outcome::up_to_date:
        return tr("handuPHASE is up to date.");
    case update::Outcome::failed:
        return tr("The check did not succeed (%1). Nothing was downloaded or changed.")
            .arg(result.probe_error != update::ProbeError::none ? qs(update::probe_error_name(result.probe_error))
                                                                 : qs(update::response_error_name(result.response_error)));
    case update::Outcome::not_run:
        break;
    }
    return tr("No check was made (%1).").arg(qs(update::decision_name(result.decision)));
}

bool UpdateController::openInBrowser(const QUrl& url) {
    return QDesktopServices::openUrl(url);
}

// ---- UpdateQuestionDialog ----------------------------------------------------------------------

UpdateQuestionDialog::UpdateQuestionDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("updateQuestion"));
    setWindowTitle(tr("New versions"));
    auto* layout = new QVBoxLayout(this);
    text_ = new QLabel(
        tr("Should handuPHASE check for new versions?\n\n"
           "If you turn this on, handuPHASE asks the project's release page on api.github.com, at "
           "most once a day when it starts, whether a newer version has been published. That "
           "server sees your IP address and the time of the request; nothing else about you or "
           "this computer is sent. handuPHASE only tells you about a new version; it never "
           "downloads or installs anything.\n\n"
           "You can change this at any time in File > Settings."),
        this);
    text_->setObjectName(QStringLiteral("updateQuestionText"));
    text_->setWordWrap(true);
    // The text takes the initial keyboard focus, so that neither choice is pre-selected and a
    // screen reader reads the question first.
    text_->setTextInteractionFlags(Qt::TextSelectableByKeyboard | Qt::TextSelectableByMouse);
    text_->setFocusPolicy(Qt::StrongFocus);
    text_->setAccessibleName(tr("Should handuPHASE check for new versions?"));
    layout->addWidget(text_);

    auto* buttons = new QHBoxLayout;
    on_ = new QPushButton(tr("Turn on"), this);
    on_->setObjectName(QStringLiteral("turnOnButton"));
    off_ = new QPushButton(tr("Leave off"), this);
    off_->setObjectName(QStringLiteral("leaveOffButton"));
    for (QPushButton* b : {on_, off_}) {
        b->setAutoDefault(false);
        b->setDefault(false);
        b->setMinimumWidth(120);
    }
    buttons->addStretch(1);
    buttons->addWidget(on_);
    buttons->addWidget(off_);
    buttons->addStretch(1);
    layout->addLayout(buttons);
    connect(on_, &QPushButton::clicked, this, [this] {
        emit answered(UpdateChoice::on);
        done(1);
    });
    connect(off_, &QPushButton::clicked, this, [this] {
        emit answered(UpdateChoice::off);
        done(2);
    });
    setMinimumWidth(460);
}

void UpdateQuestionDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    text_->setFocus(Qt::OtherFocusReason);
}

// ---- SettingsDialog ----------------------------------------------------------------------------

SettingsDialog::SettingsDialog(UpdateController& controller, QWidget* parent)
    : QDialog(parent), controller_(controller) {
    setObjectName(QStringLiteral("settingsDialog"));
    setWindowTitle(tr("Settings"));
    auto* layout = new QVBoxLayout(this);

    switch_ = new QCheckBox(tr("Check for new versions (at most once a day, when handuPHASE starts)"), this);
    switch_->setObjectName(QStringLiteral("updateCheckSwitch"));
    switch_->setChecked(controller_.enabled());
    layout->addWidget(switch_);

    auto* note = new QLabel(tr("The check sends one request to api.github.com, which sees your IP address "
                               "and the time. It never downloads anything."),
                            this);
    note->setWordWrap(true);
    layout->addWidget(note);

    auto* row = new QHBoxLayout;
    check_now_ = new QPushButton(tr("Check now"), this);
    check_now_->setObjectName(QStringLiteral("checkNowButton"));
    releases_ = new QPushButton(tr("Open releases page"), this);
    releases_->setObjectName(QStringLiteral("openReleasesButton"));
    releases_->setToolTip(tr("Opens your browser; handuPHASE itself sends nothing."));
    view_release_ = new QPushButton(tr("View release"), this);
    view_release_->setObjectName(QStringLiteral("viewReleaseButton"));
    for (QPushButton* b : {check_now_, releases_, view_release_}) {
        b->setAutoDefault(false);
        row->addWidget(b);
    }
    row->addStretch(1);
    layout->addLayout(row);

    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("updateStatus"));
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    layout->addWidget(status_);

    auto* close = new QPushButton(tr("Close"), this);
    close->setObjectName(QStringLiteral("closeSettingsButton"));
    auto* bottom = new QHBoxLayout;
    bottom->addStretch(1);
    bottom->addWidget(close);
    layout->addLayout(bottom);

    connect(switch_, &QCheckBox::toggled, this, [this](bool on) {
        QString error;
        if (!controller_.setChoice(on ? UpdateChoice::on : UpdateChoice::off, &error)) {
            const QSignalBlocker block(switch_);
            switch_->setChecked(controller_.enabled());
            status_->setText(tr("The setting was not saved: %1").arg(error));
        }
    });
    connect(check_now_, &QPushButton::clicked, this, [this] {
        if (controller_.checkNow()) {
            status_->setText(tr("Checking..."));
            check_now_->setEnabled(false);
        } else {
            status_->setText(tr("A check is already running or cannot be started."));
        }
    });
    connect(releases_, &QPushButton::clicked, this,
            [] { (void)UpdateController::openInBrowser(UpdateController::releasesPageUrl()); });
    connect(view_release_, &QPushButton::clicked, this, [this] {
        const auto& r = controller_.lastResult();
        if (r && r->outcome == update::Outcome::newer_available && r->latest) {
            (void)UpdateController::openInBrowser(UpdateController::releasePageUrl(*r->latest));
        }
    });
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(&controller_, &UpdateController::checkFinished, this, [this](bool) {
        check_now_->setEnabled(true);
        refresh();
    });
    check_now_->setEnabled(!controller_.running());
    refresh();
}

void SettingsDialog::refresh() {
    const auto& r = controller_.lastResult();
    view_release_->setVisible(r && r->outcome == update::Outcome::newer_available && r->latest);
    if (r) {
        status_->setText(UpdateController::describe(*r));
    } else if (status_->text().isEmpty()) {
        status_->setText(tr("No check has been made since handuPHASE started."));
    }
}

} // namespace hp::ui
