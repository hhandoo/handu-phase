// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Internal to hp_platform_win: COM helpers and the WASAPI render stream. Windows headers allowed.

#pragma once

#include "hp/audio/device.hpp"
#include "hp/platform/win/wasapi.hpp"
#include "hp/rt/mpsc_queue.hpp"

#include <windows.h>

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace hp::platform::win::detail {

using Microsoft::WRL::ComPtr;

/// CoInitializeEx(COINIT_MULTITHREADED) for a scope. A thread that is already in a
/// single-threaded apartment keeps it (the audio objects used here work from either).
class ComInit {
public:
    ComInit() noexcept : hr_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComInit() {
        if (SUCCEEDED(hr_)) {
            CoUninitialize();
        }
    }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;
    ComInit(ComInit&&) = delete;
    ComInit& operator=(ComInit&&) = delete;
    [[nodiscard]] bool usable() const noexcept { return SUCCEEDED(hr_) || hr_ == RPC_E_CHANGED_MODE; }
    [[nodiscard]] HRESULT result() const noexcept { return hr_; }

private:
    HRESULT hr_;
};

/// Interface and class identifiers. __uuidof is a compiler extension that the COM headers are
/// built around; it is confined to these two helpers so the rest of the code stays pedantic-clean.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"
#endif
template <class T>
[[nodiscard]] inline const IID& iid_of() noexcept {
    return __uuidof(T);
}
[[nodiscard]] inline const CLSID& device_enumerator_clsid() noexcept {
    return __uuidof(MMDeviceEnumerator);
}
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

/// Keeps the process's multithreaded apartment alive for the owner's lifetime, whichever threads
/// create and destroy the owner. Objects holding COM pointers own one of these as their first
/// member, so the apartment outlives the pointers even when no thread has COM initialised.
class MtaUsage {
public:
    MtaUsage() noexcept {
        if (FAILED(CoIncrementMTAUsage(&cookie_))) {
            cookie_ = nullptr;
        }
    }
    ~MtaUsage() {
        if (cookie_ != nullptr) {
            (void)CoDecrementMTAUsage(cookie_);
        }
    }
    MtaUsage(const MtaUsage&) = delete;
    MtaUsage& operator=(const MtaUsage&) = delete;
    MtaUsage(MtaUsage&&) = delete;
    MtaUsage& operator=(MtaUsage&&) = delete;

private:
    CO_MTA_USAGE_COOKIE cookie_ = nullptr;
};

/// Frees a CoTaskMemAlloc'ed pointer at scope exit.
template <class T>
struct CoTaskMemPtr {
    T* p = nullptr;
    CoTaskMemPtr() = default;
    CoTaskMemPtr(const CoTaskMemPtr&) = delete;
    CoTaskMemPtr& operator=(const CoTaskMemPtr&) = delete;
    CoTaskMemPtr(CoTaskMemPtr&&) = delete;
    CoTaskMemPtr& operator=(CoTaskMemPtr&&) = delete;
    ~CoTaskMemPtr() { CoTaskMemFree(p); }
};

[[nodiscard]] std::string to_utf8(const wchar_t* text);
[[nodiscard]] std::wstring from_utf8(const std::string& text);
/// Converts without allocating into a fixed buffer; returns false if it had to truncate.
bool to_utf8_fixed(const wchar_t* text, char* out, std::size_t capacity, std::uint16_t& length) noexcept;

/// Sample format of a mix or device format; empty if it is not one the back end converts.
[[nodiscard]] std::optional<audio::SampleFormat> sample_format_of(const WAVEFORMATEX* format) noexcept;
[[nodiscard]] std::uint32_t channel_mask_of(const WAVEFORMATEX* format) noexcept;
/// WAVEFORMATEXTENSIBLE for a sample format.
[[nodiscard]] WAVEFORMATEXTENSIBLE make_format(audio::SampleFormat format, std::uint32_t rate, std::uint32_t channels,
                                               std::uint32_t channel_mask) noexcept;

/// Activates IAudioClient3 if available (then `client3` is set too), otherwise IAudioClient.
HRESULT activate_client(IMMDevice* device, ComPtr<IAudioClient>& client, ComPtr<IAudioClient3>& client3) noexcept;

class SessionEvents;

/// For tests: called by a session notification after it has passed the gate and before it uses
/// the stream, so a test can hold a notification there while the stream is destroyed. Null
/// otherwise; notifications are not on the audio thread.
inline std::atomic<void (*)()> session_notification_hook{nullptr};

class WasapiStream final : public audio::IAudioStream {
public:
    WasapiStream(const WasapiOptions& options, audio::IRenderCallback& callback);
    ~WasapiStream() override;
    WasapiStream(const WasapiStream&) = delete;
    WasapiStream& operator=(const WasapiStream&) = delete;
    WasapiStream(WasapiStream&&) = delete;
    WasapiStream& operator=(WasapiStream&&) = delete;

    /// Activates and initialises the client for `request` (does not start).
    audio::OpenResult initialize(IMMDevice* device, const audio::StreamRequest& request);
    void set_device_name(std::string name) { format_.device_name = std::move(name); }

    bool start() override;
    void stop() override;
    [[nodiscard]] bool running() const noexcept override { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] const audio::StreamFormat& format() const noexcept override { return format_; }
    bool poll_event(audio::StreamEvent& event) override { return events_.try_pop(event); }
    [[nodiscard]] audio::StreamCounters counters() const noexcept override;

    /// Any thread (audio thread, session-notification thread). Never blocks or allocates.
    void post(audio::StreamEventKind kind, audio::DisconnectReason reason, HRESULT code) noexcept;

    /// The session-notification sink registered by initialize(), or null. For tests, which call
    /// it the way the audio service does.
    [[nodiscard]] IAudioSessionEvents* session_events() const noexcept;

private:
    audio::OpenResult initialize_shared(IMMDevice* device, const audio::StreamRequest& request,
                                        const WAVEFORMATEX* mix, REFERENCE_TIME default_period);
    audio::OpenResult initialize_exclusive(IMMDevice* device, const audio::StreamRequest& request,
                                           const WAVEFORMATEX* mix, REFERENCE_TIME min_period);
    audio::OpenResult finish_initialize(const audio::StreamRequest& request);
    void release() noexcept;
    void render_loop() noexcept;
    void fail(HRESULT hr) noexcept;

    MtaUsage mta_; // first: destroyed after every COM pointer below
    WasapiOptions options_;
    audio::IRenderCallback& callback_;
    audio::StreamFormat format_{};
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioClient3> client3_;
    ComPtr<IAudioRenderClient> render_;
    ComPtr<IAudioSessionControl> session_;
    SessionEvents* session_events_ = nullptr;
    HANDLE buffer_event_ = nullptr;
    HANDLE stop_event_ = nullptr;
    std::uint32_t frame_bytes_ = 0;
    std::uint32_t chunk_frames_ = 0;
    std::uint64_t budget_ticks_ = 0;
    bool initialized_ = false;
    std::thread thread_;
    std::atomic<bool> running_{false};

    // Render-thread state and scratch (allocated by initialize()).
    std::vector<float> scratch_;
    std::vector<float*> rows_;
    std::int64_t stream_frame_ = 0;

    rt::MpscQueue<audio::StreamEvent> events_;
    std::atomic<std::uint64_t> callbacks_{0};
    std::atomic<std::uint64_t> frames_{0};
    std::atomic<std::uint64_t> underruns_{0};
    std::atomic<std::uint64_t> timeouts_{0};
    std::atomic<std::uint64_t> events_dropped_{0};
    std::atomic<std::uint64_t> nonzero_blocks_{0};
    std::atomic<int> mmcss_{-1};
};

} // namespace hp::platform::win::detail
