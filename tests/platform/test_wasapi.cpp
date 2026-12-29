// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the WASAPI back end.
//
// Safety rules for these tests:
//   * Only digital silence is ever written to a device: the callbacks below write nothing (the
//     back end pre-zeroes every block) and check that the block is still silent.
//   * Exclusive mode is used only when HP_ALLOW_EXCLUSIVE_TEST=1 is set; otherwise those tests
//     skip. Exclusive mode would stop every other sound on the device.
//   * Tests that need an output device skip when there is none (CI runners have none).

#include "hp/audio/device_manager.hpp"
#include "hp/audio/sample_format.hpp"
#include "hp/platform/win/wasapi.hpp"
#include "wasapi_internal.hpp"

#include <windows.h>

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace audio = hp::audio;
namespace win = hp::platform::win;

namespace {

bool exclusive_tests_allowed() {
    wchar_t value[8] = {};
    const DWORD n = GetEnvironmentVariableW(L"HP_ALLOW_EXCLUSIVE_TEST", value, 8);
    return n == 1 && value[0] == L'1';
}

/// Writes nothing and records whether every block it was given was silent.
class SilentCallback final : public audio::IRenderCallback {
public:
    void render(const audio::RenderBlock& block) noexcept override {
        if (!audio::is_digital_silence(block.out, block.channels, block.frames)) {
            not_zeroed.store(true, std::memory_order_relaxed);
        }
        if (block.first_block) {
            first_blocks.fetch_add(1, std::memory_order_relaxed);
        }
        blocks.fetch_add(1, std::memory_order_relaxed);
        frames.fetch_add(block.frames, std::memory_order_relaxed);
        max_frames.store(std::max(max_frames.load(std::memory_order_relaxed), block.frames), std::memory_order_relaxed);
    }
    std::atomic<std::uint64_t> blocks{0};
    std::atomic<std::uint64_t> frames{0};
    std::atomic<std::uint32_t> first_blocks{0};
    std::atomic<std::uint32_t> max_frames{0};
    std::atomic<bool> not_zeroed{false};
};

/// Opens `request`, plays silence for `seconds` and checks the stream's behaviour.
void play_silence(win::WasapiBackend& backend, const audio::StreamRequest& request, double seconds) {
    SilentCallback callback;
    std::unique_ptr<audio::IAudioStream> stream;
    const audio::OpenResult opened = backend.open(request, callback, stream);
    INFO("open: " << audio::to_string(opened.error) << " " << opened.message);
    REQUIRE(opened.ok());
    REQUIRE(stream != nullptr);
    const audio::StreamFormat& f = stream->format();
    INFO("device \"" << f.device_name << "\" " << f.sample_rate << " Hz " << audio::to_string(f.device_format) << " x"
                     << f.device_channels << ", period " << f.period_frames << ", buffer " << f.buffer_frames);
    CHECK(f.mode == request.mode);
    CHECK(f.sample_rate >= 8000);
    CHECK(f.period_frames > 0);
    CHECK(f.buffer_frames >= f.period_frames);
    CHECK(f.max_callback_frames > 0);
    CHECK(f.channels == request.channels);
    CHECK_FALSE(f.device_id.empty());

    REQUIRE(stream->start());
    CHECK(stream->running());
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    stream->stop();
    CHECK_FALSE(stream->running());
    stream->stop(); // a second stop is harmless

    const audio::StreamCounters c = stream->counters();
    CHECK(c.nonzero_output_blocks == 0);
    CHECK_FALSE(callback.not_zeroed.load());
    CHECK(callback.first_blocks.load() == 1);
    CHECK(callback.max_frames.load() <= f.max_callback_frames);
    // The device consumed roughly real time (at least half of it, allowing for start-up).
    const double expected = seconds * f.sample_rate;
    CHECK(static_cast<double>(callback.frames.load()) > 0.5 * expected);
    CHECK(static_cast<double>(callback.frames.load()) < 1.5 * expected + f.buffer_frames);
    CHECK(c.mmcss != -1);

    bool started = false;
    bool stopped = false;
    audio::StreamEvent e;
    while (stream->poll_event(e)) {
        INFO("event " << audio::to_string(e.kind) << " code " << win::hresult_name(e.code));
        CHECK(e.kind != audio::StreamEventKind::DeviceLost);
        CHECK(e.kind != audio::StreamEventKind::Error);
        started = started || e.kind == audio::StreamEventKind::Started;
        stopped = stopped || e.kind == audio::StreamEventKind::Stopped;
    }
    CHECK(started);
    CHECK(stopped);
}

} // namespace

TEST_CASE("HRESULTs are named and classified for the device manager", "[platform][win][wasapi]") {
    CHECK(win::hresult_name(0) == "S_OK");
    CHECK(win::hresult_name(static_cast<std::int32_t>(AUDCLNT_E_DEVICE_INVALIDATED)) == "AUDCLNT_E_DEVICE_INVALIDATED");
    CHECK(win::hresult_name(static_cast<std::int32_t>(0x80001234u)) == "0x80001234");
    using audio::OpenError;
    CHECK(win::classify_open_error(0) == OpenError::None);
    CHECK(win::classify_open_error(static_cast<std::int32_t>(AUDCLNT_E_DEVICE_IN_USE)) == OpenError::DeviceInUse);
    CHECK(win::classify_open_error(static_cast<std::int32_t>(AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED)) ==
          OpenError::ExclusiveNotAllowed);
    CHECK(win::classify_open_error(static_cast<std::int32_t>(AUDCLNT_E_UNSUPPORTED_FORMAT)) ==
          OpenError::UnsupportedFormat);
    CHECK(win::classify_open_error(static_cast<std::int32_t>(AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED)) ==
          OpenError::InvalidPeriod);
    CHECK(win::classify_open_error(static_cast<std::int32_t>(AUDCLNT_E_DEVICE_INVALIDATED)) ==
          OpenError::DeviceInvalidated);
    CHECK(win::classify_open_error(static_cast<std::int32_t>(E_NOTFOUND)) == OpenError::NotFound);
    CHECK(audio::is_retryable(win::classify_open_error(static_cast<std::int32_t>(AUDCLNT_E_DEVICE_IN_USE))));
    CHECK_FALSE(audio::is_retryable(win::classify_open_error(static_cast<std::int32_t>(AUDCLNT_E_UNSUPPORTED_FORMAT))));
}

TEST_CASE("device notifications are copied into the queue without touching any device", "[platform][win][wasapi]") {
    win::WasapiOptions options;
    options.device_event_capacity = 4; // rounded up to a power of two
    win::WasapiBackend backend(options);
    auto* client = static_cast<IMMNotificationClient*>(backend.notification_client_for_test());
    REQUIRE(client != nullptr);
    // Called directly, as the system would call them on its own thread.
    CHECK(client->OnDeviceAdded(L"{0.0.0.00000000}.{test-added}") == S_OK);
    CHECK(client->OnDeviceStateChanged(L"{0.0.0.00000000}.{test-state}", DEVICE_STATE_UNPLUGGED) == S_OK);
    CHECK(client->OnDefaultDeviceChanged(eRender, eConsole, L"{0.0.0.00000000}.{test-default}") == S_OK);
    const std::wstring long_id(400, L'x');
    CHECK(client->OnDeviceRemoved(long_id.c_str()) == S_OK);
    for (int i = 0; i < 4; ++i) {
        (void)client->OnPropertyValueChanged(L"overflow", PROPERTYKEY{});
    }

    // Real notifications may arrive while the test runs; look for ours.
    std::vector<audio::DeviceEvent> seen;
    audio::DeviceEvent e;
    while (backend.poll_device_event(e)) {
        seen.push_back(e);
    }
    const auto find = [&](audio::DeviceEventKind kind) -> const audio::DeviceEvent* {
        for (const auto& s : seen) {
            if (s.kind == kind && (s.device_id().find("test-") != std::string_view::npos || s.id_truncated)) {
                return &s;
            }
        }
        return nullptr;
    };
    const audio::DeviceEvent* added = find(audio::DeviceEventKind::Added);
    REQUIRE(added != nullptr);
    CHECK(added->device_id() == "{0.0.0.00000000}.{test-added}");
    const audio::DeviceEvent* state = find(audio::DeviceEventKind::StateChanged);
    REQUIRE(state != nullptr);
    CHECK(state->state == audio::DeviceState::Unplugged);
    const audio::DeviceEvent* def = find(audio::DeviceEventKind::DefaultChanged);
    REQUIRE(def != nullptr);
    CHECK(def->flow == audio::Flow::Render);
    CHECK(def->console_role);
    const audio::DeviceEvent* removed = find(audio::DeviceEventKind::Removed);
    REQUIRE(removed != nullptr);
    CHECK(removed->id_truncated);
    CHECK(removed->id_length == audio::kMaxDeviceIdBytes);
    // Capacity 4: four of the eight posts were dropped and counted.
    CHECK(seen.size() >= 4);
    CHECK(backend.device_events_dropped() >= 4);
}

TEST_CASE("exclusive requests are refused unless the back end allows them", "[platform][win][wasapi]") {
    win::WasapiBackend backend; // allow_exclusive is off by default
    SilentCallback callback;
    std::unique_ptr<audio::IAudioStream> stream;
    audio::StreamRequest request;
    request.mode = audio::ShareMode::Exclusive;
    const audio::OpenResult r = backend.open(request, callback, stream);
    CHECK(r.error == audio::OpenError::ExclusiveNotAllowed);
    CHECK(stream == nullptr);
}

TEST_CASE("render endpoints are enumerated", "[platform][win][wasapi][device]") {
    win::WasapiBackend backend;
    if (!backend.ok()) {
        SKIP("no audio device enumerator on this system: " << win::hresult_name(backend.init_error()));
    }
    std::vector<audio::DeviceInfo> devices;
    REQUIRE(backend.enumerate(devices));
    if (devices.empty()) {
        SKIP("no render endpoints on this system");
    }
    const std::string default_id = backend.default_device_id();
    int defaults = 0;
    for (const audio::DeviceInfo& d : devices) {
        INFO(d.name << " [" << audio::to_string(d.state) << "] " << d.mix_rate << " Hz x" << d.mix_channels);
        CHECK_FALSE(d.id.empty());
        CHECK(d.flow == audio::Flow::Render);
        if (d.is_default) {
            ++defaults;
            CHECK(d.id == default_id);
        }
        if (d.state == audio::DeviceState::Active && d.mix_rate != 0) {
            CHECK(d.mix_channels > 0);
            if (d.low_latency_shared) {
                CHECK(d.shared_min_frames > 0);
                CHECK(d.shared_max_frames >= d.shared_min_frames);
                CHECK(d.shared_fundamental_frames > 0);
            }
        }
    }
    CHECK(defaults == (default_id.empty() ? 0 : 1));
}

TEST_CASE("a shared-mode stream opens, plays silence for a second and stops", "[platform][win][wasapi][device]") {
    win::WasapiBackend backend;
    if (!backend.ok() || backend.default_device_id().empty()) {
        SKIP("no default output device");
    }
    audio::StreamRequest request;
    request.mode = audio::ShareMode::Shared;
    request.channels = 2;
    play_silence(backend, request, 1.0);
}

TEST_CASE("a shared-mode request at another rate runs at the device rate or converts", "[platform][win][wasapi][device]") {
    win::WasapiBackend backend;
    if (!backend.ok() || backend.default_device_id().empty()) {
        SKIP("no default output device");
    }
    std::vector<audio::DeviceInfo> devices;
    REQUIRE(backend.enumerate(devices));
    std::uint32_t mix_rate = 0;
    for (const auto& d : devices) {
        if (d.is_default) {
            mix_rate = d.mix_rate;
        }
    }
    REQUIRE(mix_rate != 0);
    const std::uint32_t other = mix_rate == 48000 ? 44100 : 48000;
    SilentCallback callback;
    std::unique_ptr<audio::IAudioStream> stream;
    audio::StreamRequest request;
    request.sample_rate = other;
    audio::OpenResult r = backend.open(request, callback, stream);
    REQUIRE(r.ok());
    CHECK(stream->format().sample_rate == mix_rate);
    CHECK_FALSE(stream->format().rate_converted);
    stream.reset();
    request.allow_rate_conversion = true;
    r = backend.open(request, callback, stream);
    INFO(r.message);
    REQUIRE(r.ok());
    CHECK(stream->format().sample_rate == other);
    CHECK(stream->format().rate_converted);
    stream.reset(); // opened but never started: nothing was played
}

TEST_CASE("an exclusive-mode stream negotiates format and period and plays silence", "[platform][win][wasapi][device][exclusive]") {
    if (!exclusive_tests_allowed()) {
        SKIP("exclusive-mode tests need HP_ALLOW_EXCLUSIVE_TEST=1 (they stop all other audio on the device)");
    }
    win::WasapiOptions options;
    options.allow_exclusive = true;
    win::WasapiBackend backend(options);
    if (!backend.ok() || backend.default_device_id().empty()) {
        SKIP("no default output device");
    }
    for (const std::uint32_t rate : {48000u, 44100u}) {
        audio::StreamRequest request;
        request.mode = audio::ShareMode::Exclusive;
        request.sample_rate = rate;
        request.period_frames = 256;
        SilentCallback callback;
        std::unique_ptr<audio::IAudioStream> stream;
        const audio::OpenResult r = backend.open(request, callback, stream);
        if (r.error == audio::OpenError::UnsupportedFormat || r.error == audio::OpenError::ExclusiveNotAllowed ||
            r.error == audio::OpenError::DeviceInUse) {
            WARN("exclusive mode at " << rate << " Hz not available: " << r.message);
            continue;
        }
        stream.reset();
        play_silence(backend, request, 1.0);
    }
}

TEST_CASE("the device manager runs the default device through the WASAPI back end", "[platform][win][wasapi][device]") {
    win::WasapiBackend backend;
    if (!backend.ok() || backend.default_device_id().empty()) {
        SKIP("no default output device");
    }
    SilentCallback callback;
    audio::DeviceManagerConfig config; // shared mode, default device
    audio::DeviceManager manager(backend, callback, config);
    std::vector<audio::StreamFormat> hooked;
    manager.set_format_hook([&](const audio::StreamFormat& f) { hooked.push_back(f); });
    {
        audio::DeviceManagerThread thread(manager, 5);
        thread.start();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (manager.state() != audio::ManagerState::Running && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        REQUIRE(manager.state() == audio::ManagerState::Running);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        audio::StreamCounters counters;
        thread.run_on_thread([&] {
            if (audio::IAudioStream* s = manager.stream()) {
                counters = s->counters();
            }
        });
        CHECK(counters.callbacks > 0);
        CHECK(counters.nonzero_output_blocks == 0);
        thread.stop();
    }
    CHECK(manager.state() == audio::ManagerState::Stopped);
    REQUIRE(hooked.size() >= 1);
    CHECK(callback.blocks.load() > 0);
    CHECK_FALSE(callback.not_zeroed.load());
    const audio::ManagerMetrics m = manager.metrics();
    CHECK(m.open_attempts >= 1);
}

namespace {

// Shared with the notification hook below (a plain function pointer, so no captures).
std::atomic<bool> g_notification_inside{false};
std::atomic<bool> g_destroying{false};
std::atomic<bool> g_notification_done{false};

void hold_notification() {
    g_notification_inside.store(true, std::memory_order_release);
    while (!g_destroying.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    // Long enough for an unguarded destruction to finish first.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    g_notification_done.store(true, std::memory_order_release);
}

} // namespace

TEST_CASE("a session notification never reaches a destroyed stream", "[platform][win][wasapi][device]") {
    win::WasapiBackend backend;
    if (!backend.ok() || backend.default_device_id().empty()) {
        SKIP("no default output device");
    }
    // The stream is opened but never started: nothing is played. A second thread calls
    // OnSessionDisconnected the way the audio service does, holding its own reference to the sink,
    // and is held inside the notification while the stream is destroyed. The destruction must
    // wait for it; otherwise the notification goes on to use the freed stream.
    SilentCallback callback;
    std::unique_ptr<audio::IAudioStream> stream;
    const audio::OpenResult r = backend.open(audio::StreamRequest{}, callback, stream);
    INFO(r.message);
    REQUIRE(r.ok());
    auto* wasapi = dynamic_cast<win::detail::WasapiStream*>(stream.get());
    REQUIRE(wasapi != nullptr);
    IAudioSessionEvents* sink = wasapi->session_events();
    if (sink == nullptr) {
        SKIP("the session does not take notifications");
    }
    sink->AddRef();
    REQUIRE(sink->OnSessionDisconnected(DisconnectReasonDeviceRemoval) == S_OK);
    audio::StreamEvent e;
    REQUIRE(stream->poll_event(e));
    CHECK(e.kind == audio::StreamEventKind::Disconnected);

    g_notification_inside = false;
    g_destroying = false;
    g_notification_done = false;
    win::detail::session_notification_hook.store(&hold_notification);
    std::thread notifier([sink] { (void)sink->OnSessionDisconnected(DisconnectReasonDeviceRemoval); });
    while (!g_notification_inside.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    g_destroying.store(true, std::memory_order_release);
    stream.reset();
    const bool waited = g_notification_done.load(std::memory_order_acquire);
    notifier.join();
    win::detail::session_notification_hook.store(nullptr);
    CHECK(waited);
    // After destruction a notification does nothing.
    CHECK(sink->OnSessionDisconnected(DisconnectReasonDeviceRemoval) == S_OK);
    sink->Release();
}
