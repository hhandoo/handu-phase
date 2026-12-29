// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "notices.hpp"

#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtGlobal>

#include <utility>

#ifndef HP_VERSION_STRING
#define HP_VERSION_STRING "0.0.0"
#endif

namespace hp::ui {

QStringList notices_candidates(const QString& app_dir) {
    const QDir dir(app_dir);
    return {
        QDir::cleanPath(dir.filePath(QStringLiteral("NOTICES.txt"))),
        QDir::cleanPath(dir.filePath(QStringLiteral("../share/handuphase/NOTICES.txt"))),
        QDir::cleanPath(dir.filePath(QStringLiteral("share/handuphase/NOTICES.txt"))),
        QStringLiteral(":/handuphase/NOTICES.txt"),
    };
}

QString notices_placeholder() {
    return QObject::tr(
        "The licence notices file (share/handuphase/NOTICES.txt) was not found.\n\n"
        "This build is not a release. Release packages include the notices file, which lists every\n"
        "third-party component with its licence text.\n\n"
        "handuPHASE is free software under the GNU General Public License, version 3 or later\n"
        "(GPL-3.0-or-later). It uses the Qt libraries under the GNU Lesser General Public License,\n"
        "version 3 (LGPL-3.0); they are linked dynamically and can be replaced.");
}

NoticesText load_notices(const QStringList& candidates) {
    for (const QString& path : candidates) {
        QFile f(path);
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
            continue;
        }
        if (f.size() > kMaxNoticesBytes) {
            continue;
        }
        const QByteArray bytes = f.read(kMaxNoticesBytes + 1);
        if (bytes.size() > kMaxNoticesBytes) {
            continue;
        }
        return NoticesText{QString::fromUtf8(bytes), path, true};
    }
    return NoticesText{notices_placeholder(), QString(), false};
}

QString about_text() {
    return QObject::tr("<h3>handuPHASE %1</h3>"
                       "<p>A music production application. Development build: this is not a release.</p>"
                       "<p>Copyright 2026 The handuPHASE contributors.<br>"
                       "Licensed under the GNU General Public License, version 3 or later "
                       "(GPL-3.0-or-later), with no warranty.</p>"
                       "<p>Uses Qt %2 under the GNU Lesser General Public License, version 3. The Qt "
                       "libraries are linked dynamically and can be replaced with compatible builds.</p>"
                       "<p>See Help &gt; Licences for the third-party notices.</p>")
        .arg(QStringLiteral(HP_VERSION_STRING), QString::fromLatin1(qVersion()));
}

QString about_text(const NoticesText& notices) {
    QString source = notices.found ? notices.source.toHtmlEscaped() : QString();
    if (notices.found && !source.startsWith(QLatin1Char(':'))) {
        source = QDir::toNativeSeparators(notices.source).toHtmlEscaped();
    }
    const QString paragraph =
        notices.found
            ? QObject::tr("<p>Third-party licence notices: <code>%1</code> (Help &gt; Licences, or the "
                          "button below).</p>")
                  .arg(source)
            : QObject::tr("<p>The licence notices file (NOTICES.txt) was not found; this build is not a "
                          "release.</p>");
    QString text = about_text();
    return text.replace(QStringLiteral("<p>See Help &gt; Licences for the third-party notices.</p>"), paragraph);
}

QMessageBox* make_about_box(QWidget* parent, const NoticesText& notices, std::function<void()> show_licences) {
    auto* box = new QMessageBox(parent);
    box->setObjectName(QStringLiteral("aboutBox"));
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowTitle(QObject::tr("About handuPHASE"));
    box->setTextFormat(Qt::RichText);
    box->setText(about_text(notices));
    box->setIcon(QMessageBox::NoIcon);
    QPushButton* licences = box->addButton(QObject::tr("Licences..."), QMessageBox::ActionRole);
    licences->setObjectName(QStringLiteral("aboutLicencesButton"));
    box->addButton(QMessageBox::Close);
    QObject::connect(licences, &QPushButton::clicked, box, [show = std::move(show_licences)] {
        if (show) {
            show();
        }
    });
    return box;
}

LicenceDialog::LicenceDialog(const NoticesText& notices, QWidget* parent) : QWidget(parent, Qt::Dialog) {
    setObjectName(QStringLiteral("licenceDialog"));
    setWindowTitle(tr("Licences"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QVBoxLayout(this);
    auto* source = new QLabel(notices.found ? tr("Source: %1").arg(QDir::toNativeSeparators(notices.source))
                                            : tr("Notices file not found; showing a placeholder."),
                              this);
    source->setObjectName(QStringLiteral("noticesSource"));
    source->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* text = new QPlainTextEdit(this);
    text->setObjectName(QStringLiteral("noticesText"));
    text->setReadOnly(true);
    text->setUndoRedoEnabled(false);
    text->setPlainText(notices.text);
    text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    text->setAccessibleName(tr("Licence notices"));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QWidget::close);
    connect(buttons->button(QDialogButtonBox::Close), &QPushButton::clicked, this, &QWidget::close);
    layout->addWidget(source);
    layout->addWidget(text, 1);
    layout->addWidget(buttons);
    resize(760, 560);
}

} // namespace hp::ui
