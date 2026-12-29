// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_audio: sample formats, conversion between planar float engine buffers and interleaved
// device or file buffers, and the period arithmetic that device back ends negotiate with.
//
// Conversion from float is deterministic: values are clamped to [-1, 1], scaled by 2^(bits-1),
// rounded half away from zero in double precision and saturated to the integer range. It does
// not depend on the floating-point rounding mode, so the same input gives the same bytes on every
// platform. No dither is applied.
//
// Core library: C++20 standard library only.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace hp::audio {

enum class SampleFormat : std::uint8_t {
    Float32 = 0,     ///< IEEE 754 binary32
    Int16 = 1,       ///< PCM, 16 bits
    Int24Packed = 2, ///< PCM, 24 bits in a 3-byte container
    Int24In32 = 3,   ///< PCM, 24 valid bits in the high bytes of a 32-bit container
    Int32 = 4,       ///< PCM, 32 bits
};
inline constexpr std::size_t kSampleFormatCount = 5;

/// Short name ("float32", "int16", "int24", "int24in32", "int32"). Never null.
[[nodiscard]] const char* to_string(SampleFormat format) noexcept;
/// Bytes of one sample in its container.
[[nodiscard]] std::uint32_t container_bytes(SampleFormat format) noexcept;
/// Significant bits.
[[nodiscard]] std::uint32_t valid_bits(SampleFormat format) noexcept;
[[nodiscard]] constexpr bool is_float(SampleFormat format) noexcept { return format == SampleFormat::Float32; }

/// Order in which exclusive-mode negotiation tries formats: float first (no conversion), then
/// integer formats from the widest down.
inline constexpr std::array<SampleFormat, kSampleFormatCount> kExclusiveFormatOrder{
    SampleFormat::Float32, SampleFormat::Int32, SampleFormat::Int24In32, SampleFormat::Int24Packed,
    SampleFormat::Int16};

/// Converts one float sample to the integer range of `bits` (16, 24 or 32), deterministically.
[[nodiscard]] std::int32_t float_to_int(float value, std::uint32_t bits) noexcept;

/// Real-time. Planar float -> interleaved device frames. Engine channel c goes to device channel
/// c for c < min(src_channels, dst_channels); remaining device channels are silent. `src` may be
/// null, which writes digital silence.
void write_interleaved(const float* const* src, std::uint32_t src_channels, std::uint32_t frames, void* dst,
                       SampleFormat format, std::uint32_t dst_channels) noexcept;

/// Real-time. Interleaved device frames -> planar float. Device channel c goes to engine channel
/// c for c < min(src_channels, dst_channels); remaining engine channels are zero. `src` may be
/// null, which reads silence.
void read_interleaved(const void* src, SampleFormat format, std::uint32_t src_channels, std::uint32_t frames,
                      float* const* dst, std::uint32_t dst_channels) noexcept;

/// True if every sample of the planar buffer is exactly zero (+0.0 or -0.0).
[[nodiscard]] bool is_digital_silence(const float* const* buffer, std::uint32_t channels,
                                      std::uint32_t frames) noexcept;
/// True if every byte of `bytes` is zero.
[[nodiscard]] bool is_zero_bytes(std::span<const std::byte> bytes) noexcept;

// ---- period arithmetic (100-nanosecond units, as used by the Windows audio APIs) -----------------

/// frames / rate in 100 ns units, rounded to nearest: the alignment recipe for exclusive-mode
/// buffer sizes.
[[nodiscard]] std::int64_t frames_to_hns(std::uint32_t frames, std::uint32_t rate) noexcept;
/// 100 ns units to frames, rounded to nearest.
[[nodiscard]] std::uint32_t hns_to_frames(std::int64_t hns, std::uint32_t rate) noexcept;

/// Low-latency shared-mode period choice. The engine offers periods that are multiples of
/// `fundamental` between `min_frames` and `max_frames`. A request of 0 gives the minimum; any other
/// request is rounded up to a multiple of the fundamental (counted from min_frames) and clamped.
/// Returns 0 if the range is invalid.
[[nodiscard]] std::uint32_t choose_shared_period(std::uint32_t requested, std::uint32_t fundamental,
                                                 std::uint32_t min_frames, std::uint32_t max_frames) noexcept;

/// Exclusive-mode period choice in frames: a request of 0 gives the device minimum; requests
/// below the minimum are raised to it.
[[nodiscard]] std::uint32_t choose_exclusive_period(std::uint32_t requested, std::uint32_t min_frames) noexcept;

/// Deadline budget, counted from the audio thread's wake-up, of the block with index `block` (0 for
/// the first) when one wake-up fills the device buffer in several blocks of at most one period
/// each, as after an underrun: block n is due one period after block n - 1, so it gets
/// (n + 1) * `period_budget_ticks`. Saturates instead of overflowing.
[[nodiscard]] std::uint64_t block_budget_ticks(std::uint64_t period_budget_ticks, std::uint32_t block) noexcept;

/// Standard rates the back ends negotiate (44.1 and 48 kHz families).
inline constexpr std::array<std::uint32_t, 6> kStandardRates{44100, 48000, 88200, 96000, 176400, 192000};

[[nodiscard]] std::string_view rate_family(std::uint32_t rate) noexcept; ///< "44.1k", "48k" or "other"

} // namespace hp::audio
