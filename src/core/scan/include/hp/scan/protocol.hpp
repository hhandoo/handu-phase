// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_scan: the protocol between the application and the scanner process.
//
// Framing
//   Every message is one frame: a 4-byte little-endian payload length, a 1-byte message type and
//   the payload. A payload is at most kMaxFramePayload bytes. All integers are little-endian;
//   strings are a u32 byte count followed by UTF-8 without NUL bytes.
//
// Conversation (application = host, scanner = child)
//   child -> host  Hello{version, pid}                 once, right after start
//   host  -> child Probe{seq, path}                    one module at a time
//   child -> host  Begin{seq}                          the module is about to be loaded
//   child -> host  Heartbeat{seq}                      while a probe runs, at a fixed interval
//   child -> host  Plugin{seq, info}                   zero or more, one per plugin found
//   child -> host  End{seq, result, os_error, detail}  the probe is finished
//   host  -> child Quit{}                              the child exits
//
// The host treats every byte from the child as hostile (ADR 0013 rule 5): FrameReader checks the
// length before buffering a payload, every decoder is total and bounded, and any violation ends
// the conversation (the host then kills the child and attributes the module being probed).

#pragma once

#include "hp/plugin_api/types.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace hp::scan {

inline constexpr std::uint32_t kProtocolVersion = 1;
inline constexpr std::size_t kFrameHeaderBytes = 5;
inline constexpr std::uint32_t kMaxFramePayload = 64u * 1024u;
inline constexpr std::size_t kMaxPathBytes = 32u * 1024u;
inline constexpr std::size_t kMaxDetailBytes = 1024;
/// Plugins accepted from one module; more make the probe fail with TooManyPlugins.
inline constexpr std::uint32_t kMaxPluginsPerModule = 256;

enum class MessageType : std::uint8_t {
    Hello = 1,
    Begin = 2,
    Heartbeat = 3,
    Plugin = 4,
    End = 5,
    Probe = 16,
    Quit = 17,
};

/// Outcome of one probe as reported by the scanner.
enum class ProbeResult : std::uint8_t {
    Ok = 0,
    BadPath = 1,             ///< not an absolute path to a regular file, or not valid UTF-8
    LoadFailed = 2,          ///< the OS loader refused the module (os_error holds the code)
    NoEntry = 3,             ///< the module does not export a plugin entry point
    IncompatibleVersion = 4, ///< the entry point is for an unsupported format version
    InitFailed = 5,          ///< the entry point's initialisation failed
    NoFactory = 6,           ///< the module offers no plugin factory
    TooManyPlugins = 7,
};
inline constexpr std::uint8_t kMaxProbeResult = 7;

/// Short lower-case name of a probe result ("ok", "load-failed", ...). Never null.
[[nodiscard]] const char* probe_result_name(ProbeResult result) noexcept;

enum PluginInfoFlags : std::uint32_t {
    kInfoInstantiated = 1u << 0, ///< the scanner created an instance (layout is valid)
    kInfoHasEditor = 1u << 1,
    kInfoHasState = 1u << 2,
    kInfoHasParams = 1u << 3,
    kInfoHasNotePorts = 1u << 4,
};
inline constexpr std::uint32_t kKnownInfoFlags = 0x1Fu;

/// What the scanner learnt about one plugin.
struct PluginInfo {
    plugin::PluginDescriptor descriptor;
    plugin::AudioLayout layout;
    std::uint32_t flags = 0;
    std::uint32_t format_major = 0;
    std::uint32_t format_minor = 0;
    std::uint32_t format_revision = 0;

    friend bool operator==(const PluginInfo&, const PluginInfo&) = default;
};

struct HelloMsg {
    std::uint32_t version = kProtocolVersion;
    std::uint32_t process_id = 0;
    friend bool operator==(const HelloMsg&, const HelloMsg&) = default;
};
struct BeginMsg {
    std::uint32_t seq = 0;
    friend bool operator==(const BeginMsg&, const BeginMsg&) = default;
};
struct HeartbeatMsg {
    std::uint32_t seq = 0;
    friend bool operator==(const HeartbeatMsg&, const HeartbeatMsg&) = default;
};
struct PluginMsg {
    std::uint32_t seq = 0;
    PluginInfo info;
    friend bool operator==(const PluginMsg&, const PluginMsg&) = default;
};
struct EndMsg {
    std::uint32_t seq = 0;
    ProbeResult result = ProbeResult::Ok;
    std::uint32_t os_error = 0;
    std::string detail;
    friend bool operator==(const EndMsg&, const EndMsg&) = default;
};
struct ProbeMsg {
    std::uint32_t seq = 0;
    std::string path; ///< absolute, UTF-8
    friend bool operator==(const ProbeMsg&, const ProbeMsg&) = default;
};
struct QuitMsg {
    friend bool operator==(const QuitMsg&, const QuitMsg&) = default;
};

using Message = std::variant<HelloMsg, BeginMsg, HeartbeatMsg, PluginMsg, EndMsg, ProbeMsg, QuitMsg>;

[[nodiscard]] MessageType message_type(const Message& message) noexcept;

/// Appends one frame for `message` to `out`. Returns false (and leaves `out` unchanged) if a
/// field exceeds its limit or the payload would exceed kMaxFramePayload.
bool encode(const Message& message, std::vector<std::byte>& out);

enum class DecodeError : std::uint8_t {
    None = 0,
    FrameTooLarge,
    UnknownType,
    Malformed,     ///< truncated payload, invalid UTF-8, string or count over its limit
    TrailingBytes, ///< payload longer than its fields
    OutOfRange,    ///< an enumeration or flag value that is not defined
};

[[nodiscard]] const char* decode_error_name(DecodeError error) noexcept;

/// Decodes the payload of one frame of type `type`. Total: never throws except std::bad_alloc,
/// never reads outside `payload`, and allocates at most a small multiple of payload.size().
DecodeError decode_payload(std::uint8_t type, std::span<const std::byte> payload, Message& out);

/// Incremental frame decoder for a byte stream. Memory stays below the frame limit plus one
/// chunk: the header is checked as soon as it has arrived, before any payload is buffered.
class FrameReader {
public:
    enum class Status : std::uint8_t {
        Ready,   ///< `out` holds the next message
        NeedMore,
        Error,   ///< the stream is invalid; error() says why. The reader stays in this state.
    };

    explicit FrameReader(std::uint32_t max_payload = kMaxFramePayload) noexcept : max_payload_(max_payload) {}

    /// Appends received bytes. Returns false if the stream is already invalid.
    bool feed(std::span<const std::byte> data);
    /// Extracts the next complete message.
    Status next(Message& out);

    [[nodiscard]] DecodeError error() const noexcept { return error_; }
    [[nodiscard]] std::size_t buffered() const noexcept { return buffer_.size() - start_; }

private:
    std::uint32_t max_payload_;
    std::vector<std::byte> buffer_;
    std::size_t start_ = 0;
    DecodeError error_ = DecodeError::None;
};

} // namespace hp::scan
