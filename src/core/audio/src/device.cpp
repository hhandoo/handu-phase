// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/audio/device.hpp"

#include <algorithm>

namespace hp::audio {

const char* to_string(ShareMode mode) noexcept {
    return mode == ShareMode::Exclusive ? "exclusive" : "shared";
}

const char* to_string(DeviceState state) noexcept {
    switch (state) {
    case DeviceState::Active:
        return "active";
    case DeviceState::Disabled:
        return "disabled";
    case DeviceState::NotPresent:
        return "not-present";
    case DeviceState::Unplugged:
        return "unplugged";
    }
    return "unknown";
}

const char* to_string(OpenError error) noexcept {
    switch (error) {
    case OpenError::None:
        return "none";
    case OpenError::NotFound:
        return "not-found";
    case OpenError::DeviceInUse:
        return "device-in-use";
    case OpenError::ExclusiveNotAllowed:
        return "exclusive-not-allowed";
    case OpenError::UnsupportedFormat:
        return "unsupported-format";
    case OpenError::InvalidPeriod:
        return "invalid-period";
    case OpenError::DeviceInvalidated:
        return "device-invalidated";
    case OpenError::Other:
        return "other";
    }
    return "unknown";
}

bool is_retryable(OpenError error) noexcept {
    switch (error) {
    case OpenError::NotFound:
    case OpenError::DeviceInUse:
    case OpenError::DeviceInvalidated:
    case OpenError::Other:
        return true;
    case OpenError::None:
    case OpenError::ExclusiveNotAllowed:
    case OpenError::UnsupportedFormat:
    case OpenError::InvalidPeriod:
        return false;
    }
    return false;
}

const char* to_string(DisconnectReason reason) noexcept {
    switch (reason) {
    case DisconnectReason::Unknown:
        return "unknown";
    case DisconnectReason::DeviceRemoved:
        return "device-removed";
    case DisconnectReason::FormatChanged:
        return "format-changed";
    case DisconnectReason::ExclusiveOverride:
        return "exclusive-override";
    case DisconnectReason::ServerShutdown:
        return "server-shutdown";
    case DisconnectReason::SessionLogoff:
        return "session-logoff";
    case DisconnectReason::SessionDisconnected:
        return "session-disconnected";
    }
    return "unknown";
}

const char* to_string(StreamEventKind kind) noexcept {
    switch (kind) {
    case StreamEventKind::Started:
        return "started";
    case StreamEventKind::DeviceLost:
        return "device-lost";
    case StreamEventKind::Disconnected:
        return "disconnected";
    case StreamEventKind::Stalled:
        return "stalled";
    case StreamEventKind::Error:
        return "error";
    case StreamEventKind::Stopped:
        return "stopped";
    }
    return "unknown";
}

const char* to_string(DeviceEventKind kind) noexcept {
    switch (kind) {
    case DeviceEventKind::Added:
        return "added";
    case DeviceEventKind::Removed:
        return "removed";
    case DeviceEventKind::StateChanged:
        return "state-changed";
    case DeviceEventKind::DefaultChanged:
        return "default-changed";
    case DeviceEventKind::PropertyChanged:
        return "property-changed";
    }
    return "unknown";
}

void DeviceEvent::set_device_id(std::string_view device_id) noexcept {
    const std::size_t n = std::min(device_id.size(), kMaxDeviceIdBytes);
    std::copy_n(device_id.data(), n, id.data());
    id[n] = '\0';
    id_length = static_cast<std::uint16_t>(n);
    id_truncated = n < device_id.size();
}

} // namespace hp::audio
