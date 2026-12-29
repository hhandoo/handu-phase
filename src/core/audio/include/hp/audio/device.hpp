// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_audio: the audio device back-end interface.
//
// A back end (WASAPI on Windows; a fake one in the tests) implements IAudioBackend. The device
// manager (device_manager.hpp) drives it from one non-real-time thread; only the render callback
// runs on the back end's real-time audio thread.
//
// Threads and hand-over
//   * IAudioBackend and IAudioStream methods are called from the manager thread only.
//   * IRenderCallback::render() is called on the back end's audio thread.
//   * Device notifications (added, removed, state, default and property changes) arrive on
//     operating-system threads. The back end copies each one into a fixed-size DeviceEvent and
//     pushes it into a bounded lock-free queue; poll_device_event() drains it on the manager
//     thread. Stream events (device lost, session disconnected, stalled, error) take the same
//     route through IAudioStream::poll_event(). Nothing is ever delivered to the render callback,
//     and the audio thread never reopens anything itself.
//
// Silence. The back end zeroes every output block before render() is called, so a callback that
// writes nothing produces digital silence. Before a stream starts, its device buffer is filled
// with silence.
//
// Core library: C++20 standard library only.

#pragma once

#include "hp/audio/sample_format.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace hp::audio {

enum class ShareMode : std::uint8_t {
    Shared = 0,    ///< mixed with other applications by the system audio engine
    Exclusive = 1, ///< the device is opened for this application only
};
[[nodiscard]] const char* to_string(ShareMode mode) noexcept;

enum class Flow : std::uint8_t { Render = 0, Capture = 1 };

enum class DeviceState : std::uint8_t {
    Active = 0,
    Disabled = 1,
    NotPresent = 2,
    Unplugged = 3,
};
[[nodiscard]] const char* to_string(DeviceState state) noexcept;

/// One endpoint as reported by enumeration.
struct DeviceInfo {
    std::string id;   ///< stable endpoint id (UTF-8); kept in user settings, never in projects
    std::string name; ///< friendly name (UTF-8)
    Flow flow = Flow::Render;
    DeviceState state = DeviceState::Active;
    bool is_default = false;               ///< default render device for the console role
    std::uint32_t mix_rate = 0;            ///< shared-mode engine rate
    std::uint32_t mix_channels = 0;
    SampleFormat mix_format = SampleFormat::Float32;
    std::uint32_t default_period_frames = 0;
    std::uint32_t min_period_frames = 0;   ///< smallest exclusive-mode period
    bool low_latency_shared = false;       ///< shared mode can choose its period
    std::uint32_t shared_min_frames = 0;
    std::uint32_t shared_max_frames = 0;
    std::uint32_t shared_fundamental_frames = 0;
};

struct StreamRequest {
    std::string device_id;                ///< empty: the default render device
    ShareMode mode = ShareMode::Shared;
    std::uint32_t sample_rate = 0;        ///< 0: the device's current rate
    std::uint32_t period_frames = 0;      ///< 0: the smallest period the device offers
    std::uint32_t channels = 2;           ///< engine channels (the device may have more or fewer)
    /// Shared mode only: when sample_rate differs from the device rate, ask the system to convert
    /// (at the cost of the low-latency path). Otherwise the stream runs at the device rate and
    /// StreamFormat::sample_rate says so.
    bool allow_rate_conversion = false;
};

/// What an open stream actually runs with.
struct StreamFormat {
    std::string device_id;
    std::string device_name;
    ShareMode mode = ShareMode::Shared;
    SampleFormat device_format = SampleFormat::Float32;
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;           ///< engine channels
    std::uint32_t device_channels = 0;
    std::uint32_t period_frames = 0;      ///< frames per device period (event)
    std::uint32_t buffer_frames = 0;      ///< device buffer size
    std::uint32_t max_callback_frames = 0; ///< largest frames value render() is called with
    std::uint32_t output_latency_frames = 0; ///< reported by the device; a hint (see latency.hpp)
    bool period_locked = false;   ///< shared mode: another stream fixed the period; it was used
    bool aligned_retry = false;   ///< exclusive mode: the period was re-aligned by the device
    bool rate_converted = false;  ///< shared mode: the system converts from sample_rate
};

enum class OpenError : std::uint8_t {
    None = 0,
    NotFound,            ///< no such device, or no default device
    DeviceInUse,         ///< another application holds the device in exclusive mode
    ExclusiveNotAllowed, ///< exclusive mode is disabled for this device
    UnsupportedFormat,   ///< no acceptable rate/format combination
    InvalidPeriod,       ///< the requested period cannot be used
    DeviceInvalidated,   ///< the device went away while it was being opened
    Other,
};
[[nodiscard]] const char* to_string(OpenError error) noexcept;
/// Whether waiting and trying again can help (device busy, missing, invalidated).
[[nodiscard]] bool is_retryable(OpenError error) noexcept;

struct OpenResult {
    OpenError error = OpenError::Other;
    std::int32_t code = 0; ///< back-end specific code (HRESULT on Windows)
    std::string message;   ///< which step failed, for logs
    StreamFormat format;   ///< valid when ok()
    [[nodiscard]] bool ok() const noexcept { return error == OpenError::None; }
};

/// One render call on the audio thread.
struct RenderBlock {
    float* const* out = nullptr;     ///< `channels` planar rows of `frames` samples, pre-zeroed
    std::uint32_t channels = 0;
    std::uint32_t frames = 0;
    std::int64_t stream_frame = 0;   ///< frames rendered by this stream before this block
    double sample_rate = 0.0;
    std::uint64_t wake_ticks = 0;    ///< clock at audio-thread wake-up (0 if not measured)
    std::uint64_t budget_ticks = 0;  ///< time after wake_ticks by which this block is due, same clock
    bool first_block = false;        ///< first block since start()
    bool device_underrun = false;    ///< the device ran out of data since the previous block
};

class IRenderCallback {
public:
    IRenderCallback() = default;
    virtual ~IRenderCallback() = default;
    IRenderCallback(const IRenderCallback&) = delete;
    IRenderCallback& operator=(const IRenderCallback&) = delete;
    IRenderCallback(IRenderCallback&&) = delete;
    IRenderCallback& operator=(IRenderCallback&&) = delete;

    /// Real-time. Writes block.out (or leaves it silent). Must not allocate, lock, wait or throw.
    virtual void render(const RenderBlock& block) noexcept = 0;
};

enum class DisconnectReason : std::uint8_t {
    Unknown = 0,
    DeviceRemoved,
    FormatChanged,     ///< the device's rate or format was changed in the system settings
    ExclusiveOverride, ///< another application took the device in exclusive mode
    ServerShutdown,
    SessionLogoff,
    SessionDisconnected,
};
[[nodiscard]] const char* to_string(DisconnectReason reason) noexcept;

enum class StreamEventKind : std::uint8_t {
    Started = 0,
    DeviceLost,   ///< the device was invalidated; the audio thread has stopped
    Disconnected, ///< the session was disconnected (see reason); the stream must be reopened
    Stalled,      ///< no device event within the wait timeout
    Error,        ///< another failure on the audio thread; the audio thread has stopped
    Stopped,
};
[[nodiscard]] const char* to_string(StreamEventKind kind) noexcept;

/// Fixed size and trivially copyable, so the audio thread can post it without allocating.
struct StreamEvent {
    StreamEventKind kind = StreamEventKind::Started;
    DisconnectReason reason = DisconnectReason::Unknown;
    std::int32_t code = 0;
    std::uint64_t ticks = 0;
};

struct StreamCounters {
    std::uint64_t callbacks = 0;
    std::uint64_t frames = 0;
    std::uint64_t underruns = 0;       ///< device buffer found empty
    std::uint64_t wait_timeouts = 0;
    std::uint64_t events_dropped = 0;
    std::uint64_t nonzero_output_blocks = 0; ///< blocks in which the callback wrote non-silence
    int mmcss = -1;                    ///< 1 registered, 0 failed, -1 not attempted
};

class IAudioStream {
public:
    IAudioStream() = default;
    virtual ~IAudioStream() = default; ///< stops the stream if it is running
    IAudioStream(const IAudioStream&) = delete;
    IAudioStream& operator=(const IAudioStream&) = delete;
    IAudioStream(IAudioStream&&) = delete;
    IAudioStream& operator=(IAudioStream&&) = delete;

    /// Fills the device buffer with silence and starts the audio thread. Returns false and posts
    /// an Error event on failure.
    virtual bool start() = 0;
    /// Stops the audio thread and the device; safe after a device loss and when not started.
    virtual void stop() = 0;
    [[nodiscard]] virtual bool running() const noexcept = 0;
    [[nodiscard]] virtual const StreamFormat& format() const noexcept = 0;
    virtual bool poll_event(StreamEvent& event) = 0;
    [[nodiscard]] virtual StreamCounters counters() const noexcept = 0;
};

enum class DeviceEventKind : std::uint8_t {
    Added = 0,
    Removed,
    StateChanged,
    DefaultChanged,
    PropertyChanged,
};
[[nodiscard]] const char* to_string(DeviceEventKind kind) noexcept;

inline constexpr std::size_t kMaxDeviceIdBytes = 255;

/// A device notification, fixed size so that it can be queued without allocating.
struct DeviceEvent {
    DeviceEventKind kind = DeviceEventKind::Added;
    Flow flow = Flow::Render;              ///< DefaultChanged only
    bool console_role = true;              ///< DefaultChanged: the console (default) role changed
    DeviceState state = DeviceState::Active; ///< StateChanged only
    bool id_truncated = false;
    std::uint16_t id_length = 0;           ///< 0 for "no device" (DefaultChanged to none)
    std::array<char, kMaxDeviceIdBytes + 1> id{};

    [[nodiscard]] std::string_view device_id() const noexcept { return {id.data(), id_length}; }
    /// Copies `device_id` (truncating and flagging overlong ids).
    void set_device_id(std::string_view device_id) noexcept;
};

class IAudioBackend {
public:
    IAudioBackend() = default;
    virtual ~IAudioBackend() = default;
    IAudioBackend(const IAudioBackend&) = delete;
    IAudioBackend& operator=(const IAudioBackend&) = delete;
    IAudioBackend(IAudioBackend&&) = delete;
    IAudioBackend& operator=(IAudioBackend&&) = delete;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;
    /// Render endpoints (all states). Returns false if enumeration failed.
    virtual bool enumerate(std::vector<DeviceInfo>& out) = 0;
    /// Id of the default render device; empty if there is none.
    [[nodiscard]] virtual std::string default_device_id() = 0;
    /// Opens (initialises) a stream without starting it. `callback` must outlive the stream.
    virtual OpenResult open(const StreamRequest& request, IRenderCallback& callback,
                            std::unique_ptr<IAudioStream>& stream) = 0;
    /// Next queued device notification, if any.
    virtual bool poll_device_event(DeviceEvent& event) = 0;
    [[nodiscard]] virtual std::uint64_t device_events_dropped() const noexcept = 0;
};

} // namespace hp::audio
