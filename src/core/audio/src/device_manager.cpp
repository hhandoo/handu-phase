// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/audio/device_manager.hpp"

#include <chrono>
#include <utility>

namespace hp::audio {

const char* to_string(ManagerState state) noexcept {
    switch (state) {
    case ManagerState::Stopped:
        return "stopped";
    case ManagerState::Opening:
        return "opening";
    case ManagerState::Running:
        return "running";
    case ManagerState::Waiting:
        return "waiting";
    case ManagerState::Failed:
        return "failed";
    }
    return "unknown";
}

const char* to_string(NoticeKind kind) noexcept {
    switch (kind) {
    case NoticeKind::Started:
        return "started";
    case NoticeKind::Lost:
        return "lost";
    case NoticeKind::Recovered:
        return "recovered";
    case NoticeKind::RateChanged:
        return "rate-changed";
    case NoticeKind::DeviceChanged:
        return "device-changed";
    case NoticeKind::SharedFallback:
        return "shared-fallback";
    case NoticeKind::OpenFailed:
        return "open-failed";
    case NoticeKind::Failed:
        return "failed";
    case NoticeKind::Stopped:
        return "stopped";
    }
    return "unknown";
}

DeviceManager::DeviceManager(IAudioBackend& backend, IRenderCallback& callback, DeviceManagerConfig config)
    : backend_(backend), callback_(callback), config_(std::move(config)), follow_default_(config_.request.device_id.empty()) {
    if (config_.backoff_ms.empty()) {
        config_.backoff_ms.push_back(0);
    }
    if (config_.max_fatal_failures == 0) {
        config_.max_fatal_failures = 1;
    }
    if (config_.stalls_before_loss == 0) {
        config_.stalls_before_loss = 1;
    }
    mode_ = config_.request.mode;
}

DeviceManager::~DeviceManager() {
    close_stream();
}

void DeviceManager::set_format_hook(FormatHook hook) {
    hook_ = std::move(hook);
}

void DeviceManager::set_state(ManagerState state) {
    state_.store(state, std::memory_order_release);
    const std::lock_guard lock(mutex_);
    metrics_.state = state;
}

void DeviceManager::notify(Notice notice) {
    const std::lock_guard lock(mutex_);
    if (notices_.size() >= config_.max_notices) {
        notices_.erase(notices_.begin());
        ++metrics_.notices_dropped;
    }
    notices_.push_back(std::move(notice));
}

void DeviceManager::close_stream() {
    if (stream_) {
        stream_->stop();
        stream_.reset();
    }
    const std::lock_guard lock(mutex_);
    format_.reset();
}

void DeviceManager::start(std::uint64_t now_ms) {
    close_stream();
    mode_ = config_.request.mode;
    started_once_ = false;
    recovering_ = false;
    backoff_index_ = 0;
    fatal_in_row_ = 0;
    series_failures_ = 0;
    stalls_ = 0;
    last_rate_ = 0;
    last_device_.clear();
    target_ = config_.request.device_id;
    attempt(now_ms, "start");
}

void DeviceManager::stop(std::uint64_t now_ms) {
    const bool was_active = state() != ManagerState::Stopped;
    close_stream();
    recovering_ = false;
    set_state(ManagerState::Stopped);
    if (was_active) {
        notify(Notice{NoticeKind::Stopped, now_ms, target_, "stopped", 0, 0, -1});
    }
}

void DeviceManager::schedule_retry(std::uint64_t now_ms) {
    const std::uint32_t delay =
        backoff_index_ < config_.backoff_ms.size() ? config_.backoff_ms[backoff_index_] : config_.poll_ms;
    if (backoff_index_ < 0xFFFF'FFFFu) {
        ++backoff_index_;
    }
    next_at_ = now_ms + delay;
    set_state(ManagerState::Waiting);
}

void DeviceManager::attempt(std::uint64_t now_ms, const char* why) {
    set_state(ManagerState::Opening);
    close_stream();
    if (follow_default_) {
        target_ = backend_.default_device_id();
    }
    {
        const std::lock_guard lock(mutex_);
        ++metrics_.open_attempts;
    }
    OpenResult result;
    if (target_.empty()) {
        result.error = OpenError::NotFound;
        result.message = std::string("no default output device (") + why + ")";
        on_open_failure(now_ms, result);
        return;
    }
    StreamRequest request = config_.request;
    request.device_id = target_;
    request.mode = mode_;
    std::unique_ptr<IAudioStream> stream;
    result = backend_.open(request, callback_, stream);
    if (result.ok() && !stream) {
        result.error = OpenError::Other;
        result.message = "back end returned no stream";
    }
    if (!result.ok()) {
        on_open_failure(now_ms, result);
        return;
    }
    if (hook_) {
        hook_(stream->format());
    }
    if (!stream->start()) {
        stream.reset();
        OpenResult failed;
        failed.error = OpenError::Other;
        failed.message = "stream did not start";
        on_open_failure(now_ms, failed);
        return;
    }
    stream_ = std::move(stream);
    const StreamFormat& format = stream_->format();
    {
        const std::lock_guard lock(mutex_);
        format_ = format;
    }
    fatal_in_row_ = 0;
    backoff_index_ = 0;
    series_failures_ = 0;
    stalls_ = 0;
    set_state(ManagerState::Running);

    if (!started_once_) {
        notify(Notice{NoticeKind::Started, now_ms, target_, std::string("running (") + why + ")", 0, format.sample_rate, -1});
    } else if (recovering_) {
        const auto outage = static_cast<std::int64_t>(now_ms - lost_at_);
        {
            const std::lock_guard lock(mutex_);
            ++metrics_.recoveries;
            metrics_.last_outage_ms = outage;
        }
        notify(Notice{NoticeKind::Recovered, now_ms, target_, std::string("recovered (") + why + ")", 0,
                      format.sample_rate, outage});
    }
    if (last_rate_ != 0 && format.sample_rate != last_rate_) {
        notify(Notice{NoticeKind::RateChanged, now_ms, target_, "sample rate changed", last_rate_, format.sample_rate, -1});
    }
    if (!last_device_.empty() && last_device_ != target_) {
        {
            const std::lock_guard lock(mutex_);
            ++metrics_.device_changes;
        }
        notify(Notice{NoticeKind::DeviceChanged, now_ms, target_, "now using device " + format.device_name, 0,
                      format.sample_rate, -1});
    }
    started_once_ = true;
    recovering_ = false;
    last_rate_ = format.sample_rate;
    last_device_ = target_;
}

void DeviceManager::on_open_failure(std::uint64_t now_ms, const OpenResult& result) {
    {
        const std::lock_guard lock(mutex_);
        ++metrics_.open_failures;
    }
    ++series_failures_;
    const std::string text = std::string(to_string(result.error)) + ": " + result.message;
    const bool refused_exclusive = result.error == OpenError::ExclusiveNotAllowed ||
                                   result.error == OpenError::UnsupportedFormat ||
                                   result.error == OpenError::InvalidPeriod;
    if (mode_ == ShareMode::Exclusive && config_.shared_fallback && refused_exclusive) {
        mode_ = ShareMode::Shared;
        notify(Notice{NoticeKind::SharedFallback, now_ms, target_, "exclusive mode refused (" + text + "); using shared mode",
                      0, 0, -1});
        attempt(now_ms, "shared fallback");
        return;
    }
    if (is_retryable(result.error)) {
        fatal_in_row_ = 0;
        if (series_failures_ == 1) {
            notify(Notice{NoticeKind::OpenFailed, now_ms, target_, text, 0, 0, -1});
        }
        schedule_retry(now_ms);
        return;
    }
    ++fatal_in_row_;
    notify(Notice{NoticeKind::OpenFailed, now_ms, target_, text, 0, 0, -1});
    if (fatal_in_row_ >= config_.max_fatal_failures) {
        set_state(ManagerState::Failed);
        notify(Notice{NoticeKind::Failed, now_ms, target_, "giving up: " + text, 0, 0, -1});
        return;
    }
    schedule_retry(now_ms);
}

void DeviceManager::lose(std::uint64_t now_ms, const std::string& reason) {
    if (state() != ManagerState::Running) {
        return;
    }
    close_stream();
    {
        const std::lock_guard lock(mutex_);
        ++metrics_.losses;
    }
    recovering_ = true;
    lost_at_ = now_ms;
    backoff_index_ = 0;
    series_failures_ = 0;
    stalls_ = 0;
    notify(Notice{NoticeKind::Lost, now_ms, target_, reason, last_rate_, 0, -1});
    schedule_retry(now_ms);
}

void DeviceManager::handle_device_event(std::uint64_t now_ms, const DeviceEvent& event) {
    const std::string_view id = event.device_id();
    const ManagerState current = state();
    switch (event.kind) {
    case DeviceEventKind::Removed:
        if (id == target_) {
            lose(now_ms, "device removed");
        }
        return;
    case DeviceEventKind::StateChanged:
        if (id != target_) {
            return;
        }
        if (event.state != DeviceState::Active) {
            lose(now_ms, std::string("device ") + to_string(event.state));
        } else if (current == ManagerState::Waiting) {
            next_at_ = now_ms; // try now
        }
        return;
    case DeviceEventKind::Added:
        if (id == target_ && current == ManagerState::Waiting) {
            next_at_ = now_ms;
        }
        return;
    case DeviceEventKind::DefaultChanged:
        if (!follow_default_ || event.flow != Flow::Render || !event.console_role || id.empty() || id == target_) {
            return;
        }
        if (current == ManagerState::Running) {
            // Not a failure: switch to the new default device right away.
            close_stream();
            {
                const std::lock_guard lock(mutex_);
                ++metrics_.losses;
            }
            recovering_ = true;
            lost_at_ = now_ms;
            backoff_index_ = 0;
            series_failures_ = 0;
            notify(Notice{NoticeKind::Lost, now_ms, target_, "default device changed", last_rate_, 0, -1});
            attempt(now_ms, "default device changed");
        } else if (current == ManagerState::Waiting) {
            next_at_ = now_ms;
        }
        return;
    case DeviceEventKind::PropertyChanged:
        // Format changes reach the stream as a disconnect; nothing to do here.
        return;
    }
}

void DeviceManager::handle_stream_event(std::uint64_t now_ms, const StreamEvent& event) {
    switch (event.kind) {
    case StreamEventKind::Started:
    case StreamEventKind::Stopped:
        return;
    case StreamEventKind::Stalled: {
        // Only consecutive stalls count: if the stream rendered anything since the previous
        // stall, that one is forgotten.
        const std::uint64_t callbacks = stream_ ? stream_->counters().callbacks : 0;
        if (stalls_ != 0 && callbacks != stall_callbacks_) {
            stalls_ = 0;
        }
        stall_callbacks_ = callbacks;
        if (++stalls_ >= config_.stalls_before_loss) {
            lose(now_ms, "stream stalled");
        }
        return;
    }
    case StreamEventKind::DeviceLost:
        lose(now_ms, "device lost");
        return;
    case StreamEventKind::Disconnected:
        switch (event.reason) {
        case DisconnectReason::ExclusiveOverride:
            lose(now_ms, "another application took the device in exclusive mode");
            return;
        case DisconnectReason::FormatChanged:
            lose(now_ms, "device format changed");
            return;
        case DisconnectReason::DeviceRemoved:
            lose(now_ms, "device removed");
            return;
        default:
            lose(now_ms, std::string("session disconnected: ") + to_string(event.reason));
            return;
        }
    case StreamEventKind::Error:
        lose(now_ms, "stream error");
        return;
    }
}

void DeviceManager::pump(std::uint64_t now_ms) {
    if (state() == ManagerState::Stopped) {
        // Still drain notifications so that the queue does not fill up while stopped.
        DeviceEvent ignored;
        while (backend_.poll_device_event(ignored)) {
        }
        return;
    }
    DeviceEvent device_event;
    while (backend_.poll_device_event(device_event)) {
        {
            const std::lock_guard lock(mutex_);
            ++metrics_.device_events;
        }
        handle_device_event(now_ms, device_event);
    }
    StreamEvent stream_event;
    while (stream_ && stream_->poll_event(stream_event)) {
        {
            const std::lock_guard lock(mutex_);
            ++metrics_.stream_events;
        }
        handle_stream_event(now_ms, stream_event);
    }
    if (state() == ManagerState::Waiting && now_ms >= next_at_) {
        attempt(now_ms, recovering_ ? "retry after loss" : "retry");
    }
}

std::optional<StreamFormat> DeviceManager::format() const {
    const std::lock_guard lock(mutex_);
    return format_;
}

ManagerMetrics DeviceManager::metrics() const {
    const std::lock_guard lock(mutex_);
    return metrics_;
}

std::vector<Notice> DeviceManager::take_notices() {
    const std::lock_guard lock(mutex_);
    std::vector<Notice> out;
    out.swap(notices_);
    return out;
}

// ---- DeviceManagerThread ------------------------------------------------------------------------

DeviceManagerThread::DeviceManagerThread(DeviceManager& manager, std::uint32_t tick_ms)
    : manager_(manager), tick_ms_(tick_ms == 0 ? 1 : tick_ms) {}

DeviceManagerThread::~DeviceManagerThread() {
    stop();
}

std::uint64_t DeviceManagerThread::now_ms() noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

void DeviceManagerThread::start() {
    if (thread_.joinable()) {
        return;
    }
    {
        const std::lock_guard lock(mutex_);
        stop_requested_ = false;
    }
    thread_ = std::thread([this] { loop(); });
}

void DeviceManagerThread::stop() {
    {
        const std::lock_guard lock(mutex_);
        stop_requested_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void DeviceManagerThread::run_on_thread(const std::function<void()>& function) {
    std::unique_lock lock(mutex_);
    if (!thread_.joinable() || stop_requested_) {
        return;
    }
    cv_.wait(lock, [this] { return pending_ == nullptr || stop_requested_; });
    if (stop_requested_) {
        return;
    }
    pending_ = &function;
    const std::uint64_t seq = ++pending_seq_;
    cv_.notify_all();
    // Wait until the function has run. A stop request ends the wait early only while the function
    // is not executing: returning while the thread still runs it would destroy `function` (often a
    // temporary) under its feet.
    cv_.wait(lock, [&] { return pending_done_ >= seq || (stop_requested_ && !executing_); });
    if (pending_done_ < seq) {
        pending_ = nullptr; // never started: the loop takes no new work once stop is requested
    }
}

void DeviceManagerThread::loop() {
    manager_.start(now_ms());
    std::unique_lock lock(mutex_);
    while (!stop_requested_) {
        if (pending_ != nullptr) {
            const std::function<void()>* function = pending_;
            executing_ = true;
            lock.unlock();
            (*function)();
            lock.lock();
            executing_ = false;
            pending_ = nullptr;
            ++pending_done_;
            cv_.notify_all();
            continue;
        }
        lock.unlock();
        manager_.pump(now_ms());
        lock.lock();
        cv_.wait_for(lock, std::chrono::milliseconds(tick_ms_),
                     [this] { return stop_requested_ || pending_ != nullptr; });
    }
    lock.unlock();
    manager_.stop(now_ms());
    lock.lock();
    pending_ = nullptr;
    cv_.notify_all();
}

} // namespace hp::audio
