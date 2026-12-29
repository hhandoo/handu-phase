// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_platform_win: WASAPI back end for hp::audio (render streams).
//
// Shared mode uses the low-latency shared-mode client where the system offers it: the period is
// chosen from the engine's fundamental period (see hp::audio::choose_shared_period). If another
// stream has locked the engine period, the locked period is used and StreamFormat::period_locked
// says so. A requested rate other than the device rate runs at the device rate (the device manager
// then reports the rate), unless StreamRequest::allow_rate_conversion asks for system conversion.
//
// Exclusive mode negotiates the format at the requested rate (or the device rate) in the order
// float32, int32, int24-in-32, packed int24, int16, and the period from the request and the
// device minimum, re-aligning it when the device asks for an aligned buffer size. Exclusive mode
// stops all other audio on the device, so it is refused unless WasapiOptions::allow_exclusive is
// set.
//
// Both modes are event driven. The render thread is named "hp-audio-render", joins the MMCSS
// "Pro Audio" task and runs with flush-to-zero on. Before the stream starts, the whole device
// buffer is handed over as silence; every block given to the render callback is zeroed first.
// On a device error the render thread posts a stream event and stops; it never reopens anything.
//
// Device notifications come from an IMMNotificationClient whose methods only copy the event into
// a bounded lock-free queue: they never block, allocate or call back into the audio APIs (which
// is not allowed from inside the notification). The device manager drains the queue on its own
// thread.
//
// Call every method from threads that may use COM; the back end initialises COM (multithreaded
// apartment) on the calling thread for the duration of each call where needed.
//
// This header includes no Windows headers.

#pragma once

#include "hp/audio/device.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hp::platform::win {

struct WasapiOptions {
    /// Exclusive-mode requests fail with OpenError::ExclusiveNotAllowed unless this is set.
    bool allow_exclusive = false;
    bool mmcss = true;                         ///< register the render thread with MMCSS
    const wchar_t* mmcss_task = L"Pro Audio";  ///< must point to static storage
    std::uint32_t wait_timeout_ms = 2000;      ///< event wait before a Stalled event is posted
    std::size_t device_event_capacity = 1024;  ///< notification queue size
    std::size_t stream_event_capacity = 256;
};

class WasapiBackend final : public audio::IAudioBackend {
public:
    /// Not real-time. Creates the device enumerator and registers for notifications. Never throws
    /// for missing audio support: ok() is false and every call fails or returns nothing.
    explicit WasapiBackend(const WasapiOptions& options = {});
    ~WasapiBackend() override;
    WasapiBackend(const WasapiBackend&) = delete;
    WasapiBackend& operator=(const WasapiBackend&) = delete;
    WasapiBackend(WasapiBackend&&) = delete;
    WasapiBackend& operator=(WasapiBackend&&) = delete;

    /// The device enumerator exists.
    [[nodiscard]] bool ok() const noexcept;
    /// HRESULT of enumerator creation (0 if it succeeded).
    [[nodiscard]] std::int32_t init_error() const noexcept;
    /// The notification client is registered with the system.
    [[nodiscard]] bool notifications_registered() const noexcept;

    [[nodiscard]] std::string_view name() const noexcept override { return "wasapi"; }
    bool enumerate(std::vector<audio::DeviceInfo>& out) override;
    [[nodiscard]] std::string default_device_id() override;
    audio::OpenResult open(const audio::StreamRequest& request, audio::IRenderCallback& callback,
                           std::unique_ptr<audio::IAudioStream>& stream) override;
    bool poll_device_event(audio::DeviceEvent& event) override;
    [[nodiscard]] std::uint64_t device_events_dropped() const noexcept override;

    /// Tests: the IMMNotificationClient (as void*) so that its methods can be called as the
    /// system would call them, without changing any device.
    [[nodiscard]] void* notification_client_for_test() noexcept;

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

/// Symbolic name of common audio and COM HRESULTs ("AUDCLNT_E_DEVICE_INVALIDATED", ...) or
/// "0x%08X".
[[nodiscard]] std::string hresult_name(std::int32_t hr);
/// How an HRESULT from opening a stream is reported to the device manager.
[[nodiscard]] audio::OpenError classify_open_error(std::int32_t hr) noexcept;

} // namespace hp::platform::win
