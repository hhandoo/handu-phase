// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_audio: RIFF/WAVE encoding into memory.
//
// The encoder writes a canonical file and nothing else: "RIFF" header, a 16- or 18-byte "fmt "
// chunk (format tag 1 for PCM, 3 for IEEE float), a "fact" chunk for float data and the "data"
// chunk. There are no timestamps, tool names or padding chunks, so the bytes depend only on the
// audio and the format: identical audio gives an identical file. File I/O is left to the caller.
//
// The decoder reads what the encoder writes (and other plain PCM/float files with those chunks
// in any order); it exists for tests and tools and rejects anything it does not understand.

#pragma once

#include "hp/audio/sample_format.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace hp::audio {

struct WavSpec {
    std::uint32_t sample_rate = 48000;
    std::uint32_t channels = 2;
    SampleFormat format = SampleFormat::Float32; ///< Int24In32 is written as Int32 containers
};

/// Incremental encoder: append planar blocks, then finish(). Not real-time.
class WavEncoder {
public:
    /// Throws std::invalid_argument for zero channels, more than 65535 channels or a zero rate,
    /// or for SampleFormat::Int24In32 (not a WAV container format).
    explicit WavEncoder(const WavSpec& spec);

    /// Appends `frames` frames from `channels` planar rows (spec().channels of them).
    void append(const float* const* channels, std::uint32_t frames);

    /// Returns the complete file. Throws std::length_error if the data exceeds the 4 GiB RIFF
    /// limit. The encoder is empty afterwards.
    [[nodiscard]] std::vector<std::byte> finish();

    [[nodiscard]] const WavSpec& spec() const noexcept { return spec_; }
    [[nodiscard]] std::uint64_t frames() const noexcept { return frames_; }

private:
    WavSpec spec_;
    std::uint64_t frames_ = 0;
    std::vector<std::byte> data_;
};

struct WavData {
    WavSpec spec;
    std::uint64_t frames = 0;
    std::vector<std::vector<float>> channels; ///< planar, decoded to float
};

/// Parses a WAV file in memory. Returns an empty optional and sets `error` for malformed or
/// unsupported files. Not real-time.
[[nodiscard]] std::optional<WavData> decode_wav(std::span<const std::byte> file, std::string* error = nullptr);

/// 64-bit FNV-1a over bytes: the hash used for render checks.
[[nodiscard]] std::uint64_t fnv1a64(std::span<const std::byte> bytes,
                                    std::uint64_t hash = 14695981039346656037ull) noexcept;
/// Sixteen lower-case hexadecimal digits.
[[nodiscard]] std::string hash_hex(std::uint64_t hash);

} // namespace hp::audio
