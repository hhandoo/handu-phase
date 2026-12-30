// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Release dry-run stand-in for the UI (see CMakeLists.txt). Restricts the DLL search path first
// (ADR 0013 item 1), builds a small widget tree, shows it on the platform the caller chose (the
// dry run uses the offscreen platform, so nothing appears on screen), and quits after the given
// number of milliseconds (default 2000).

#include <windows.h>

#include <QApplication>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <charconv>
#include <string_view>
#include <system_error>

int main(int argc, char** argv) {
    if (SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS) == FALSE) {
        return 90;
    }
    int quit_after_ms = 2000;
    if (argc > 1) {
        const std::string_view text(argv[1]);
        const auto r = std::from_chars(text.data(), text.data() + text.size(), quit_after_ms);
        if (r.ec != std::errc() || r.ptr != text.data() + text.size() || quit_after_ms < 0) {
            return 2;
        }
    }
    QApplication app(argc, argv);
    QWidget window;
    auto* layout = new QVBoxLayout(&window);
    layout->addWidget(new QLabel(QStringLiteral("handuPHASE release dry-run stand-in"), &window));
    window.show();
    QTimer::singleShot(quit_after_ms, &app, &QCoreApplication::quit);
    return app.exec();
}
