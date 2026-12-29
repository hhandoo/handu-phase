// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Licence notices shown by the About box and the licence page.
//
// The notices file is produced by the release step (M2.6) and installed as
// share/handuphase/NOTICES.txt under the installation folder (one level above the folder of the
// executable, or below it in a build tree). A build can also embed a notices file as the Qt
// resource :/handuphase/NOTICES.txt (CMake option HP_NOTICES_FILE). The installed file wins over
// the embedded one. When neither exists the page shows a placeholder that says so. The text is
// displayed only; nothing in it is interpreted.

#pragma once

#include <QString>
#include <QStringList>
#include <QWidget>

namespace hp::ui {

struct NoticesText {
    QString text;
    QString source; ///< file path or resource path the text came from; empty for the placeholder
    bool found = false;
};

inline constexpr qint64 kMaxNoticesBytes = 8 << 20;

/// Candidate locations for an executable in `app_dir`, in search order.
[[nodiscard]] QStringList notices_candidates(const QString& app_dir);

/// Reads the first candidate that exists and can be read (at most kMaxNoticesBytes, as UTF-8);
/// otherwise returns the placeholder.
[[nodiscard]] NoticesText load_notices(const QStringList& candidates);

/// The placeholder text.
[[nodiscard]] QString notices_placeholder();

/// Text of the About box (rich text).
[[nodiscard]] QString about_text();

/// Opens the modal About box.
void show_about(QWidget* parent);

/// Display-only licence page: the notices text in a read-only viewer.
class LicenceDialog final : public QWidget {
    Q_OBJECT
public:
    explicit LicenceDialog(const NoticesText& notices, QWidget* parent = nullptr);
};

} // namespace hp::ui
