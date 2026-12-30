// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "layout_store.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMainWindow>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>
#include <QStringList>

#include <optional>
#include <utility>

namespace hp::ui {

namespace {

constexpr auto kFormatName = "handuPHASE-layout";

enum class ReadStatus { ok, missing, corrupt, unknown_version };

ReadStatus read_layouts(const QString& file, QJsonObject& layouts) {
    QFile f(file);
    if (!f.exists()) {
        return ReadStatus::missing;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        return ReadStatus::corrupt;
    }
    if (f.size() > LayoutStore::kMaxFileBytes) {
        return ReadStatus::corrupt;
    }
    const QByteArray bytes = f.read(LayoutStore::kMaxFileBytes + 1);
    if (bytes.size() > LayoutStore::kMaxFileBytes) {
        return ReadStatus::corrupt;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return ReadStatus::corrupt;
    }
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("format")).toString() != QLatin1String(kFormatName)) {
        return ReadStatus::corrupt;
    }
    const QJsonValue version = root.value(QStringLiteral("version"));
    if (!version.isDouble()) {
        return ReadStatus::corrupt;
    }
    if (version.toInt(-1) != LayoutStore::kFormatVersion || version.toDouble() != LayoutStore::kFormatVersion) {
        return ReadStatus::unknown_version;
    }
    const QJsonValue l = root.value(QStringLiteral("layouts"));
    if (!l.isObject()) {
        return ReadStatus::corrupt;
    }
    layouts = l.toObject();
    return ReadStatus::ok;
}

std::optional<QByteArray> decode(const QJsonValue& v) {
    if (!v.isString()) {
        return std::nullopt;
    }
    const auto result = QByteArray::fromBase64Encoding(v.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (!result) {
        return std::nullopt;
    }
    return *result;
}

} // namespace

const char* restore_result_name(RestoreResult r) noexcept {
    switch (r) {
    case RestoreResult::restored: return "restored";
    case RestoreResult::missing: return "missing";
    case RestoreResult::corrupt: return "corrupt";
    case RestoreResult::unknown_version: return "unknown_version";
    case RestoreResult::no_entry: return "no_entry";
    case RestoreResult::rejected: return "rejected";
    }
    return "unknown";
}

LayoutStore::LayoutStore(QString file) : file_(std::move(file)) {}

QString LayoutStore::defaultFile() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("layout.json"));
}

QString LayoutStore::screenKey() {
    QStringList parts;
    for (const QScreen* screen : QGuiApplication::screens()) {
        const QRect g = screen->geometry();
        parts << QStringLiteral("%1x%2@%3,%4*%5")
                     .arg(g.width())
                     .arg(g.height())
                     .arg(g.x())
                     .arg(g.y())
                     .arg(screen->devicePixelRatio(), 0, 'f', 3);
    }
    return parts.isEmpty() ? QStringLiteral("none") : parts.join(QLatin1Char(';'));
}

bool LayoutStore::save(const QMainWindow& window, QString* error) const {
    QJsonObject layouts;
    if (read_layouts(file_, layouts) != ReadStatus::ok) {
        layouts = QJsonObject{}; // replace a missing, damaged or foreign file
    }
    const QString key = screenKey();
    layouts.remove(key);
    while (layouts.size() >= kMaxLayouts) {
        layouts.erase(layouts.begin()); // drop the alphabetically first of the other configurations
    }
    QJsonObject entry;
    entry.insert(QStringLiteral("geometry"), QString::fromLatin1(window.saveGeometry().toBase64()));
    entry.insert(QStringLiteral("state"), QString::fromLatin1(window.saveState(kDockStateVersion).toBase64()));
    layouts.insert(key, entry);

    QJsonObject root;
    root.insert(QStringLiteral("format"), QLatin1String(kFormatName));
    root.insert(QStringLiteral("version"), kFormatVersion);
    root.insert(QStringLiteral("layouts"), layouts);
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);

    const QFileInfo info(file_);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error != nullptr) {
            *error = QStringLiteral("cannot create the folder %1").arg(info.absolutePath());
        }
        return false;
    }
    QSaveFile out(file_);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        if (error != nullptr) {
            *error = out.errorString();
        }
        return false;
    }
    return true;
}

RestoreResult LayoutStore::restore(QMainWindow& window) const {
    QJsonObject layouts;
    switch (read_layouts(file_, layouts)) {
    case ReadStatus::missing: return RestoreResult::missing;
    case ReadStatus::corrupt: return RestoreResult::corrupt;
    case ReadStatus::unknown_version: return RestoreResult::unknown_version;
    case ReadStatus::ok: break;
    }
    const QJsonValue entry = layouts.value(screenKey());
    if (!entry.isObject()) {
        return RestoreResult::no_entry;
    }
    const auto geometry = decode(entry.toObject().value(QStringLiteral("geometry")));
    const auto state = decode(entry.toObject().value(QStringLiteral("state")));
    if (!geometry || !state) {
        return RestoreResult::corrupt;
    }
    // Check the dock state before touching the window, so that a refused entry changes nothing.
    const QByteArray before_geometry = window.saveGeometry();
    const QByteArray before_state = window.saveState(kDockStateVersion);
    if (!window.restoreState(*state, kDockStateVersion)) {
        window.restoreState(before_state, kDockStateVersion);
        return RestoreResult::rejected;
    }
    if (!window.restoreGeometry(*geometry)) {
        window.restoreState(before_state, kDockStateVersion);
        window.restoreGeometry(before_geometry);
        return RestoreResult::rejected;
    }
    return RestoreResult::restored;
}

} // namespace hp::ui
