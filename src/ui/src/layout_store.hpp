// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Saves and restores the main window's geometry and dock layout.
//
// The file (layout.json in the per-user application data folder) is versioned JSON:
//
//   { "format": "handuPHASE-layout", "version": 1,
//     "layouts": { "<screen key>": { "geometry": "<base64>", "state": "<base64>" }, ... } }
//
// One entry is kept per screen configuration (screen count, sizes and scale factors; ADR 0001),
// at most kMaxLayouts of them. Saving replaces the file atomically (QSaveFile: a temporary file
// in the same folder, flushed, then renamed over the old file), so a crash leaves the old or the
// new layout, never a damaged one. A missing, oversized, damaged or unknown-version file, or an
// entry that Qt refuses to restore, leaves the window in its default layout.

#pragma once

#include <QByteArray>
#include <QString>

class QMainWindow;

namespace hp::ui {

enum class RestoreResult {
    restored,        ///< geometry and dock state were applied
    missing,         ///< no file
    corrupt,         ///< unreadable, too large or not the expected JSON
    unknown_version, ///< written by another format version
    no_entry,        ///< no layout for the current screen configuration
    rejected,        ///< Qt refused the saved geometry or state
};

[[nodiscard]] const char* restore_result_name(RestoreResult r) noexcept;

class LayoutStore {
public:
    static constexpr int kFormatVersion = 1;
    static constexpr int kDockStateVersion = 2; ///< passed to QMainWindow::saveState()
    static constexpr qint64 kMaxFileBytes = 1 << 20;
    static constexpr int kMaxLayouts = 8;

    explicit LayoutStore(QString file);

    /// <AppDataLocation>/layout.json.
    [[nodiscard]] static QString defaultFile();
    /// Key of the current screen configuration.
    [[nodiscard]] static QString screenKey();

    [[nodiscard]] const QString& file() const noexcept { return file_; }

    /// Saves `window` under the current screen key, keeping the entries of other screen
    /// configurations from an existing valid file. Returns false (with a message) on failure.
    bool save(const QMainWindow& window, QString* error = nullptr) const;
    /// Restores `window` from the entry of the current screen key.
    RestoreResult restore(QMainWindow& window) const;

private:
    QString file_;
};

} // namespace hp::ui
