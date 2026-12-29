// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_audio: device manager. Opens the output stream, watches device and stream events and
// recovers from device trouble, all on one non-real-time thread.
//
// States
//   Stopped  -> start() -> Opening
//   Opening  -> open and start succeed -> Running
//            -> retryable failure (device missing, busy, invalidated) -> Waiting
//            -> non-retryable failure -> Waiting, or Failed after max_fatal_failures in a row
//   Running  -> device removed or disabled, stream lost, session disconnected (format change,
//               exclusive takeover by another application, ...), stalled -> Waiting
//            -> default device changed while following the default -> Opening (new device)
//   Waiting  -> back-off timer, the device reappearing, or a new default device -> Opening
//   any      -> stop() -> Stopped
//
// Retries follow the back-off list, then repeat every poll_ms. Polling matters because some
// recoveries come with no notification at all: another application releasing exclusive use of a
// device is only noticed by trying again.
//
// Requests for exclusive mode that the device refuses (exclusive mode disabled, no exclusive
// format or period) fall back to shared mode when shared_fallback is set, with a SharedFallback
// notice; the fallback lasts until the next start().
//
// Every newly opened stream is announced to the format hook before it starts, while no render
// callback is running, so the owner can prepare the engine for a new sample rate or period off
// the real-time thread (ADR 0002, item 4). The engine keeps its graph and transport across
// recoveries.
//
// Threading: start(), stop() and pump() are called from one thread (the manager thread, see
// DeviceManagerThread). state(), format(), metrics() and take_notices() may be called from any
// thread.

#pragma once

#include "hp/audio/device.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace hp::audio {

enum class ManagerState : std::uint8_t { Stopped = 0, Opening, Running, Waiting, Failed };
[[nodiscard]] const char* to_string(ManagerState state) noexcept;

enum class NoticeKind : std::uint8_t {
    Started = 0,    ///< the first stream after start() is running
    Lost,           ///< the running stream was lost (message says why)
    Recovered,      ///< running again after a loss
    RateChanged,    ///< the new stream runs at a different rate (old_rate -> new_rate)
    DeviceChanged,  ///< the new stream runs on a different device (default device followed)
    SharedFallback, ///< exclusive mode was refused; running in shared mode
    OpenFailed,     ///< an open attempt failed (first of a retry series, and every fatal one)
    Failed,         ///< gave up: the device keeps refusing the configuration
    Stopped,
};
[[nodiscard]] const char* to_string(NoticeKind kind) noexcept;

struct Notice {
    NoticeKind kind = NoticeKind::Started;
    std::uint64_t at_ms = 0;
    std::string device_id;
    std::string message;
    std::uint32_t old_rate = 0;
    std::uint32_t new_rate = 0;
    std::int64_t outage_ms = -1; ///< Recovered: time since the loss
};

struct DeviceManagerConfig {
    StreamRequest request;
    std::vector<std::uint32_t> backoff_ms{0, 50, 200, 500, 1000};
    std::uint32_t poll_ms = 1000;            ///< retry interval after the back-off list
    std::uint32_t max_fatal_failures = 3;    ///< non-retryable failures in a row before Failed
    bool shared_fallback = true;             ///< exclusive refused -> shared mode, with a notice
    std::uint32_t stalls_before_loss = 2;    ///< consecutive Stalled events that count as a loss
    std::size_t max_notices = 256;           ///< older notices are dropped (and counted)
};

struct ManagerMetrics {
    ManagerState state = ManagerState::Stopped;
    std::uint32_t losses = 0;
    std::uint32_t recoveries = 0;
    std::uint32_t open_attempts = 0;
    std::uint32_t open_failures = 0;
    std::uint32_t device_changes = 0;
    std::int64_t last_outage_ms = -1;
    std::uint64_t device_events = 0;
    std::uint64_t stream_events = 0;
    std::uint64_t notices_dropped = 0;
};

class DeviceManager {
public:
    /// Called on the manager thread for every newly opened stream, before it starts.
    using FormatHook = std::function<void(const StreamFormat&)>;

    /// `backend` and `callback` must outlive the manager.
    DeviceManager(IAudioBackend& backend, IRenderCallback& callback, DeviceManagerConfig config);
    /// Closes the stream if one is open.
    ~DeviceManager();
    DeviceManager(const DeviceManager&) = delete;
    DeviceManager& operator=(const DeviceManager&) = delete;
    DeviceManager(DeviceManager&&) = delete;
    DeviceManager& operator=(DeviceManager&&) = delete;

    /// Before start().
    void set_format_hook(FormatHook hook);

    /// Manager thread. Opens the configured device (the first attempt happens immediately).
    void start(std::uint64_t now_ms);
    /// Manager thread. Closes the stream and stops recovering.
    void stop(std::uint64_t now_ms);
    /// Manager thread. Handles queued device and stream events and due retries.
    void pump(std::uint64_t now_ms);

    [[nodiscard]] ManagerState state() const noexcept { return state_.load(std::memory_order_acquire); }
    /// Format of the running stream (empty unless Running).
    [[nodiscard]] std::optional<StreamFormat> format() const;
    [[nodiscard]] ManagerMetrics metrics() const;
    /// Notices since the previous call, oldest first.
    [[nodiscard]] std::vector<Notice> take_notices();
    /// Manager thread. Device the manager is using or trying to open (resolved default included).
    [[nodiscard]] const std::string& target_device() const noexcept { return target_; }
    /// Manager thread. The open stream, if any (for counters).
    [[nodiscard]] IAudioStream* stream() noexcept { return stream_.get(); }
    /// Manager thread. Time of the next scheduled retry (meaningful while Waiting).
    [[nodiscard]] std::uint64_t next_retry_ms() const noexcept { return next_at_; }
    /// Mode currently requested (Shared after a fallback).
    [[nodiscard]] ShareMode effective_mode() const noexcept { return mode_; }

private:
    void attempt(std::uint64_t now_ms, const char* why);
    void on_open_failure(std::uint64_t now_ms, const OpenResult& result);
    void lose(std::uint64_t now_ms, const std::string& reason);
    void close_stream();
    void schedule_retry(std::uint64_t now_ms);
    void set_state(ManagerState state);
    void notify(Notice notice);
    void handle_device_event(std::uint64_t now_ms, const DeviceEvent& event);
    void handle_stream_event(std::uint64_t now_ms, const StreamEvent& event);

    IAudioBackend& backend_;
    IRenderCallback& callback_;
    DeviceManagerConfig config_;
    FormatHook hook_;
    bool follow_default_;

    // Manager thread only.
    std::unique_ptr<IAudioStream> stream_;
    std::string target_;
    ShareMode mode_ = ShareMode::Shared;
    bool started_once_ = false;
    bool recovering_ = false;
    std::uint32_t backoff_index_ = 0;
    std::uint32_t fatal_in_row_ = 0;
    std::uint32_t series_failures_ = 0; ///< failed attempts since the last start, loss or success
    std::uint32_t stalls_ = 0;
    std::uint64_t stall_callbacks_ = 0; ///< stream callback count at the latest stall
    std::uint64_t next_at_ = 0;
    std::uint64_t lost_at_ = 0;
    std::uint32_t last_rate_ = 0;
    std::string last_device_;

    // Shared with readers.
    std::atomic<ManagerState> state_{ManagerState::Stopped};
    mutable std::mutex mutex_;
    std::optional<StreamFormat> format_;
    ManagerMetrics metrics_;
    std::vector<Notice> notices_;
};

/// Runs DeviceManager::pump() on a dedicated non-real-time thread every `tick_ms` milliseconds,
/// using std::chrono::steady_clock milliseconds as the manager's clock.
class DeviceManagerThread {
public:
    explicit DeviceManagerThread(DeviceManager& manager, std::uint32_t tick_ms = 10);
    /// Calls stop().
    ~DeviceManagerThread();
    DeviceManagerThread(const DeviceManagerThread&) = delete;
    DeviceManagerThread& operator=(const DeviceManagerThread&) = delete;
    DeviceManagerThread(DeviceManagerThread&&) = delete;
    DeviceManagerThread& operator=(DeviceManagerThread&&) = delete;

    /// Starts the thread, which calls manager.start() and then pumps.
    void start();
    /// Asks the thread to call manager.stop() and joins it.
    void stop();
    /// Runs `function` on the manager thread at the next tick and waits for it. If stop() is
    /// requested before the thread has started the function, it is not run; once started, the
    /// call always waits for it to finish. Must not be called from the manager thread.
    void run_on_thread(const std::function<void()>& function);

    [[nodiscard]] static std::uint64_t now_ms() noexcept;

private:
    void loop();

    DeviceManager& manager_;
    std::uint32_t tick_ms_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool stop_requested_ = false;
    const std::function<void()>* pending_ = nullptr;
    bool executing_ = false; ///< the thread is running *pending_
    std::uint64_t pending_done_ = 0;
    std::uint64_t pending_seq_ = 0;
};

} // namespace hp::audio
