// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// A scripted audio back end for device-manager tests: no hardware, no threads. Tests change the
// simulated devices (unplug, default change, rate change, exclusive takeover by "another
// application") and the fake posts the device notifications and stream events a real back end
// would. Not thread-safe: use it from the manager thread only.

#pragma once

#include "hp/audio/device.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace hp::test {

class FakeBackend;

class FakeStream final : public audio::IAudioStream {
public:
    FakeStream(FakeBackend& owner, audio::StreamFormat format, audio::IRenderCallback& callback);
    ~FakeStream() override;
    FakeStream(const FakeStream&) = delete;
    FakeStream& operator=(const FakeStream&) = delete;
    FakeStream(FakeStream&&) = delete;
    FakeStream& operator=(FakeStream&&) = delete;

    bool start() override;
    void stop() override { running_ = false; }
    [[nodiscard]] bool running() const noexcept override { return running_; }
    [[nodiscard]] const audio::StreamFormat& format() const noexcept override { return format_; }
    bool poll_event(audio::StreamEvent& event) override {
        if (events_.empty()) {
            return false;
        }
        event = events_.front();
        events_.pop_front();
        return true;
    }
    [[nodiscard]] audio::StreamCounters counters() const noexcept override { return counters_; }

    void post(audio::StreamEventKind kind, audio::DisconnectReason reason = audio::DisconnectReason::Unknown) {
        audio::StreamEvent e;
        e.kind = kind;
        e.reason = reason;
        events_.push_back(e);
    }

    /// Calls the render callback once, as the audio thread would.
    void render(std::uint32_t frames) {
        if (!running_) {
            return;
        }
        buffers_.assign(format_.channels, std::vector<float>(frames, 0.0f));
        rows_.clear();
        for (auto& b : buffers_) {
            rows_.push_back(b.data());
        }
        audio::RenderBlock block;
        block.out = rows_.data();
        block.channels = format_.channels;
        block.frames = frames;
        block.stream_frame = frame_;
        block.sample_rate = static_cast<double>(format_.sample_rate);
        block.first_block = first_;
        callback_.render(block);
        first_ = false;
        frame_ += frames;
        ++counters_.callbacks;
        counters_.frames += frames;
        for (const auto& b : buffers_) {
            if (std::any_of(b.begin(), b.end(), [](float v) { return v != 0.0f; })) {
                ++counters_.nonzero_output_blocks;
                break;
            }
        }
    }
    [[nodiscard]] const std::vector<std::vector<float>>& last_output() const noexcept { return buffers_; }

private:
    FakeBackend& owner_;
    audio::StreamFormat format_;
    audio::IRenderCallback& callback_;
    bool running_ = false;
    bool first_ = true;
    std::int64_t frame_ = 0;
    std::deque<audio::StreamEvent> events_;
    audio::StreamCounters counters_;
    std::vector<std::vector<float>> buffers_;
    std::vector<float*> rows_;
};

class FakeBackend final : public audio::IAudioBackend {
public:
    struct Device {
        std::string id;
        std::string name;
        bool present = true;
        std::uint32_t rate = 48000;
        bool exclusive_allowed = true;
        bool held_exclusively = false; ///< another application has the device in exclusive mode
    };

    std::vector<Device> devices;
    std::string default_id;
    std::deque<audio::OpenError> scripted_failures; ///< returned by the next open() calls
    bool fail_next_start = false;
    std::vector<audio::StreamRequest> requests;     ///< every open() request, in order
    FakeStream* current = nullptr;                  ///< the open stream, if any
    int streams_alive = 0;

    FakeBackend() {
        devices.push_back(Device{"dev-a", "Device A"});
        devices.push_back(Device{"dev-b", "Device B"});
        default_id = "dev-a";
    }

    Device* find(const std::string& id) {
        for (Device& d : devices) {
            if (d.id == id) {
                return &d;
            }
        }
        return nullptr;
    }

    /// The device with this id; throws if there is none (a mistake in the test).
    Device& device(const std::string& id) {
        Device* d = find(id);
        if (d == nullptr) {
            throw std::out_of_range("FakeBackend: no device " + id);
        }
        return *d;
    }

    [[nodiscard]] std::string_view name() const noexcept override { return "fake"; }

    bool enumerate(std::vector<audio::DeviceInfo>& out) override {
        out.clear();
        for (const Device& d : devices) {
            audio::DeviceInfo info;
            info.id = d.id;
            info.name = d.name;
            info.state = d.present ? audio::DeviceState::Active : audio::DeviceState::NotPresent;
            info.is_default = d.id == default_id;
            info.mix_rate = d.rate;
            info.mix_channels = 2;
            out.push_back(info);
        }
        return true;
    }

    [[nodiscard]] std::string default_device_id() override { return default_id; }

    audio::OpenResult open(const audio::StreamRequest& request, audio::IRenderCallback& callback,
                           std::unique_ptr<audio::IAudioStream>& stream) override {
        requests.push_back(request);
        stream.reset();
        audio::OpenResult r;
        if (!scripted_failures.empty()) {
            r.error = scripted_failures.front();
            scripted_failures.pop_front();
            r.message = "scripted failure";
            return r;
        }
        Device* d = find(request.device_id);
        if (d == nullptr || !d->present) {
            r.error = audio::OpenError::NotFound;
            r.message = "no such device";
            return r;
        }
        if (d->held_exclusively) {
            r.error = audio::OpenError::DeviceInUse;
            r.message = "held exclusively by another application";
            return r;
        }
        if (request.mode == audio::ShareMode::Exclusive && !d->exclusive_allowed) {
            r.error = audio::OpenError::ExclusiveNotAllowed;
            r.message = "exclusive mode not allowed";
            return r;
        }
        audio::StreamFormat f;
        f.device_id = d->id;
        f.device_name = d->name;
        f.mode = request.mode;
        f.sample_rate = request.mode == audio::ShareMode::Exclusive && request.sample_rate != 0 ? request.sample_rate
                                                                                               : d->rate;
        f.channels = request.channels;
        f.device_channels = 2;
        f.period_frames = request.period_frames != 0 ? request.period_frames : 256;
        f.buffer_frames = f.period_frames * 2;
        f.max_callback_frames = f.period_frames;
        f.output_latency_frames = f.buffer_frames;
        stream = std::make_unique<FakeStream>(*this, f, callback);
        r.error = audio::OpenError::None;
        r.format = f;
        return r;
    }

    bool poll_device_event(audio::DeviceEvent& event) override {
        if (events_.empty()) {
            return false;
        }
        event = events_.front();
        events_.pop_front();
        return true;
    }
    [[nodiscard]] std::uint64_t device_events_dropped() const noexcept override { return 0; }

    // ---- scripted device changes ----

    void post_device(audio::DeviceEventKind kind, const std::string& id,
                     audio::DeviceState state = audio::DeviceState::Active) {
        audio::DeviceEvent e;
        e.kind = kind;
        e.state = state;
        e.set_device_id(id);
        events_.push_back(e);
    }

    /// Unplugs a device: the stream on it is invalidated and the system sends notifications.
    void unplug(const std::string& id) {
        device(id).present = false;
        if (current != nullptr && current->format().device_id == id) {
            current->post(audio::StreamEventKind::DeviceLost);
        }
        post_device(audio::DeviceEventKind::StateChanged, id, audio::DeviceState::Unplugged);
    }

    void plug_in(const std::string& id) {
        device(id).present = true;
        post_device(audio::DeviceEventKind::StateChanged, id, audio::DeviceState::Active);
    }

    void set_default(const std::string& id) {
        default_id = id;
        post_device(audio::DeviceEventKind::DefaultChanged, id);
    }

    /// The user changes the device rate in the system settings.
    void change_rate(const std::string& id, std::uint32_t rate) {
        device(id).rate = rate;
        if (current != nullptr && current->format().device_id == id) {
            current->post(audio::StreamEventKind::Disconnected, audio::DisconnectReason::FormatChanged);
        }
        post_device(audio::DeviceEventKind::PropertyChanged, id);
    }

    /// Another application takes the device in exclusive mode.
    void take_exclusive(const std::string& id) {
        device(id).held_exclusively = true;
        if (current != nullptr && current->format().device_id == id) {
            current->post(audio::StreamEventKind::Disconnected, audio::DisconnectReason::ExclusiveOverride);
        }
    }

    /// The other application lets go. No notification: only retrying notices it.
    void release_exclusive(const std::string& id) { device(id).held_exclusively = false; }

private:
    std::deque<audio::DeviceEvent> events_;
};

inline FakeStream::FakeStream(FakeBackend& owner, audio::StreamFormat format, audio::IRenderCallback& callback)
    : owner_(owner), format_(std::move(format)), callback_(callback) {
    ++owner_.streams_alive;
    owner_.current = this;
}

inline FakeStream::~FakeStream() {
    --owner_.streams_alive;
    if (owner_.current == this) {
        owner_.current = nullptr;
    }
}

inline bool FakeStream::start() {
    if (owner_.fail_next_start) {
        owner_.fail_next_start = false;
        return false;
    }
    running_ = true;
    first_ = true;
    return true;
}

/// Render callback that counts calls and remembers the first-block flags.
class CountingCallback final : public audio::IRenderCallback {
public:
    void render(const audio::RenderBlock& block) noexcept override {
        ++calls;
        frames += block.frames;
        if (block.first_block) {
            ++first_blocks;
        }
        last_rate = block.sample_rate;
    }
    int calls = 0;
    int first_blocks = 0;
    std::uint64_t frames = 0;
    double last_rate = 0.0;
};

} // namespace hp::test
