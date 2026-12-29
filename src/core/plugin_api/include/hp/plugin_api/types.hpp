// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_plugin_api: format-neutral descriptions of plugins, their audio ports and parameters.
//
// Everything a plugin reports is untrusted. The limits below bound every string and list that
// crosses from plugin code (or from the scanner process) into the application; adapters and
// decoders truncate or reject values beyond them.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hp::plugin {

// ---- limits -------------------------------------------------------------------------------------

inline constexpr std::size_t kMaxIdBytes = 256;
inline constexpr std::size_t kMaxNameBytes = 256;
inline constexpr std::size_t kMaxVendorBytes = 256;
inline constexpr std::size_t kMaxVersionBytes = 64;
inline constexpr std::size_t kMaxDescriptionBytes = 1024;
inline constexpr std::size_t kMaxFeatureBytes = 64;
inline constexpr std::size_t kMaxFeatures = 32;
inline constexpr std::size_t kMaxModuleBytes = 1024; ///< parameter module path ("Filter/Env")
inline constexpr std::uint32_t kMaxPorts = 32;       ///< audio ports per direction
inline constexpr std::uint32_t kMaxPortChannels = 64;
inline constexpr std::uint32_t kMaxParams = 65536;
/// Largest plugin state the host accepts from a plugin or keeps for a placeholder.
inline constexpr std::size_t kMaxStateBytes = 256u * 1024u * 1024u;

// ---- descriptions -------------------------------------------------------------------------------

/// Plugin format of a module or reference.
enum class Format : std::uint8_t {
    Unknown = 0,
    Clap = 1,
};

/// Static description of one plugin inside a module.
struct PluginDescriptor {
    std::string id;          ///< unique, stable identifier chosen by the plugin author
    std::string name;
    std::string vendor;
    std::string version;
    std::string description;
    std::vector<std::string> features; ///< category keywords, for example "audio-effect"

    friend bool operator==(const PluginDescriptor&, const PluginDescriptor&) = default;
};

/// Channel counts of the audio ports in each direction. Port 0 is the main port when present.
struct AudioLayout {
    std::vector<std::uint32_t> inputs;
    std::vector<std::uint32_t> outputs;

    [[nodiscard]] std::uint32_t main_inputs() const noexcept { return inputs.empty() ? 0 : inputs.front(); }
    [[nodiscard]] std::uint32_t main_outputs() const noexcept { return outputs.empty() ? 0 : outputs.front(); }

    friend bool operator==(const AudioLayout&, const AudioLayout&) = default;
};

/// Flags of a parameter.
enum ParamFlags : std::uint32_t {
    kParamAutomatable = 1u << 0,
    kParamStepped = 1u << 1,
    kParamHidden = 1u << 2,
    kParamReadOnly = 1u << 3,
    kParamBypass = 1u << 4,
};

struct ParamInfo {
    std::uint32_t id = 0;
    std::uint32_t flags = 0;
    std::string name;
    std::string module;
    double min_value = 0.0;
    double max_value = 1.0;
    double default_value = 0.0;

    friend bool operator==(const ParamInfo&, const ParamInfo&) = default;
};

/// Returns `text` cut to at most `max_bytes` bytes without splitting a UTF-8 sequence, with every
/// invalid or overlong sequence, surrogate and NUL replaced by '?'. Reads at most `max_bytes`
/// bytes from `text` and stops at the first NUL, so it is safe on fixed-size arrays that a
/// plugin may have left unterminated. A null pointer gives an empty string.
[[nodiscard]] std::string bounded_utf8(const char* text, std::size_t max_bytes);

/// True if `text` is well-formed UTF-8 without NUL bytes.
[[nodiscard]] bool is_valid_utf8(const char* data, std::size_t size) noexcept;

} // namespace hp::plugin
