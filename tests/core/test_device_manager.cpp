// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Device-manager state machine against a scripted fake back end (no hardware): start, device
// removal and return, default-device changes, sample-rate changes, exclusive takeover by another
// application, exclusive refusal with shared fallback, stalls, fatal failures, the manager
// thread, and the engine adapter's timeline handling across restarts.

#include "hp/audio/device_manager.hpp"
#include "hp/audio/engine_callback.hpp"
#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/engine/xrun.hpp"
#include "hp/render/nodes.hpp"
#include "support/fake_backend.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace hp::audio;
using hp::test::CountingCallback;
using hp::test::FakeBackend;

namespace {

bool has_notice(const std::vector<Notice>& notices, NoticeKind kind) {
    return std::any_of(notices.begin(), notices.end(), [kind](const Notice& n) { return n.kind == kind; });
}

const Notice* find_notice(const std::vector<Notice>& notices, NoticeKind kind) {
    for (const Notice& n : notices) {
        if (n.kind == kind) {
            return &n;
        }
    }
    return nullptr;
}

DeviceManagerConfig config_for(const std::string& device = {}, ShareMode mode = ShareMode::Shared) {
    DeviceManagerConfig c;
    c.request.device_id = device;
    c.request.mode = mode;
    c.request.period_frames = 256;
    c.backoff_ms = {0, 50, 200};
    c.poll_ms = 1000;
    return c;
}

} // namespace

TEST_CASE("the manager opens the default device and announces the format before starting", "[audio][manager]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for());
    std::vector<StreamFormat> hooked;
    bool running_in_hook = true;
    manager.set_format_hook([&](const StreamFormat& f) {
        hooked.push_back(f);
        running_in_hook = backend.current != nullptr && backend.current->running();
    });
    CHECK(manager.state() == ManagerState::Stopped);
    manager.start(0);
    REQUIRE(manager.state() == ManagerState::Running);
    CHECK(manager.target_device() == "dev-a");
    REQUIRE(hooked.size() == 1);
    CHECK_FALSE(running_in_hook); // the hook runs before the stream starts
    CHECK(hooked[0].sample_rate == 48000);
    const auto format = manager.format();
    REQUIRE(format.has_value());
    CHECK(format->device_id == "dev-a");
    const std::vector<Notice> notices = manager.take_notices();
    REQUIRE(notices.size() == 1);
    CHECK(notices[0].kind == NoticeKind::Started);
    CHECK(manager.take_notices().empty());

    backend.current->render(256);
    CHECK(callback.calls == 1);
    CHECK(callback.first_blocks == 1);

    manager.stop(10);
    CHECK(manager.state() == ManagerState::Stopped);
    CHECK(backend.streams_alive == 0);
    CHECK_FALSE(manager.format().has_value());
    CHECK(has_notice(manager.take_notices(), NoticeKind::Stopped));
}

TEST_CASE("an unplugged device is reopened when it returns", "[audio][manager][recovery]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-b"));
    manager.start(0);
    REQUIRE(manager.state() == ManagerState::Running);
    (void)manager.take_notices();

    backend.unplug("dev-b");
    manager.pump(100);
    // The loss closes the stream; the first retry (0 ms back-off) runs at once and fails.
    CHECK(manager.state() == ManagerState::Waiting);
    CHECK(backend.streams_alive == 0);
    std::vector<Notice> notices = manager.take_notices();
    CHECK(has_notice(notices, NoticeKind::Lost));
    CHECK(has_notice(notices, NoticeKind::OpenFailed));

    // Back-off: next attempts at +50 ms, then +200 ms, then every poll_ms.
    CHECK(manager.next_retry_ms() == 150);
    manager.pump(149);
    CHECK(backend.requests.size() == 2);
    manager.pump(150);
    CHECK(backend.requests.size() == 3);
    CHECK(manager.next_retry_ms() == 350);
    manager.pump(350);
    CHECK(manager.next_retry_ms() == 1350);

    // Plugging it back in triggers an attempt without waiting for the timer.
    backend.plug_in("dev-b");
    manager.pump(400);
    REQUIRE(manager.state() == ManagerState::Running);
    notices = manager.take_notices();
    const Notice* recovered = find_notice(notices, NoticeKind::Recovered);
    REQUIRE(recovered != nullptr);
    CHECK(recovered->outage_ms == 300);
    CHECK_FALSE(has_notice(notices, NoticeKind::DeviceChanged));
    const ManagerMetrics m = manager.metrics();
    CHECK(m.losses == 1);
    CHECK(m.recoveries == 1);
    CHECK(m.last_outage_ms == 300);
    CHECK(m.device_events >= 2);
}

TEST_CASE("removal of another device is ignored", "[audio][manager][recovery]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    manager.start(0);
    backend.unplug("dev-b");
    manager.pump(10);
    CHECK(manager.state() == ManagerState::Running);
    CHECK(manager.metrics().losses == 0);
}

TEST_CASE("following the default device moves the stream to the new default", "[audio][manager][default]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for()); // empty id: follow the default
    manager.start(0);
    REQUIRE(manager.target_device() == "dev-a");
    (void)manager.take_notices();

    backend.set_default("dev-b");
    manager.pump(20);
    REQUIRE(manager.state() == ManagerState::Running);
    CHECK(manager.target_device() == "dev-b");
    CHECK(manager.format()->device_id == "dev-b");
    const std::vector<Notice> notices = manager.take_notices();
    CHECK(has_notice(notices, NoticeKind::DeviceChanged));
    CHECK(has_notice(notices, NoticeKind::Recovered));
    CHECK(manager.metrics().device_changes == 1);

    // Notifications about unrelated devices change nothing.
    backend.post_device(DeviceEventKind::Added, "unrelated");
    manager.pump(30);
    CHECK(manager.target_device() == "dev-b");
}

TEST_CASE("a fixed device is kept when the default changes", "[audio][manager][default]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    manager.start(0);
    backend.set_default("dev-b");
    manager.pump(20);
    CHECK(manager.target_device() == "dev-a");
    CHECK(manager.metrics().losses == 0);
    CHECK(backend.requests.size() == 1);
}

TEST_CASE("a sample-rate change reopens the stream and reports the new rate", "[audio][manager][rate]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    std::vector<std::uint32_t> hooked_rates;
    manager.set_format_hook([&](const StreamFormat& f) { hooked_rates.push_back(f.sample_rate); });
    manager.start(0);
    (void)manager.take_notices();

    backend.change_rate("dev-a", 44100);
    manager.pump(5);
    REQUIRE(manager.state() == ManagerState::Running);
    CHECK(manager.format()->sample_rate == 44100);
    REQUIRE(hooked_rates.size() == 2);
    CHECK(hooked_rates[1] == 44100);
    const std::vector<Notice> notices = manager.take_notices();
    const Notice* lost = find_notice(notices, NoticeKind::Lost);
    REQUIRE(lost != nullptr);
    CHECK(lost->message == "device format changed");
    const Notice* rate = find_notice(notices, NoticeKind::RateChanged);
    REQUIRE(rate != nullptr);
    CHECK(rate->old_rate == 48000);
    CHECK(rate->new_rate == 44100);

    backend.current->render(64);
    CHECK(callback.last_rate == 44100.0);
}

TEST_CASE("exclusive takeover by another application is recovered by polling", "[audio][manager][takeover]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    manager.start(0);
    (void)manager.take_notices();

    backend.take_exclusive("dev-a");
    manager.pump(1000);
    CHECK(manager.state() == ManagerState::Waiting);
    std::vector<Notice> notices = manager.take_notices();
    const Notice* lost = find_notice(notices, NoticeKind::Lost);
    REQUIRE(lost != nullptr);
    CHECK(lost->message == "another application took the device in exclusive mode");
    const Notice* failed = find_notice(notices, NoticeKind::OpenFailed);
    REQUIRE(failed != nullptr);
    CHECK(failed->message.find("device-in-use") != std::string::npos);

    // Busy is retryable: it never becomes Failed, however long it lasts.
    for (std::uint64_t t = 1000; t <= 20'000; t += 100) {
        manager.pump(t);
        REQUIRE(manager.state() == ManagerState::Waiting);
    }
    // No notification arrives when the other application lets go; the next poll notices.
    backend.release_exclusive("dev-a");
    const std::uint64_t due = manager.next_retry_ms();
    manager.pump(due - 1);
    CHECK(manager.state() == ManagerState::Waiting);
    manager.pump(due);
    REQUIRE(manager.state() == ManagerState::Running);
    notices = manager.take_notices();
    CHECK(has_notice(notices, NoticeKind::Recovered));
    // Only the first failure of the series is announced.
    CHECK_FALSE(has_notice(notices, NoticeKind::OpenFailed));
}

TEST_CASE("a refused exclusive request falls back to shared mode", "[audio][manager][exclusive]") {
    FakeBackend backend;
    backend.device("dev-a").exclusive_allowed = false;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a", ShareMode::Exclusive));
    manager.start(0);
    REQUIRE(manager.state() == ManagerState::Running);
    CHECK(manager.effective_mode() == ShareMode::Shared);
    CHECK(manager.format()->mode == ShareMode::Shared);
    REQUIRE(backend.requests.size() == 2);
    CHECK(backend.requests[0].mode == ShareMode::Exclusive);
    CHECK(backend.requests[1].mode == ShareMode::Shared);
    const std::vector<Notice> notices = manager.take_notices();
    CHECK(has_notice(notices, NoticeKind::SharedFallback));
    CHECK(has_notice(notices, NoticeKind::Started));
}

TEST_CASE("without fallback, repeated configuration errors end in Failed", "[audio][manager][exclusive]") {
    FakeBackend backend;
    backend.device("dev-a").exclusive_allowed = false;
    CountingCallback callback;
    DeviceManagerConfig config = config_for("dev-a", ShareMode::Exclusive);
    config.shared_fallback = false;
    config.max_fatal_failures = 3;
    DeviceManager manager(backend, callback, config);
    manager.start(0);
    CHECK(manager.state() == ManagerState::Waiting);
    manager.pump(50);
    CHECK(manager.state() == ManagerState::Waiting);
    manager.pump(250);
    CHECK(manager.state() == ManagerState::Failed);
    CHECK(backend.requests.size() == 3);
    CHECK(has_notice(manager.take_notices(), NoticeKind::Failed));
    manager.pump(100'000);
    CHECK(backend.requests.size() == 3); // Failed is final until the next start()
}

TEST_CASE("a stalled stream is treated as lost after consecutive stalls", "[audio][manager][stall]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    manager.start(0);
    backend.current->post(StreamEventKind::Stalled);
    manager.pump(10);
    CHECK(manager.state() == ManagerState::Running);
    backend.current->post(StreamEventKind::Stalled);
    manager.pump(20);
    // Lost, then reopened at once (the device itself is fine).
    CHECK(manager.state() == ManagerState::Running);
    CHECK(manager.metrics().losses == 1);
    CHECK(manager.metrics().recoveries == 1);
}

TEST_CASE("stalls separated by rendering are not consecutive", "[audio][manager][stall]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    manager.start(0);
    backend.current->post(StreamEventKind::Stalled);
    manager.pump(10);
    backend.current->render(256); // the stream recovered on its own
    backend.current->post(StreamEventKind::Stalled);
    manager.pump(20);
    CHECK(manager.state() == ManagerState::Running);
    CHECK(manager.metrics().losses == 0);
    backend.current->post(StreamEventKind::Stalled); // no rendering since the previous stall
    manager.pump(30);
    CHECK(manager.metrics().losses == 1);
}

TEST_CASE("a stream that fails to start is retried", "[audio][manager]") {
    FakeBackend backend;
    backend.fail_next_start = true;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    manager.start(0);
    CHECK(manager.state() == ManagerState::Waiting);
    CHECK(backend.streams_alive == 0);
    manager.pump(0);
    CHECK(manager.state() == ManagerState::Running);
}

TEST_CASE("with no default device the manager waits for one", "[audio][manager][default]") {
    FakeBackend backend;
    backend.default_id.clear();
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for());
    manager.start(0);
    CHECK(manager.state() == ManagerState::Waiting);
    backend.set_default("dev-b");
    manager.pump(5);
    CHECK(manager.state() == ManagerState::Running);
    CHECK(manager.target_device() == "dev-b");
}

TEST_CASE("the notice log is bounded", "[audio][manager]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManagerConfig config = config_for("dev-a");
    config.max_notices = 4;
    DeviceManager manager(backend, callback, config);
    manager.start(0);
    for (int i = 0; i < 10; ++i) {
        backend.current->post(StreamEventKind::DeviceLost);
        manager.pump(static_cast<std::uint64_t>(10 * (i + 1)));
    }
    CHECK(manager.take_notices().size() == 4);
    CHECK(manager.metrics().notices_dropped > 0);
}

TEST_CASE("DeviceManagerThread starts, pumps and stops the manager", "[audio][manager][threads]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    {
        DeviceManagerThread thread(manager, 2);
        thread.start();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (manager.state() != ManagerState::Running && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(manager.state() == ManagerState::Running);
        // Unplug and replug from the manager thread; the thread's pump recovers.
        thread.run_on_thread([&] {
            backend.unplug("dev-a");
            backend.plug_in("dev-a");
        });
        const auto recovered_by = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (manager.metrics().recoveries == 0 && std::chrono::steady_clock::now() < recovered_by) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(manager.metrics().recoveries == 1);
        thread.stop();
    }
    CHECK(manager.state() == ManagerState::Stopped);
    CHECK(backend.streams_alive == 0);
}

TEST_CASE("run_on_thread waits for a function that is running when stop is requested", "[audio][manager][threads]") {
    FakeBackend backend;
    CountingCallback callback;
    DeviceManager manager(backend, callback, config_for("dev-a"));
    DeviceManagerThread thread(manager, 2);
    thread.start();
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    std::atomic<bool> returned_early{false};
    std::thread caller([&] {
        thread.run_on_thread([&] {
            started.store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            finished.store(true);
        });
        returned_early.store(!finished.load());
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!started.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const bool was_started = started.load();
    thread.stop(); // while the function runs
    caller.join();
    REQUIRE(was_started);
    CHECK(finished.load());
    CHECK_FALSE(returned_early.load());
}

// ---- engine adapter -----------------------------------------------------------------------------

TEST_CASE("EngineRenderCallback keeps the timeline across restarts and reports them", "[audio][engine]") {
    hp::engine::XrunCounter xruns;
    hp::engine::EngineConfig config;
    config.xrun = &xruns;
    hp::engine::Engine engine(config);
    hp::engine::GraphDesc g;
    g.channels = 2;
    g.max_block = 512;
    g.output = 1;
    g.add_node(1, std::make_shared<hp::render::ImpulseSource>(300, 0.5f), "impulse");
    auto compiled = hp::engine::compile_plan(g);
    REQUIRE(compiled);
    engine.publish(std::move(compiled.plan));

    FakeBackend backend;
    EngineRenderCallback adapter(engine, OutputPolicy::Engine);
    DeviceManager manager(backend, adapter, config_for("dev-a"));
    manager.start(0);
    backend.current->render(256);
    CHECK(adapter.timeline() == 256);
    backend.unplug("dev-a");
    backend.plug_in("dev-a");
    manager.pump(10);
    REQUIRE(manager.state() == ManagerState::Running);
    // The new stream starts at frame 0, the timeline continues at 256.
    backend.current->render(256);
    CHECK(adapter.timeline() == 512);
    CHECK(adapter.restarts() == 1);
    const auto& out = backend.current->last_output();
    CHECK(out[0][300 - 256] == 0.5f);
    const hp::engine::XrunCounts c = xruns.counts();
    CHECK(c.device_discontinuities == 1); // the outage
    CHECK(c.timeline_discontinuities == 0);
    CHECK(c.late_starts == 0);
}

TEST_CASE("OutputPolicy::Silence runs the engine but hands the device silence", "[audio][engine]") {
    hp::engine::Engine engine;
    hp::engine::GraphDesc g;
    g.channels = 2;
    g.max_block = 512;
    g.output = 1;
    g.add_node(1, std::make_shared<hp::render::NoiseSource>(7u), "noise");
    auto compiled = hp::engine::compile_plan(g);
    REQUIRE(compiled);
    engine.publish(std::move(compiled.plan));
    FakeBackend backend;
    EngineRenderCallback adapter(engine, OutputPolicy::Silence);
    DeviceManager manager(backend, adapter, config_for("dev-a"));
    manager.start(0);
    for (int i = 0; i < 8; ++i) {
        backend.current->render(128);
    }
    CHECK(engine.callbacks() == 8);
    CHECK(adapter.blocks() == 8);
    CHECK(backend.current->counters().nonzero_output_blocks == 0);
}
