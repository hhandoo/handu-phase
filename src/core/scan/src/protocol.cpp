// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/scan/protocol.hpp"

#include "hp/scan/wire.hpp"
#include "hp/scan/detail/info_codec.hpp"

#include <type_traits>

namespace hp::scan {

namespace detail {

bool string_ok(const std::string& text, std::size_t max_bytes) noexcept {
    return text.size() <= max_bytes && plugin::is_valid_utf8(text.data(), text.size());
}

bool ports_ok(const std::vector<std::uint32_t>& ports) noexcept {
    if (ports.size() > plugin::kMaxPorts) {
        return false;
    }
    for (const std::uint32_t channels : ports) {
        if (channels > plugin::kMaxPortChannels) {
            return false;
        }
    }
    return true;
}

bool info_ok(const PluginInfo& info) noexcept {
    const plugin::PluginDescriptor& d = info.descriptor;
    if (!string_ok(d.id, plugin::kMaxIdBytes) || d.id.empty() || !string_ok(d.name, plugin::kMaxNameBytes) ||
        !string_ok(d.vendor, plugin::kMaxVendorBytes) || !string_ok(d.version, plugin::kMaxVersionBytes) ||
        !string_ok(d.description, plugin::kMaxDescriptionBytes) || d.features.size() > plugin::kMaxFeatures) {
        return false;
    }
    for (const std::string& feature : d.features) {
        if (!string_ok(feature, plugin::kMaxFeatureBytes)) {
            return false;
        }
    }
    return ports_ok(info.layout.inputs) && ports_ok(info.layout.outputs) && (info.flags & ~kKnownInfoFlags) == 0;
}

void write_ports(WireWriter& w, const std::vector<std::uint32_t>& ports) {
    w.u32(static_cast<std::uint32_t>(ports.size()));
    for (const std::uint32_t channels : ports) {
        w.u32(channels);
    }
}

void write_info(WireWriter& w, const PluginInfo& info) {
    const plugin::PluginDescriptor& d = info.descriptor;
    w.str(d.id);
    w.str(d.name);
    w.str(d.vendor);
    w.str(d.version);
    w.str(d.description);
    w.u32(static_cast<std::uint32_t>(d.features.size()));
    for (const std::string& feature : d.features) {
        w.str(feature);
    }
    write_ports(w, info.layout.inputs);
    write_ports(w, info.layout.outputs);
    w.u32(info.flags);
    w.u32(info.format_major);
    w.u32(info.format_minor);
    w.u32(info.format_revision);
}

bool read_ports(WireReader& r, std::vector<std::uint32_t>& ports) {
    std::uint32_t count = 0;
    if (!r.count(count, plugin::kMaxPorts, 4)) {
        return false;
    }
    ports.assign(count, 0);
    for (std::uint32_t& channels : ports) {
        if (!r.u32(channels)) {
            return false;
        }
        if (channels > plugin::kMaxPortChannels) {
            r.fail();
            return false;
        }
    }
    return true;
}

bool read_info(WireReader& r, PluginInfo& info) {
    plugin::PluginDescriptor& d = info.descriptor;
    if (!r.str(d.id, plugin::kMaxIdBytes) || !r.str(d.name, plugin::kMaxNameBytes) ||
        !r.str(d.vendor, plugin::kMaxVendorBytes) || !r.str(d.version, plugin::kMaxVersionBytes) ||
        !r.str(d.description, plugin::kMaxDescriptionBytes)) {
        return false;
    }
    if (d.id.empty()) {
        r.fail();
        return false;
    }
    std::uint32_t features = 0;
    if (!r.count(features, static_cast<std::uint32_t>(plugin::kMaxFeatures), 4)) {
        return false;
    }
    d.features.assign(features, std::string());
    for (std::string& feature : d.features) {
        if (!r.str(feature, plugin::kMaxFeatureBytes)) {
            return false;
        }
    }
    if (!read_ports(r, info.layout.inputs) || !read_ports(r, info.layout.outputs) || !r.u32(info.flags) ||
        !r.u32(info.format_major) || !r.u32(info.format_minor) || !r.u32(info.format_revision)) {
        return false;
    }
    if ((info.flags & ~kKnownInfoFlags) != 0) {
        r.fail();
        return false;
    }
    return true;
}

} // namespace detail

using detail::info_ok;
using detail::read_info;
using detail::string_ok;
using detail::write_info;

const char* probe_result_name(ProbeResult result) noexcept {
    switch (result) {
    case ProbeResult::Ok:
        return "ok";
    case ProbeResult::BadPath:
        return "bad-path";
    case ProbeResult::LoadFailed:
        return "load-failed";
    case ProbeResult::NoEntry:
        return "no-entry";
    case ProbeResult::IncompatibleVersion:
        return "incompatible-version";
    case ProbeResult::InitFailed:
        return "init-failed";
    case ProbeResult::NoFactory:
        return "no-factory";
    case ProbeResult::TooManyPlugins:
        return "too-many-plugins";
    }
    return "unknown";
}

const char* decode_error_name(DecodeError error) noexcept {
    switch (error) {
    case DecodeError::None:
        return "none";
    case DecodeError::FrameTooLarge:
        return "frame-too-large";
    case DecodeError::UnknownType:
        return "unknown-type";
    case DecodeError::Malformed:
        return "malformed";
    case DecodeError::TrailingBytes:
        return "trailing-bytes";
    case DecodeError::OutOfRange:
        return "out-of-range";
    }
    return "unknown";
}

MessageType message_type(const Message& message) noexcept {
    switch (message.index()) {
    case 0:
        return MessageType::Hello;
    case 1:
        return MessageType::Begin;
    case 2:
        return MessageType::Heartbeat;
    case 3:
        return MessageType::Plugin;
    case 4:
        return MessageType::End;
    case 5:
        return MessageType::Probe;
    default:
        return MessageType::Quit;
    }
}

bool encode(const Message& message, std::vector<std::byte>& out) {
    // Validate first so that a refused message leaves `out` untouched.
    bool valid = true;
    if (const auto* plugin_msg = std::get_if<PluginMsg>(&message)) {
        valid = info_ok(plugin_msg->info);
    } else if (const auto* end = std::get_if<EndMsg>(&message)) {
        valid = string_ok(end->detail, kMaxDetailBytes) && static_cast<std::uint8_t>(end->result) <= kMaxProbeResult;
    } else if (const auto* probe = std::get_if<ProbeMsg>(&message)) {
        valid = string_ok(probe->path, kMaxPathBytes) && !probe->path.empty();
    }
    if (!valid) {
        return false;
    }

    std::vector<std::byte> payload;
    WireWriter w(payload);
    std::visit(
        [&](const auto& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, HelloMsg>) {
                w.u32(m.version);
                w.u32(m.process_id);
            } else if constexpr (std::is_same_v<T, BeginMsg> || std::is_same_v<T, HeartbeatMsg>) {
                w.u32(m.seq);
            } else if constexpr (std::is_same_v<T, PluginMsg>) {
                w.u32(m.seq);
                write_info(w, m.info);
            } else if constexpr (std::is_same_v<T, EndMsg>) {
                w.u32(m.seq);
                w.u8(static_cast<std::uint8_t>(m.result));
                w.u32(m.os_error);
                w.str(m.detail);
            } else if constexpr (std::is_same_v<T, ProbeMsg>) {
                w.u32(m.seq);
                w.str(m.path);
            } else {
                static_assert(std::is_same_v<T, QuitMsg>);
            }
        },
        message);
    if (payload.size() > kMaxFramePayload) {
        return false;
    }
    WireWriter frame(out);
    frame.u32(static_cast<std::uint32_t>(payload.size()));
    frame.u8(static_cast<std::uint8_t>(message_type(message)));
    frame.bytes(payload.data(), payload.size());
    return true;
}

DecodeError decode_payload(std::uint8_t type, std::span<const std::byte> payload, Message& out) {
    if (payload.size() > kMaxFramePayload) {
        return DecodeError::FrameTooLarge;
    }
    WireReader r(payload);
    switch (static_cast<MessageType>(type)) {
    case MessageType::Hello: {
        HelloMsg m;
        r.u32(m.version);
        r.u32(m.process_id);
        out = m;
        break;
    }
    case MessageType::Begin: {
        BeginMsg m;
        r.u32(m.seq);
        out = m;
        break;
    }
    case MessageType::Heartbeat: {
        HeartbeatMsg m;
        r.u32(m.seq);
        out = m;
        break;
    }
    case MessageType::Plugin: {
        PluginMsg m;
        if (r.u32(m.seq)) {
            (void)read_info(r, m.info);
        }
        out = std::move(m);
        break;
    }
    case MessageType::End: {
        EndMsg m;
        std::uint8_t result = 0;
        if (r.u32(m.seq) && r.u8(result) && result > kMaxProbeResult) {
            return DecodeError::OutOfRange;
        }
        m.result = static_cast<ProbeResult>(result);
        r.u32(m.os_error);
        r.str(m.detail, kMaxDetailBytes);
        out = std::move(m);
        break;
    }
    case MessageType::Probe: {
        ProbeMsg m;
        r.u32(m.seq);
        if (r.str(m.path, kMaxPathBytes) && m.path.empty()) {
            return DecodeError::Malformed;
        }
        out = std::move(m);
        break;
    }
    case MessageType::Quit:
        out = QuitMsg{};
        break;
    default:
        return DecodeError::UnknownType;
    }
    if (!r.ok()) {
        return DecodeError::Malformed;
    }
    if (!r.at_end()) {
        return DecodeError::TrailingBytes;
    }
    return DecodeError::None;
}

bool FrameReader::feed(std::span<const std::byte> data) {
    if (error_ != DecodeError::None) {
        return false;
    }
    if (buffered() > kFrameHeaderBytes + max_payload_) {
        // The caller did not drain complete frames with next(); refuse to grow without bound.
        error_ = DecodeError::FrameTooLarge;
        return false;
    }
    if (start_ != 0) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(start_));
        start_ = 0;
    }
    buffer_.insert(buffer_.end(), data.begin(), data.end());
    return true;
}

FrameReader::Status FrameReader::next(Message& out) {
    if (error_ != DecodeError::None) {
        return Status::Error;
    }
    const std::size_t available = buffer_.size() - start_;
    if (available < kFrameHeaderBytes) {
        return Status::NeedMore;
    }
    const std::byte* header = buffer_.data() + start_;
    std::uint32_t length = 0;
    for (int i = 0; i < 4; ++i) {
        length |= std::uint32_t{static_cast<std::uint8_t>(header[i])} << (8 * i);
    }
    const auto type = static_cast<std::uint8_t>(header[4]);
    if (length > max_payload_) {
        error_ = DecodeError::FrameTooLarge;
        return Status::Error;
    }
    if (available - kFrameHeaderBytes < length) {
        return Status::NeedMore;
    }
    const DecodeError error =
        decode_payload(type, std::span<const std::byte>(header + kFrameHeaderBytes, length), out);
    if (error != DecodeError::None) {
        error_ = error;
        return Status::Error;
    }
    start_ += kFrameHeaderBytes + length;
    if (start_ == buffer_.size()) {
        buffer_.clear();
        start_ = 0;
    }
    return Status::Ready;
}

} // namespace hp::scan
