// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// handuphase: the application.
//
//   handuphase [--project FOLDER] [--tracks N] [--settings-dir DIR] [--quit-after MS]
//   handuphase --measure SECONDS --out FILE.json [--window WxH | --fullscreen] [--tracks N]
//   handuphase --notices-report FILE.json
//
// The engine runs without an audio device (it renders to memory), so the application makes no
// sound. --measure scrolls and zooms the timeline programmatically, writes frame-time statistics
// and the cold-start time to FILE.json and exits; it does not read or write the saved layout or
// the settings, and it never runs the update check.
//
// --settings-dir replaces the per-user settings folder (settings.json, update-state.txt,
// layout.json), for tests and the release dry run. --quit-after closes the window after MS
// milliseconds. --notices-report writes which licence notices the About box and the licence page
// would show (source, size, SHA-256) and exits without opening a window.
//
// The update check (ADR 0012) is off until the user turns it on; the first start asks once. It
// runs on a background thread after start-up; with it off the application opens no connection.
//
// Exit status: 0 success, 2 usage error, 3 report not written, 4 no frame presented,
// 5 notices not found (--notices-report), 70 the DLL search could not be restricted.

#include "accessibility.hpp"
#include "layout_store.hpp"
#include "main_window.hpp"
#include "measure.hpp"
#include "notices.hpp"
#include "process_clock.hpp"
#include "qt_inputs.hpp"
#include "timeline_model.hpp"
#include "update_ui.hpp"

#include "hp/platform/win/library.hpp"
#include "hp/platform/win/update_probe.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTimer>
#include <QGuiApplication>
#include <QScreen>
#include <QStringList>

#include <cstdio>
#include <memory>
#include <vector>

namespace {

constexpr int kExitUsage = 2;
constexpr int kExitReport = 3;
constexpr int kExitNoNotices = 5;
constexpr int kExitDllSearch = 70;

/// --notices-report: what the About box and the licence page show, as JSON.
int write_notices_report(const QString& out_file) {
    const hp::ui::NoticesText notices =
        hp::ui::load_notices(hp::ui::notices_candidates(QCoreApplication::applicationDirPath()));
    const QByteArray bytes = notices.text.toUtf8();
    QJsonObject o;
    o.insert(QStringLiteral("found"), notices.found);
    o.insert(QStringLiteral("source"), QDir::toNativeSeparators(notices.source));
    o.insert(QStringLiteral("bytes"), static_cast<qint64>(bytes.size()));
    o.insert(QStringLiteral("sha256"),
             QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()));
    o.insert(QStringLiteral("aboutNamesSource"),
             notices.found && hp::ui::about_text(notices).contains(QDir::toNativeSeparators(notices.source).toHtmlEscaped()));
    QSaveFile f(out_file);
    const QByteArray json = QJsonDocument(o).toJson();
    if (!f.open(QIODevice::WriteOnly) || f.write(json) != json.size() || !f.commit()) {
        return kExitReport;
    }
    return notices.found ? 0 : kExitNoNotices;
}

bool parse_size(const QString& text, int& w, int& h) {
    const QStringList parts = text.split(QLatin1Char('x'));
    if (parts.size() != 2) {
        return false;
    }
    bool ok1 = false;
    bool ok2 = false;
    w = parts[0].toInt(&ok1);
    h = parts[1].toInt(&ok2);
    return ok1 && ok2 && w >= 200 && h >= 150 && w <= 16384 && h <= 16384;
}

} // namespace

int main(int argc, char* argv[]) {
    // ADR 0013 rule 1: restrict the DLL search before anything else runs.
    if (!hp::platform::win::restrict_dll_search()) {
        std::fputs("handuphase: the DLL search path could not be restricted\n", stderr);
        return kExitDllSearch;
    }
    const double main_uptime = hp::ui::process_uptime_ms();

    // Qt plug-ins are loaded only from the application folder (ADR 0001, ADR 0013 rule 1): the
    // plug-in path variables and -platformpluginpath are removed before Qt reads them, and the
    // library path is the application folder alone.
    std::vector<char*> args = hp::ui::ignore_external_plugin_paths(argc, argv);
    int qt_argc = static_cast<int>(args.size()) - 1;
    const QString app_dir = hp::ui::executable_dir();
    if (!app_dir.isEmpty()) {
        QCoreApplication::setLibraryPaths({app_dir});
    }
    // The Direct3D vertical-blank thread does not deliver update requests to a Qt Quick window
    // embedded in a widget (found with Qt 6.12.1: the dense view stops after its first frame);
    // timer-driven update requests work. The user can still override this.
    if (!qEnvironmentVariableIsSet("QT_D3D_NO_VBLANK_THREAD")) {
        qputenv("QT_D3D_NO_VBLANK_THREAD", "1");
    }
    QCoreApplication::setApplicationName(QStringLiteral("handuPHASE"));
    QCoreApplication::setApplicationVersion(QStringLiteral(HP_VERSION_STRING));
    QApplication app(qt_argc, args.data());
    hp::ui::install_accessibility();

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("handuPHASE music production application (development build)"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption project_opt(QStringLiteral("project"), QStringLiteral("Open a project folder."),
                                         QStringLiteral("folder"));
    const QCommandLineOption tracks_opt(QStringLiteral("tracks"),
                                        QStringLiteral("Tracks of the demonstration session (1-64, default 16)."),
                                        QStringLiteral("n"), QStringLiteral("16"));
    const QCommandLineOption measure_opt(QStringLiteral("measure"),
                                         QStringLiteral("Measure frame times for this many seconds, then exit."),
                                         QStringLiteral("seconds"));
    const QCommandLineOption out_opt(QStringLiteral("out"), QStringLiteral("JSON report of --measure."),
                                     QStringLiteral("file"));
    const QCommandLineOption window_opt(QStringLiteral("window"),
                                        QStringLiteral("Window size in device pixels, for example 1920x1080."),
                                        QStringLiteral("WxH"));
    const QCommandLineOption fullscreen_opt(QStringLiteral("fullscreen"), QStringLiteral("Full-screen window."));
    const QCommandLineOption settings_opt(QStringLiteral("settings-dir"),
                                          QStringLiteral("Folder for the settings, the update state and the layout."),
                                          QStringLiteral("folder"));
    const QCommandLineOption quit_opt(QStringLiteral("quit-after"),
                                      QStringLiteral("Close the window after this many milliseconds."),
                                      QStringLiteral("ms"));
    const QCommandLineOption notices_opt(QStringLiteral("notices-report"),
                                         QStringLiteral("Write which licence notices would be shown, then exit."),
                                         QStringLiteral("file"));
    parser.addOptions({project_opt, tracks_opt, measure_opt, out_opt, window_opt, fullscreen_opt, settings_opt,
                       quit_opt, notices_opt});
    parser.process(app);

    if (parser.isSet(notices_opt)) {
        return write_notices_report(parser.value(notices_opt));
    }
    int quit_after = 0;
    if (parser.isSet(quit_opt)) {
        bool quit_ok = false;
        quit_after = parser.value(quit_opt).toInt(&quit_ok);
        if (!quit_ok || quit_after < 1 || quit_after > 3'600'000) {
            std::fputs("handuphase: --quit-after must be 1..3600000 milliseconds\n", stderr);
            return kExitUsage;
        }
    }
    const QString settings_dir =
        parser.isSet(settings_opt) ? QDir(parser.value(settings_opt)).absolutePath() : hp::ui::AppSettings::defaultFolder();

    bool ok = false;
    const int tracks = parser.value(tracks_opt).toInt(&ok);
    if (!ok || tracks < 1 || tracks > 64) {
        std::fputs("handuphase: --tracks must be 1..64\n", stderr);
        return kExitUsage;
    }
    const bool measure = parser.isSet(measure_opt);
    double seconds = 0.0;
    if (measure) {
        seconds = parser.value(measure_opt).toDouble(&ok);
        if (!ok || seconds < 1.0 || seconds > 600.0 || !parser.isSet(out_opt)) {
            std::fputs("handuphase: --measure needs 1..600 seconds and --out FILE\n", stderr);
            return kExitUsage;
        }
    }
    int win_w = 0;
    int win_h = 0;
    if (parser.isSet(window_opt) && !parse_size(parser.value(window_opt), win_w, win_h)) {
        std::fputs("handuphase: --window must be WxH, for example 1920x1080\n", stderr);
        return kExitUsage;
    }

    hp::ui::MainWindowOptions options;
    if (!measure) {
        options.layout = std::make_shared<hp::ui::LayoutStore>(
            parser.isSet(settings_opt) ? QDir(settings_dir).filePath(QStringLiteral("layout.json"))
                                       : hp::ui::LayoutStore::defaultFile());
        hp::ui::UpdateControllerOptions uo;
        uo.settings_folder = settings_dir;
        // The only place a network probe is created; it is created when the first check starts.
        uo.probe_factory = [] { return hp::platform::win::make_update_probe(); };
        options.update = std::make_shared<hp::ui::UpdateController>(std::move(uo));
    }
    hp::ui::MainWindow window(options);
    if (parser.isSet(project_opt)) {
        const QString error = window.openProject(parser.value(project_opt));
        if (!error.isEmpty()) {
            std::fprintf(stderr, "handuphase: %s\n", error.toLocal8Bit().constData());
            window.setModel(hp::ui::make_demo_model(static_cast<std::uint32_t>(tracks), 60.0));
        }
    } else {
        window.setModel(hp::ui::make_demo_model(static_cast<std::uint32_t>(tracks), 60.0));
    }

    QString mode = QStringLiteral("default");
    if (win_w > 0) {
        // Device pixels to logical pixels at the scale of the primary screen.
        const qreal dpr = QGuiApplication::primaryScreen() != nullptr ? QGuiApplication::primaryScreen()->devicePixelRatio() : 1.0;
        window.resize(static_cast<int>(win_w / dpr), static_cast<int>(win_h / dpr));
        mode = QStringLiteral("%1x%2 device pixels").arg(win_w).arg(win_h);
    } else if (!measure) {
        (void)window.restoreLayout();
    }

    std::unique_ptr<hp::ui::MeasureDriver> driver;
    if (measure) {
        // The timeline gets the space of the mixer, so the dense view covers most of the window.
        if (QDockWidget* mixer = window.dock(QStringLiteral("mixerDock"))) {
            mixer->hide();
        }
        hp::ui::MeasureOptions mo;
        mo.seconds = seconds;
        mo.out = parser.value(out_opt);
        mo.main_uptime_ms = main_uptime;
        mo.window_mode = (parser.isSet(fullscreen_opt) ? QStringLiteral("fullscreen") : mode) +
                         QStringLiteral(", mixer dock hidden");
        driver = std::make_unique<hp::ui::MeasureDriver>(&window, mo);
        driver->start();
    }
    if (parser.isSet(fullscreen_opt)) {
        window.showFullScreen();
    } else {
        window.show();
    }
    if (!measure) {
        // Once start-up has finished (the first event-loop turn after the window is shown).
        QTimer::singleShot(0, &window, &hp::ui::MainWindow::startUpdateServices);
    }
    if (quit_after > 0) {
        QTimer::singleShot(quit_after, &window, &QWidget::close);
    }
    return app.exec();
}
