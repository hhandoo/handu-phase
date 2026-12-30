// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests of the UI shell (Qt Test). They run on the offscreen platform (QT_QPA_PLATFORM=offscreen,
// set by ctest) and drive the application's own widgets and objects directly: no operating-system
// input is injected. The engine runs without an audio device.

#include "accessibility.hpp"
#include "block_pacer.hpp"
#include "dense_view.hpp"
#include "engine_runner.hpp"
#include "frame_recorder.hpp"
#include "frame_stats.hpp"
#include "layout_store.hpp"
#include "main_window.hpp"
#include "measure.hpp"
#include "notices.hpp"
#include "qt_inputs.hpp"
#include "quick_items.hpp"
#include "render_list.hpp"
#include "shell_widgets.hpp"
#include "timeline_model.hpp"
#include "update_ui.hpp"

#include "hp/platform/bundle_fs.hpp"
#include "hp/project/bundle.hpp"
#include "hp/project/model.hpp"
#include "hp/update/endpoint.hpp"
#include "hp/update/state.hpp"

#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QDesktopServices>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListView>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>

using namespace hp::ui;

namespace {

/// Every accessible interface below `root` (depth-first, bounded).
void collect(QAccessibleInterface* root, QList<QAccessibleInterface*>& out, int depth = 0) {
    if (root == nullptr || depth > 40) {
        return;
    }
    out << root;
    for (int i = 0; i < root->childCount(); ++i) {
        collect(root->child(i), out, depth + 1);
    }
}

QAccessibleInterface* find_named(const QList<QAccessibleInterface*>& all, const QString& name) {
    for (QAccessibleInterface* a : all) {
        if (a->isValid() && a->text(QAccessible::Name) == name) {
            return a;
        }
    }
    return nullptr;
}

std::unique_ptr<MainWindow> make_window(std::uint32_t tracks, std::shared_ptr<LayoutStore> store = nullptr) {
    MainWindowOptions options;
    options.layout = std::move(store);
    options.run_engine = false;
    auto w = std::make_unique<MainWindow>(options);
    w->setModel(make_demo_model(tracks, 5.0));
    return w;
}

bool write_file(const QString& path, const QByteArray& bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}


/// A probe that answers from memory and counts its requests. It can hold its answer until
/// released, to test what happens while a check is in flight.
class FakeProbe final : public hp::update::IUpdateProbe {
public:
    explicit FakeProbe(std::string body, bool hold = false) : body_(std::move(body)), hold_(hold) {}

    hp::update::ProbeResult fetch_latest_release() override {
        calls.fetch_add(1);
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return !hold_; });
        }
        hp::update::ProbeResult r;
        r.requests = 1;
        r.http_status = 200;
        r.body = body_;
        return r;
    }
    void release() {
        {
            const std::lock_guard lock(mutex_);
            hold_ = false;
        }
        cv_.notify_all();
    }

    std::atomic<int> calls{0};

private:
    std::string body_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool hold_;
};

/// Hands out one shared FakeProbe (the controller owns what the factory returns, so the factory
/// returns a forwarding wrapper).
struct ProbeHandle final : hp::update::IUpdateProbe {
    explicit ProbeHandle(std::shared_ptr<FakeProbe> p) : probe(std::move(p)) {}
    hp::update::ProbeResult fetch_latest_release() override { return probe->fetch_latest_release(); }
    std::shared_ptr<FakeProbe> probe;
};

std::shared_ptr<UpdateController> make_update(const QString& folder, const std::shared_ptr<FakeProbe>& probe,
                                              std::int64_t now = 1'767'052'800) {
    UpdateControllerOptions o;
    o.settings_folder = folder;
    o.probe_factory = [probe]() -> std::unique_ptr<hp::update::IUpdateProbe> {
        return std::make_unique<ProbeHandle>(probe);
    };
    o.current = hp::update::Version{0, 1, 0};
    o.now = [now] { return now; };
    return std::make_shared<UpdateController>(std::move(o));
}

std::unique_ptr<MainWindow> make_update_window(std::shared_ptr<UpdateController> update) {
    MainWindowOptions options;
    options.run_engine = false;
    options.update = std::move(update);
    auto w = std::make_unique<MainWindow>(options);
    w->setModel(make_demo_model(2, 2.0));
    return w;
}

} // namespace

/// Records the addresses the application asks the desktop to open, instead of opening a browser.
class UrlRecorder final : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void handle(const QUrl& url) { urls << url; }
};

namespace {
} // namespace

class UiTests final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();

    void renderListTimeline();
    void renderListCullsLanes();
    void renderListMeters();
    void frameStatistics();
    void placeholderSignalIsDeterministic();

    void engineFeedsMeters();
    void blockPacerCatchesUp();
    void muteAndSoloSilenceTracks();

    void accessibilityTree();
    void faderValueInterface();

    void layoutRoundTrip();
    void layoutCorruptFallsBack();
    void layoutUnknownVersionFallsBack();
    void layoutRejectedStateFallsBack();
    void layoutKeepsOtherScreens();

    void noticesPlaceholderAndFile();
    void openProjectShowsTracks();
    void denseViewScrollAndZoom();
    void denseViewFillsWindow();
    void frameRecorderKeepsNoSamplesOutsideRecording();
    void measureWritesReport();

    void updateSettingsFile();
    void updateQuestionIsNeutral();
    void updateTurnOnRunsOneCheck();
    void updateCheckNowWhileOff();
    void updateSwitchOffHidesResult();
    void aboutBoxNamesPackagedNotices();
    void pluginPathInputsAreIgnored();
    void cleanupTestCase();

private:
    UrlRecorder urls_;
};

void UiTests::initTestCase() {
    QStandardPaths::setTestModeEnabled(true); // never touch the real per-user folders
    install_accessibility();
    QAccessible::setActive(true);
    // No test may open a browser: every web address goes to the recorder.
    QDesktopServices::setUrlHandler(QStringLiteral("https"), &urls_, "handle");
    QDesktopServices::setUrlHandler(QStringLiteral("http"), &urls_, "handle");
}

void UiTests::cleanupTestCase() {
    QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    QDesktopServices::unsetUrlHandler(QStringLiteral("http"));
}

void UiTests::renderListTimeline() {
    const TimelineModel model = make_demo_model(3, 4.0);
    TimelineView view;
    view.width = 400;
    view.height = 300;
    view.dpr = 1.5f;
    view.frames_per_pixel = 100;
    view.playhead = 4800; // 48 logical pixels in
    RenderList list;
    build_timeline(model, view, list);
    QCOMPARE(list.columns.size(), std::size_t{3});
    for (const RlColumns& c : list.columns) {
        QCOMPARE(c.count, 600u); // one column per physical pixel
        QCOMPARE(c.dx, 1.0f / 1.5f);
    }
    QCOMPARE(list.minmax.size(), std::size_t{1800});
    // The waveform columns match a direct peak-cache query.
    std::vector<hp::peaks::MinMax> direct(600);
    model.tracks[1].peaks->query(0.0, 100.0 / 1.5, direct);
    for (std::size_t i = 0; i < direct.size(); ++i) {
        QCOMPARE(list.minmax[list.columns[1].first + i], direct[i]);
    }
    // Playhead in the overlay at x = 48.
    bool playhead = false;
    for (const RlRect& r : list.overlay) {
        playhead = playhead || (r.x == 48.0f && r.h == 300.0f);
    }
    QVERIFY(playhead);
    QCOMPARE(list.vertex_count(), (list.rects.size() + list.overlay.size()) * 6 + 1800 * 2);

    // Rebuilding a steady view does not grow the list.
    const std::size_t capacity = list.minmax.capacity();
    build_timeline(model, view, list);
    QCOMPARE(list.minmax.capacity(), capacity);
}

void UiTests::renderListCullsLanes() {
    const TimelineModel model = make_demo_model(40, 1.0);
    TimelineView view;
    view.width = 200;
    view.height = 20 + 56 * 3; // ruler + three lanes
    view.dpr = 1.0f;
    RenderList list;
    build_timeline(model, view, list);
    QCOMPARE(list.columns.size(), std::size_t{3});
    view.scroll_y = 56 * 10 + 28; // half a lane scrolled
    build_timeline(model, view, list);
    QCOMPARE(list.columns.size(), std::size_t{4});
    QCOMPARE(list.columns.front().rgba, track_colour(10));
}

void UiTests::renderListMeters() {
    const std::vector<float> peak{1.0f, 0.1f, 0.0f};
    const std::vector<float> rms{0.5f, 0.01f, 0.0f};
    MeterView mv;
    mv.width = 16;
    mv.height = 400;
    RenderList list;
    build_meters(peak, rms, mv, list);
    QCOMPARE(list.rects.size(), std::size_t{1 + 3 * 3});
    QCOMPARE(meter_position(1.0f), 1.0f);
    QCOMPARE(meter_position(0.001f), 0.0f);  // -60 dB
    QCOMPARE(meter_position(0.0f), 0.0f);
    QVERIFY(std::abs(meter_position(0.1f) - 2.0f / 3.0f) < 1e-5f); // -20 dB
    // The clipping track is drawn full height in the clip colour.
    const RlRect& clip_bar = list.rects[3];
    QCOMPARE(clip_bar.h, mv.lane_h - 6.0f);
}

void UiTests::frameStatistics() {
    std::vector<double> v;
    for (int i = 1; i <= 100; ++i) {
        v.push_back(static_cast<double>(i));
    }
    v.push_back(250.0);
    v.push_back(std::numeric_limits<double>::quiet_NaN());
    v.push_back(-1.0);
    const FrameStats s = compute_frame_stats(v, 100.0);
    QCOMPARE(s.intervals, std::size_t{101});
    QCOMPARE(s.p50_ms, 51.0);
    QCOMPARE(s.p95_ms, 96.0);
    QCOMPARE(s.p99_ms, 100.0);
    QCOMPARE(s.max_ms, 250.0);
    QCOMPARE(s.stalls, std::size_t{1});
    const FrameStats empty = compute_frame_stats({});
    QCOMPARE(empty.intervals, std::size_t{0});
    QCOMPARE(empty.p99_ms, 0.0);
}

void UiTests::placeholderSignalIsDeterministic() {
    for (std::int64_t f : {0, 1, 1000, 24000, 999999}) {
        QCOMPARE(placeholder_sample(7, f, 24000), placeholder_sample(7, f, 24000));
        QVERIFY(std::abs(placeholder_sample(7, f, 24000)) <= 1.0f);
    }
    QCOMPARE(placeholder_sample(7, -5, 24000), 0.0f);
    const TimelineModel a = make_demo_model(2, 1.0);
    const TimelineModel b = make_demo_model(2, 1.0);
    QCOMPARE(a.tracks[0].peaks->level(0).size(), b.tracks[0].peaks->level(0).size());
    QVERIFY(std::equal(a.tracks[0].peaks->level(0).begin(), a.tracks[0].peaks->level(0).end(),
                       b.tracks[0].peaks->level(0).begin()));
}

void UiTests::engineFeedsMeters() {
    const TimelineModel model = make_demo_model(2, 2.0);
    EngineRunner runner(model, 256);
    QCOMPARE(runner.track_count(), std::size_t{2});
    runner.render_now(40);
    QCOMPARE(runner.position(), std::int64_t{40 * 256});
    const hp::engine::MeterReading r0 = runner.track_meter(0).drain();
    QCOMPARE(r0.blocks, 40u);
    QVERIFY(r0.peak[0] > 0.0f);
    QVERIFY(runner.master_meter().drain().peak[0] > 0.0f);

    // The paced thread renders too.
    runner.set_playing(true);
    runner.start();
    QTRY_VERIFY_WITH_TIMEOUT(runner.callbacks() > 50, 10000);
    runner.stop();
    QVERIFY(runner.track_meter(1).drain().blocks > 0);
}

void UiTests::blockPacerCatchesUp() {
    using clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    // 512 frames at 48 kHz, woken only on a 15.625 ms timer tick (coarser than the period).
    const auto period = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(512.0 / 48000.0));
    BlockPacer<clock> pacer(period, 250ms);
    const clock::time_point t0{};
    pacer.start(t0);
    const auto tick = std::chrono::duration_cast<clock::duration>(15625us);
    std::uint64_t blocks = 0;
    clock::time_point now = t0;
    while (now - t0 < 10s) {
        blocks += pacer.due(now);
        // Sleep until the next deadline, rounded up to the next timer tick.
        const auto wait = pacer.next() - t0;
        now = t0 + ((wait + tick - clock::duration(1)) / tick) * tick;
    }
    // Every block whose deadline has passed was rendered: no time is lost.
    const auto expected = static_cast<std::uint64_t>((now - t0 - tick) / period);
    QVERIFY2(blocks + 2 >= expected && blocks <= expected + 3,
             qPrintable(QStringLiteral("%1 blocks, %2 expected").arg(blocks).arg(expected)));
    QCOMPARE(pacer.dropped(), std::uint64_t{0});
    QCOMPARE(pacer.due(pacer.next() - clock::duration(1)), 0u); // nothing is due before the deadline

    // A long stall (a debugger break) is dropped instead of rendered as a burst.
    const clock::time_point late = pacer.next() + 2s;
    QCOMPARE(pacer.due(late), 1u);
    QCOMPARE(pacer.dropped(), std::uint64_t{1});
    QCOMPARE(pacer.next(), late + period);
}

void UiTests::muteAndSoloSilenceTracks() {
    QCOMPARE(audible_tracks({false, false, false}, {false, true, false}), (std::vector<bool>{false, true, false}));
    QCOMPARE(audible_tracks({false, true}, {false, true}), (std::vector<bool>{false, false}));
    QCOMPARE(audible_tracks({true, false}, {false, false}), (std::vector<bool>{false, true}));

    auto w = make_window(3);
    MixerStrip* s0 = w->strips()[0];
    MixerStrip* s1 = w->strips()[1];
    s1->soloButton()->setChecked(true);
    EngineRunner* e = w->engine();
    QVERIFY(!e->controls(0).audible.load());
    QVERIFY(e->controls(1).audible.load());
    e->render_now(8);
    QCOMPARE(e->track_meter(0).drain().peak[0], 0.0f);
    QVERIFY(e->track_meter(1).drain().peak[0] > 0.0f);
    s1->soloButton()->setChecked(false);
    s0->muteButton()->setChecked(true);
    QVERIFY(!e->controls(0).audible.load());
    QVERIFY(e->controls(2).audible.load());
    s0->fader()->setDecibels(-6.0);
    QVERIFY(std::abs(e->controls(0).gain.load() - 0.501187f) < 1e-4f);
    // The track list reflects the flags.
    const QModelIndex row0 = w->trackList()->model()->index(0, 0);
    QVERIFY(row0.data(Qt::AccessibleDescriptionRole).toString().contains(QStringLiteral("muted")));
}

void UiTests::accessibilityTree() {
    auto w = make_window(3);
    w->show();
    QVERIFY(QTest::qWaitForWindowExposed(w.get()));

    QAccessibleInterface* root = QAccessible::queryAccessibleInterface(w.get());
    QVERIFY(root != nullptr);
    QList<QAccessibleInterface*> all;
    collect(root, all);

    // Transport controls.
    struct Expect {
        QString name;
        bool checkable;
    };
    for (const Expect& e : {Expect{QStringLiteral("Play"), true}, Expect{QStringLiteral("Stop"), false},
                            Expect{QStringLiteral("Record"), true}, Expect{QStringLiteral("Return to start"), false}}) {
        QAccessibleInterface* a = find_named(all, e.name);
        QVERIFY2(a != nullptr, qPrintable(e.name));
        // Qt reports a checkable button as a check box, which is what a screen reader should say.
        QCOMPARE(a->role(), e.checkable ? QAccessible::CheckBox : QAccessible::Button);
        QCOMPARE(bool(a->state().checkable), e.checkable);
        QVERIFY(a->actionInterface() != nullptr);
        QVERIFY(!a->text(QAccessible::Description).isEmpty());
    }
    QAccessibleInterface* record = QAccessible::queryAccessibleInterface(w->transport()->recordButton());
    QVERIFY(!record->state().checked);
    w->transport()->recordButton()->setChecked(true);
    QVERIFY(record->state().checked);

    QAccessibleInterface* position = find_named(all, QStringLiteral("Position"));
    QVERIFY(position != nullptr);
    QCOMPARE(position->role(), QAccessible::StaticText);
    QCOMPARE(position->text(QAccessible::Value), QStringLiteral("00:00.000"));
    w->transport()->position()->setPosition(48000 * 61 + 24000, 48000.0);
    QCOMPARE(position->text(QAccessible::Value), QStringLiteral("01:01.500"));

    // Track list rows carry the track names.
    QAccessibleInterface* list = find_named(all, QStringLiteral("Tracks"));
    QVERIFY(list != nullptr);
    list = QAccessible::queryAccessibleInterface(w->trackList());
    QCOMPARE(list->role(), QAccessible::List);
    QStringList row_names;
    for (int i = 0; i < list->childCount(); ++i) {
        QAccessibleInterface* row = list->child(i);
        if (row != nullptr && row->role() == QAccessible::ListItem) {
            row_names << row->text(QAccessible::Name);
        }
    }
    QCOMPARE(row_names, (QStringList{QStringLiteral("Kick"), QStringLiteral("Snare"), QStringLiteral("Hats")}));

    // Arm, mute and solo toggles of every track, and the faders with their values.
    for (const QString& track : row_names) {
        for (const QString& verb : {QStringLiteral("Arm"), QStringLiteral("Mute"), QStringLiteral("Solo")}) {
            QAccessibleInterface* t = find_named(all, verb + QLatin1Char(' ') + track);
            QVERIFY2(t != nullptr, qPrintable(verb + QLatin1Char(' ') + track));
            QCOMPARE(t->role(), QAccessible::CheckBox);
            QVERIFY(t->state().checkable);
            QVERIFY(!t->state().checked);
        }
        QAccessibleInterface* fader = find_named(all, QStringLiteral("Volume ") + track);
        QVERIFY2(fader != nullptr, qPrintable(track));
        QCOMPARE(fader->role(), QAccessible::Slider);
        QCOMPARE(fader->text(QAccessible::Value), QStringLiteral("0.0 dB"));
        QVERIFY(fader->valueInterface() != nullptr);
    }
    w->strips()[1]->muteButton()->setChecked(true);
    QVERIFY(QAccessible::queryAccessibleInterface(w->strips()[1]->muteButton())->state().checked);
    QVERIFY(find_named(all, QStringLiteral("Volume Master")) != nullptr);

    // The dense view is reachable and named.
    QVERIFY(find_named(all, QStringLiteral("Timeline")) != nullptr);
}

void UiTests::faderValueInterface() {
    Fader fader;
    fader.setAccessibleName(QStringLiteral("Volume Test"));
    QAccessibleInterface* a = QAccessible::queryAccessibleInterface(&fader);
    QVERIFY(a != nullptr);
    QAccessibleValueInterface* v = a->valueInterface();
    QVERIFY(v != nullptr);
    QCOMPARE(v->currentValue().toDouble(), 0.0);
    QCOMPARE(v->minimumValue().toDouble(), -60.0);
    QCOMPARE(v->maximumValue().toDouble(), 6.0);
    fader.setDecibels(-6.0);
    QCOMPARE(a->text(QAccessible::Value), QStringLiteral("-6.0 dB"));
    v->setCurrentValue(-12.5);
    QCOMPARE(fader.value(), -125);
    v->setCurrentValue(-100.0);
    QCOMPARE(a->text(QAccessible::Value), QStringLiteral("-inf dB"));
    QCOMPARE(fader.linearGain(), 0.0f);
    QCOMPARE(Fader::tenthsForGain(1.0), 0);
    QCOMPARE(Fader::tenthsForGain(0.0), Fader::kMinTenths);
    QCOMPARE(Fader::tenthsForGain(100.0), Fader::kMaxTenths);
}

void UiTests::layoutRoundTrip() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto store = std::make_shared<LayoutStore>(dir.filePath(QStringLiteral("sub/layout.json")));
    QByteArray saved_state;
    {
        auto w = make_window(2, store);
        w->show();
        QVERIFY(QTest::qWaitForWindowExposed(w.get()));
        QDockWidget* tracks = w->dock(QStringLiteral("tracksDock"));
        QVERIFY(tracks != nullptr);
        w->addDockWidget(Qt::RightDockWidgetArea, tracks);
        w->dock(QStringLiteral("mixerDock"))->hide();
        w->resize(760, 520); // inside the offscreen platform's 800x600 screen
        QString error;
        QVERIFY2(w->saveLayout(&error), qPrintable(error));
        saved_state = w->saveState(LayoutStore::kDockStateVersion);
    }
    QVERIFY(QFile::exists(store->file()));
    {
        auto w = make_window(2, store);
        QCOMPARE(w->dockWidgetArea(w->dock(QStringLiteral("tracksDock"))), Qt::LeftDockWidgetArea);
        QCOMPARE(w->restoreLayout(), QStringLiteral("restored"));
        QCOMPARE(w->dockWidgetArea(w->dock(QStringLiteral("tracksDock"))), Qt::RightDockWidgetArea);
        QVERIFY(w->dock(QStringLiteral("mixerDock"))->isHidden());
        QCOMPARE(w->size(), QSize(760, 520));
        w->resetLayout();
        QCOMPARE(w->dockWidgetArea(w->dock(QStringLiteral("tracksDock"))), Qt::LeftDockWidgetArea);
        QVERIFY(!w->dock(QStringLiteral("mixerDock"))->isHidden());
    }
    // The file is versioned JSON.
    QFile f(store->file());
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("format")).toString(), QStringLiteral("handuPHASE-layout"));
    QCOMPARE(root.value(QStringLiteral("version")).toInt(), LayoutStore::kFormatVersion);
    QVERIFY(root.value(QStringLiteral("layouts")).toObject().contains(LayoutStore::screenKey()));
    // No temporary file is left next to it.
    QCOMPARE(QDir(QFileInfo(store->file()).absolutePath()).entryList(QDir::Files), QStringList{QStringLiteral("layout.json")});

    // The default location is the per-user application data folder.
    QVERIFY(LayoutStore::defaultFile().endsWith(QStringLiteral("/layout.json")));
    QVERIFY(LayoutStore::defaultFile().startsWith(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)));
}

void UiTests::layoutCorruptFallsBack() {
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("layout.json"));
    auto store = std::make_shared<LayoutStore>(file);
    auto w = make_window(2, store);
    const QByteArray defaults = w->saveState(LayoutStore::kDockStateVersion);
    QCOMPARE(w->restoreLayout(), QStringLiteral("missing"));

    for (const QByteArray& junk : {QByteArray("not json at all"), QByteArray("{\"format\": 3}"), QByteArray("[1,2,3]"),
                                   QByteArray("{\"format\":\"handuPHASE-layout\",\"version\":1,\"layouts\":[]}"),
                                   QByteArray(2 << 20, ' ')}) {
        QVERIFY(write_file(file, junk));
        QCOMPARE(w->restoreLayout(), QStringLiteral("corrupt"));
        QCOMPARE(w->saveState(LayoutStore::kDockStateVersion), defaults);
    }
    // Base64 that does not decode.
    QJsonObject entry{{QStringLiteral("geometry"), QStringLiteral("%%%")}, {QStringLiteral("state"), QStringLiteral("%%%")}};
    QJsonObject layouts{{LayoutStore::screenKey(), entry}};
    QJsonObject root{{QStringLiteral("format"), QStringLiteral("handuPHASE-layout")},
                     {QStringLiteral("version"), 1},
                     {QStringLiteral("layouts"), layouts}};
    QVERIFY(write_file(file, QJsonDocument(root).toJson()));
    QCOMPARE(w->restoreLayout(), QStringLiteral("corrupt"));
    // Saving replaces the damaged file with a valid one.
    QVERIFY(w->saveLayout());
    QCOMPARE(w->restoreLayout(), QStringLiteral("restored"));
}

void UiTests::layoutUnknownVersionFallsBack() {
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("layout.json"));
    auto store = std::make_shared<LayoutStore>(file);
    auto w = make_window(2, store);
    QVERIFY(w->saveLayout());
    QFile f(file);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    for (const QJsonValue& version : {QJsonValue(2), QJsonValue(0), QJsonValue(1.5)}) {
        root.insert(QStringLiteral("version"), version);
        QVERIFY(write_file(file, QJsonDocument(root).toJson()));
        QCOMPARE(w->restoreLayout(), QStringLiteral("unknown_version"));
    }
    root.insert(QStringLiteral("version"), QStringLiteral("1"));
    QVERIFY(write_file(file, QJsonDocument(root).toJson()));
    QCOMPARE(w->restoreLayout(), QStringLiteral("corrupt"));
}

void UiTests::layoutRejectedStateFallsBack() {
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("layout.json"));
    auto store = std::make_shared<LayoutStore>(file);
    auto w = make_window(2, store);
    const QByteArray defaults = w->saveState(LayoutStore::kDockStateVersion);
    QJsonObject entry{{QStringLiteral("geometry"), QString::fromLatin1(QByteArray("garbage").toBase64())},
                      {QStringLiteral("state"), QString::fromLatin1(QByteArray("garbage").toBase64())}};
    QJsonObject root{{QStringLiteral("format"), QStringLiteral("handuPHASE-layout")},
                     {QStringLiteral("version"), 1},
                     {QStringLiteral("layouts"), QJsonObject{{LayoutStore::screenKey(), entry}}}};
    QVERIFY(write_file(file, QJsonDocument(root).toJson()));
    QCOMPARE(w->restoreLayout(), QStringLiteral("rejected"));
    QCOMPARE(w->saveState(LayoutStore::kDockStateVersion), defaults);
    // A dock state of the earlier layout (dock-state version 1, when the timeline was a dock) is
    // refused too.
    QJsonObject old_entry{{QStringLiteral("geometry"), QString::fromLatin1(w->saveGeometry().toBase64())},
                          {QStringLiteral("state"), QString::fromLatin1(w->saveState(1).toBase64())}};
    root.insert(QStringLiteral("layouts"), QJsonObject{{LayoutStore::screenKey(), old_entry}});
    QVERIFY(write_file(file, QJsonDocument(root).toJson()));
    QCOMPARE(w->restoreLayout(), QStringLiteral("rejected"));
    QCOMPARE(w->saveState(LayoutStore::kDockStateVersion), defaults);
    // An entry for another screen configuration is not applied.
    root.insert(QStringLiteral("layouts"), QJsonObject{{QStringLiteral("other-screens"), entry}});
    QVERIFY(write_file(file, QJsonDocument(root).toJson()));
    QCOMPARE(w->restoreLayout(), QStringLiteral("no_entry"));
}

void UiTests::layoutKeepsOtherScreens() {
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("layout.json"));
    QJsonObject other{{QStringLiteral("geometry"), QStringLiteral("")}, {QStringLiteral("state"), QStringLiteral("")}};
    QJsonObject root{{QStringLiteral("format"), QStringLiteral("handuPHASE-layout")},
                     {QStringLiteral("version"), 1},
                     {QStringLiteral("layouts"), QJsonObject{{QStringLiteral("other-screens"), other}}}};
    QVERIFY(write_file(file, QJsonDocument(root).toJson()));
    auto store = std::make_shared<LayoutStore>(file);
    auto w = make_window(1, store);
    QVERIFY(w->saveLayout());
    QFile f(file);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QJsonObject layouts = QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("layouts")).toObject();
    QVERIFY(layouts.contains(QStringLiteral("other-screens")));
    QVERIFY(layouts.contains(LayoutStore::screenKey()));
}

void UiTests::noticesPlaceholderAndFile() {
    QTemporaryDir dir;
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("bin")));
    const QString app_dir = dir.filePath(QStringLiteral("bin"));
    const QStringList candidates = notices_candidates(app_dir);
    QCOMPARE(candidates.size(), 4);
    QCOMPARE(candidates[0], QDir::cleanPath(dir.filePath(QStringLiteral("bin/NOTICES.txt"))));
    QCOMPARE(candidates[1], QDir::cleanPath(dir.filePath(QStringLiteral("share/handuphase/NOTICES.txt"))));
    QCOMPARE(candidates[3], QStringLiteral(":/handuphase/NOTICES.txt"));

    const NoticesText missing = load_notices(candidates.mid(0, 3));
    QVERIFY(!missing.found);
    QCOMPARE(missing.text, notices_placeholder());

    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("share/handuphase")));
    const QByteArray text = "Third-party notices\n\xC3\xA9 UTF-8 text\n";
    QVERIFY(write_file(candidates[1], text));
    const NoticesText found = load_notices(candidates);
    QVERIFY(found.found);
    QCOMPARE(found.source, candidates[1]);
    QCOMPARE(found.text, QString::fromUtf8(text));

    LicenceDialog dialog(found);
    auto* view = dialog.findChild<QPlainTextEdit*>(QStringLiteral("noticesText"));
    QVERIFY(view != nullptr);
    QVERIFY(view->isReadOnly());
    QCOMPARE(view->toPlainText(), QString::fromUtf8(text));
    QVERIFY(about_text().contains(QStringLiteral("GPL-3.0-or-later")));
    QVERIFY(about_text().contains(QString::fromLatin1(qVersion())));
}

void UiTests::openProjectShowsTracks() {
    QTemporaryDir dir;
    const QString folder = dir.filePath(QStringLiteral("song"));
    {
        hp::project::FsStatus status;
        hp::platform::BundleFolderOptions options;
        options.create = true;
        auto fs = hp::platform::open_bundle_folder(std::filesystem::path(folder.toStdWString()), options, status);
        QVERIFY(fs != nullptr);
        QVERIFY(hp::project::create_layout(*fs).ok());
        hp::project::Project p;
        p.id = "proj-1";
        p.name = "Test song";
        for (const char* name : {"Drums", "Bass", "Vox"}) {
            hp::project::Track t;
            t.id = std::string("t-") + name;
            t.name = name;
            t.kind = hp::project::TrackKind::audio;
            p.tracks.push_back(t);
        }
        p.tracks[1].mute = true;
        p.tracks[2].gain = 0.5;
        const hp::project::SaveResult saved = hp::project::save_project(*fs, p);
        QVERIFY2(saved.ok(), saved.issue ? saved.issue->message.c_str() : saved.status.detail.c_str());
    }
    auto w = make_window(1);
    QCOMPARE(w->openProject(folder), QString());
    QCOMPARE(w->trackList()->model()->rowCount(), 3);
    QCOMPARE(w->trackList()->model()->index(2, 0).data().toString(), QStringLiteral("Vox"));
    QCOMPARE(w->strips().size(), std::size_t{3});
    QVERIFY(w->strips()[1]->muteButton()->isChecked());
    QCOMPARE(w->strips()[2]->fader()->value(), Fader::tenthsForGain(0.5));
    QVERIFY(w->windowTitle().startsWith(QStringLiteral("Test song")));
    QVERIFY(!w->openProject(dir.filePath(QStringLiteral("missing"))).isEmpty());
    QCOMPARE(w->trackList()->model()->rowCount(), 3); // unchanged after a failure
}

void UiTests::denseViewScrollAndZoom() {
    auto w = make_window(4);
    w->show();
    QVERIFY(QTest::qWaitForWindowExposed(w.get()));
    DenseView* view = w->denseView();
    QTRY_VERIFY_WITH_TIMEOUT(view->timelineItem()->paintCount() > 0, 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!view->timelineItem()->renderList().columns.empty(), 10000);
    view->setFirstFrame(1000);
    const double fpp = view->framesPerPixel();
    view->scrollByPixels(10);
    QCOMPARE(view->firstFrame(), 1000 + 10 * fpp);
    const double anchor_frame = view->firstFrame() + 50 * fpp;
    view->zoomBy(0.5, 50);
    QCOMPARE(view->framesPerPixel(), fpp * 0.5);
    QVERIFY(std::abs(view->firstFrame() + 50 * view->framesPerPixel() - anchor_frame) < 1e-6);
    view->scrollByPixels(-1e12);
    QCOMPARE(view->firstFrame(), 0.0);
    const std::size_t paints = view->timelineItem()->paintCount();
    view->scrollByPixels(5);
    QTRY_VERIFY_WITH_TIMEOUT(view->timelineItem()->paintCount() > paints, 10000);
    QVERIFY(view->timelineItem()->lastVertexCount() > 0);
}

void UiTests::denseViewFillsWindow() {
    auto w = make_window(4);
    w->resize(700, 480); // inside the offscreen platform's 800x600 screen
    w->show();
    QVERIFY(QTest::qWaitForWindowExposed(w.get()));
    DenseView* view = w->denseView();
    QCOMPARE(w->centralWidget(), static_cast<QWidget*>(view));
    QTRY_VERIFY_WITH_TIMEOUT(view->height() > 0, 10000);
    const QSize before = view->size();
    // The space of a hidden dock goes to the timeline.
    w->dock(QStringLiteral("mixerDock"))->hide();
    QTRY_VERIFY_WITH_TIMEOUT(view->height() > before.height() + 100, 10000);
    // The timeline grows with the window, in both directions.
    const QSize hidden = view->size();
    w->resize(780, 580);
    QTRY_VERIFY_WITH_TIMEOUT(view->width() >= hidden.width() + 70 && view->height() >= hidden.height() + 90, 10000);
}

void UiTests::frameRecorderKeepsNoSamplesOutsideRecording() {
    auto w = make_window(2);
    w->show();
    QVERIFY(QTest::qWaitForWindowExposed(w.get()));
    DenseView* view = w->denseView();
    FrameRecorder& rec = view->recorder();
    const auto present_frames = [&](std::uint64_t count) {
        const std::uint64_t target = rec.framesPresented() + count;
        for (int i = 0; i < 2000 && rec.framesPresented() < target; ++i) {
            view->scrollByPixels(1);
            QTest::qWait(5);
        }
        return rec.framesPresented() >= target;
    };
    QVERIFY(present_frames(5));
    QVERIFY(!rec.recording());
    QVERIFY(rec.intervalsMs().empty());
    QVERIFY(rec.workMs().empty());
    QVERIFY(rec.firstFrameUptimeMs() > 0.0);

    // While recording, at most `capacity` samples of each kind are kept.
    rec.startRecording(3);
    QVERIFY(present_frames(8));
    rec.stopRecording();
    QCOMPARE(rec.intervalsMs().size(), std::size_t{2}); // 3 presents
    QVERIFY(rec.workMs().size() <= 3);
    QVERIFY(rec.renderMs().size() <= 3);
    QVERIFY(rec.samplesDropped() > 0);
    const std::size_t kept = rec.intervalsMs().size();
    QVERIFY(present_frames(3));
    QCOMPARE(rec.intervalsMs().size(), kept);
}

void UiTests::measureWritesReport() {
    QTemporaryDir dir;
    auto w = make_window(4);
    MeasureOptions options;
    options.seconds = 1.0;
    options.warmup_seconds = 0.2;
    options.no_frame_timeout_ms = 3000;
    options.out = dir.filePath(QStringLiteral("frames.json"));
    options.window_mode = QStringLiteral("test");
    MeasureDriver driver(w.get(), options);
    driver.start();
    w->show();
    QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(options.out), 30000);
    QFile f(options.out);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QJsonObject r = QJsonDocument::fromJson(f.readAll()).object();
    for (const char* key : {"qt_version", "qt_scale_factor", "graphics_api", "window", "frame_interval",
                            "stalls_over_threshold", "cold_start", "frames_presented_total"}) {
        QVERIFY2(r.contains(QLatin1String(key)), key);
    }
    const QJsonObject fi = r.value(QStringLiteral("frame_interval")).toObject();
    for (const char* key : {"p50_ms", "p95_ms", "p99_ms", "max_ms", "count"}) {
        QVERIFY2(fi.contains(QLatin1String(key)), key);
    }
    QCOMPARE(r.value(QStringLiteral("tracks")).toInt(), 4);
    QCOMPARE(r.value(QStringLiteral("samples_over_capacity")).toInt(-1), 0);
    QVERIFY(!w->denseView()->recorder().recording());
    QVERIFY(!w->engine()->playing()); // the run stops the transport
}

void UiTests::updateSettingsFile() {
    QTemporaryDir dir;
    const AppSettings settings(dir.filePath(QStringLiteral("cfg")));
    QCOMPARE(settings.loadUpdateChoice(), UpdateChoice::unanswered); // first start
    QVERIFY(!settings.saveUpdateChoice(UpdateChoice::unanswered));
    QVERIFY(settings.saveUpdateChoice(UpdateChoice::on));
    QCOMPARE(settings.loadUpdateChoice(), UpdateChoice::on);
    QVERIFY(settings.saveUpdateChoice(UpdateChoice::off));
    QCOMPARE(settings.loadUpdateChoice(), UpdateChoice::off);

    const QList<QByteArray> damaged = {
        "", "{", "[]", R"({"format":"handuPHASE-settings","version":1})",
        R"({"format":"handuPHASE-settings","version":2,"updateCheck":"on"})",
        R"({"format":"other","version":1,"updateCheck":"on"})",
        R"({"format":"handuPHASE-settings","version":1,"updateCheck":true})",
        R"({"format":"handuPHASE-settings","version":1,"updateCheck":"on","extra":1})",
        QByteArray(R"({"format":"handuPHASE-settings","version":1,"updateCheck":"on"})") +
            QByteArray(AppSettings::kMaxSettingsBytes, ' '),
    };
    for (const QByteArray& bytes : damaged) {
        QVERIFY(write_file(settings.file(), bytes));
        QCOMPARE(settings.loadUpdateChoice(), UpdateChoice::unanswered);
    }
}

void UiTests::updateQuestionIsNeutral() {
    QTemporaryDir dir;
    const QString folder = dir.filePath(QStringLiteral("cfg"));
    auto probe = std::make_shared<FakeProbe>(R"({"tag_name":"v9.0.0"})");
    auto update = make_update(folder, probe);
    QCOMPARE(update->choice(), UpdateChoice::unanswered);
    auto w = make_update_window(update);
    w->show();
    QVERIFY(QTest::qWaitForWindowExposed(w.get()));
    w->startUpdateServices();

    UpdateQuestionDialog* q = w->updateQuestion();
    QVERIFY(q != nullptr);
    QTRY_VERIFY(q->isVisible());
    // Two equal choices, neither one the default or holding the focus.
    const QList<QPushButton*> buttons = q->findChildren<QPushButton*>();
    QCOMPARE(buttons.size(), 2);
    for (QPushButton* b : buttons) {
        QVERIFY(!b->isDefault());
        QVERIFY(!b->autoDefault());
        QVERIFY(!b->hasFocus());
    }
    QCOMPARE(q->turnOnButton()->text(), QStringLiteral("Turn on"));
    QCOMPARE(q->leaveOffButton()->text(), QStringLiteral("Leave off"));
    QVERIFY(q->findChildren<QCheckBox*>().isEmpty());
    QCOMPARE(q->message()->focusPolicy(), Qt::StrongFocus);
    // Nothing is created or sent before an answer.
    QCOMPARE(update->probesCreated(), 0);
    QVERIFY(!QFile::exists(QDir(folder).filePath(QStringLiteral("settings.json"))));

    QTest::mouseClick(q->leaveOffButton(), Qt::LeftButton);
    QTRY_VERIFY(!q->isVisible());
    QCOMPARE(update->choice(), UpdateChoice::off);
    QCOMPARE(AppSettings(folder).loadUpdateChoice(), UpdateChoice::off);
    QTest::qWait(50);
    QCOMPARE(update->probesCreated(), 0);
    QCOMPARE(probe->calls.load(), 0);
    QVERIFY(!update->running());
    QVERIFY(!QFile::exists(QDir(folder).filePath(QString::fromLatin1(hp::update::kStateFileName.data(),
                                                                       hp::update::kStateFileName.size()))));

    // The next start does not ask again and makes no request.
    auto again = make_update(folder, probe);
    auto w2 = make_update_window(again);
    w2->startUpdateServices();
    QVERIFY(w2->updateQuestion() == nullptr);
    QCOMPARE(again->probesCreated(), 0);
}

void UiTests::updateTurnOnRunsOneCheck() {
    QTemporaryDir dir;
    const QString folder = dir.filePath(QStringLiteral("cfg"));
    // The response carries other addresses and text; none of it may be shown or opened.
    auto probe = std::make_shared<FakeProbe>(
        R"({"tag_name":"v9.1.0","html_url":"https://example.invalid/evil","name":"Click here","body":"<a href='https://example.invalid/'>x</a>"})");
    auto update = make_update(folder, probe);
    auto w = make_update_window(update);
    w->show();
    QVERIFY(QTest::qWaitForWindowExposed(w.get()));
    w->startUpdateServices();
    QTRY_VERIFY(w->updateQuestion()->isVisible());
    QSignalSpy finished(update.get(), &UpdateController::checkFinished);
    QTest::mouseClick(w->updateQuestion()->turnOnButton(), Qt::LeftButton);
    QCOMPARE(update->choice(), UpdateChoice::on);
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(probe->calls.load(), 1);
    QCOMPARE(update->probesCreated(), 1);
    QVERIFY(update->lastResult().has_value());
    QCOMPARE(update->lastResult()->outcome, hp::update::Outcome::newer_available);

    QTRY_VERIFY(w->updateNotice()->isVisible());
    const QString notice = w->updateNotice()->findChild<QLabel*>(QStringLiteral("updateNoticeText"))->text();
    QVERIFY(notice.contains(QStringLiteral("v9.1.0")));
    QVERIFY(!notice.contains(QStringLiteral("example")));
    QVERIFY(!notice.contains(QStringLiteral("Click")));
    urls_.urls.clear();
    QTest::mouseClick(w->viewReleaseButton(), Qt::LeftButton);
    QCOMPARE(urls_.urls.size(), 1);
    QCOMPARE(urls_.urls[0].toString(), QStringLiteral("https://github.com/hhandoo/handu-phase/releases/tag/v9.1.0"));

    // Once per start: a second automatic check in this run is refused without a request.
    QVERIFY(!update->startAutomatic() || (update->waitForIdle(), update->lastResult()->outcome ==
                                                                    hp::update::Outcome::not_run));
    update->waitForIdle();
    QCOMPARE(probe->calls.load(), 1);

    // Once a day: the next start within a day makes no request, a start two days later does.
    {
        auto next = make_update(folder, probe, 1'767'052'800 + 3600);
        QVERIFY(next->startAutomatic());
        next->waitForIdle();
        QCOMPARE(next->lastResult()->outcome, hp::update::Outcome::not_run);
        QCOMPARE(next->lastResult()->decision, hp::update::Decision::too_soon);
        QCOMPARE(probe->calls.load(), 1);
    }
    {
        auto later = make_update(folder, probe, 1'767'052'800 + 2 * 86'400);
        QVERIFY(later->startAutomatic());
        later->waitForIdle();
        QCOMPARE(probe->calls.load(), 2);
        QCOMPARE(later->lastResult()->outcome, hp::update::Outcome::newer_available);
    }
}

void UiTests::updateCheckNowWhileOff() {
    QTemporaryDir dir;
    const QString folder = dir.filePath(QStringLiteral("cfg"));
    QVERIFY(AppSettings(folder).saveUpdateChoice(UpdateChoice::off));
    auto probe = std::make_shared<FakeProbe>(R"({"tag_name":"v0.1.0"})");
    auto update = make_update(folder, probe);
    auto w = make_update_window(update);
    w->startUpdateServices();
    QVERIFY(w->updateQuestion() == nullptr);
    QVERIFY(!update->startAutomatic());
    QCOMPARE(update->probesCreated(), 0);

    w->showSettings();
    SettingsDialog* s = w->settingsDialog();
    QVERIFY(s != nullptr);
    QVERIFY(!s->updateSwitch()->isChecked());

    // "Open releases page" opens the fixed address in the browser and sends nothing.
    urls_.urls.clear();
    QTest::mouseClick(s->releasesButton(), Qt::LeftButton);
    QCOMPARE(urls_.urls.size(), 1);
    QCOMPARE(urls_.urls[0].toString(), QStringLiteral("https://github.com/hhandoo/handu-phase/releases"));
    QCOMPARE(update->probesCreated(), 0);
    QCOMPARE(probe->calls.load(), 0);

    // "Check now" sends one request even though automatic checks are off.
    QSignalSpy finished(update.get(), &UpdateController::checkFinished);
    QTest::mouseClick(s->checkNowButton(), Qt::LeftButton);
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished[0][0].toBool(), true);
    QCOMPARE(probe->calls.load(), 1);
    QCOMPARE(update->lastResult()->outcome, hp::update::Outcome::up_to_date);
    QVERIFY(s->status()->text().contains(QStringLiteral("up to date")));
    QVERIFY(!s->viewReleaseButton()->isVisible());
    QVERIFY(!w->updateNotice()->isVisible());
    QVERIFY(s->checkNowButton()->isEnabled());
    QCOMPARE(update->choice(), UpdateChoice::off);
}

void UiTests::updateSwitchOffHidesResult() {
    QTemporaryDir dir;
    const QString folder = dir.filePath(QStringLiteral("cfg"));
    QVERIFY(AppSettings(folder).saveUpdateChoice(UpdateChoice::on));
    auto probe = std::make_shared<FakeProbe>(R"({"tag_name":"v9.0.0"})", /*hold=*/true);
    auto update = make_update(folder, probe);
    auto w = make_update_window(update);
    w->showSettings();
    SettingsDialog* s = w->settingsDialog();
    QVERIFY(s->updateSwitch()->isChecked());
    QSignalSpy finished(update.get(), &UpdateController::checkFinished);
    w->startUpdateServices(); // answered before: the automatic check starts
    QTRY_COMPARE(probe->calls.load(), 1);
    QVERIFY(update->running());

    // Turning the switch off takes effect at once: stored, and the result in flight is not shown.
    s->updateSwitch()->setChecked(false);
    QCOMPARE(update->choice(), UpdateChoice::off);
    QCOMPARE(AppSettings(folder).loadUpdateChoice(), UpdateChoice::off);
    probe->release();
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(finished[0][0].toBool(), false);
    QVERIFY(!w->updateNotice()->isVisible());
    update->waitForIdle();
    QVERIFY(!update->startAutomatic());
    QCOMPARE(probe->calls.load(), 1);
}

void UiTests::aboutBoxNamesPackagedNotices() {
    // The curated package puts NOTICES.txt next to the executable; it is the first candidate.
    QTemporaryDir dir;
    const QStringList candidates = notices_candidates(dir.path());
    QCOMPARE(candidates[0], QDir::cleanPath(dir.filePath(QStringLiteral("NOTICES.txt"))));
    const QByteArray text = "handuPHASE third-party notices\nQt 6 LGPL-3.0\n";
    QVERIFY(write_file(candidates[0], text));
    const NoticesText notices = load_notices(candidates);
    QVERIFY(notices.found);
    QCOMPARE(notices.source, candidates[0]);

    bool licences_shown = false;
    QMessageBox* box = make_about_box(nullptr, notices, [&] { licences_shown = true; });
    QVERIFY(box->text().contains(QDir::toNativeSeparators(candidates[0]).toHtmlEscaped()));
    QVERIFY(box->text().contains(QStringLiteral("GPL-3.0-or-later")));
    auto* button = box->findChild<QPushButton*>(QStringLiteral("aboutLicencesButton"));
    QVERIFY(button != nullptr);
    button->click();
    QVERIFY(licences_shown);
    delete box;

    const NoticesText missing = load_notices({dir.filePath(QStringLiteral("none.txt"))});
    QVERIFY(about_text(missing).contains(QStringLiteral("was not found")));
}

void UiTests::pluginPathInputsAreIgnored() {
    // ADR 0001 / ADR 0013 rule 1: no environment variable or argument adds a plug-in folder.
    for (const char* name : kIgnoredPluginPathVariables) {
        QVERIFY(qputenv(name, QByteArrayLiteral("C:/elsewhere")));
    }
    std::string a0 = "handuphase";
    std::string a1 = "-platform";
    std::string a2 = "offscreen";
    std::string a3 = "-platformpluginpath";
    std::string a4 = "C:/elsewhere/a";
    std::string a5 = "--platformpluginpath";
    std::string a6 = "C:/elsewhere/b";
    std::string a7 = "-platformpluginpath=C:/elsewhere/c";
    std::string a8 = "--tracks";
    std::string a9 = "8";
    std::string a10 = "-platformpluginpath"; // last, without a value
    char* argv[] = {a0.data(), a1.data(), a2.data(), a3.data(), a4.data(), a5.data(),
                    a6.data(), a7.data(), a8.data(), a9.data(), a10.data(), nullptr};
    const std::vector<char*> kept = ignore_external_plugin_paths(11, argv);
    QCOMPARE(kept.size(), std::size_t{6});
    QCOMPARE(kept[0], argv[0]);
    QCOMPARE(kept[1], argv[1]); // the platform name still chooses among the packaged plug-ins
    QCOMPARE(kept[2], argv[2]);
    QCOMPARE(kept[3], argv[8]);
    QCOMPARE(kept[4], argv[9]);
    QCOMPARE(kept[5], static_cast<char*>(nullptr));
    for (const char* name : kIgnoredPluginPathVariables) {
        QVERIFY2(!qEnvironmentVariableIsSet(name), name);
    }
    // The program name is never taken for an option.
    std::string only = "-platformpluginpath";
    char* argv2[] = {only.data(), nullptr};
    QCOMPARE(ignore_external_plugin_paths(1, argv2).size(), std::size_t{2});
}

QTEST_MAIN(UiTests)
#include "test_ui.moc"
