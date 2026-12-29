// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/audio/sample_format.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace hp::audio {

const char* to_string(SampleFormat format) noexcept {
    switch (format) {
    case SampleFormat::Float32:
        return "float32";
    case SampleFormat::Int16:
        return "int16";
    case SampleFormat::Int24Packed:
        return "int24";
    case SampleFormat::Int24In32:
        return "int24in32";
    case SampleFormat::Int32:
        return "int32";
    }
    return "unknown";
}

std::uint32_t container_bytes(SampleFormat format) noexcept {
    switch (format) {
    case SampleFormat::Int16:
        return 2;
    case SampleFormat::Int24Packed:
        return 3;
    case SampleFormat::Float32:
    case SampleFormat::Int24In32:
    case SampleFormat::Int32:
        return 4;
    }
    return 4;
}

std::uint32_t valid_bits(SampleFormat format) noexcept {
    switch (format) {
    case SampleFormat::Int16:
        return 16;
    case SampleFormat::Int24Packed:
    case SampleFormat::Int24In32:
        return 24;
    case SampleFormat::Float32:
    case SampleFormat::Int32:
        return 32;
    }
    return 32;
}

std::int32_t float_to_int(float value, std::uint32_t bits) noexcept {
    const double scale = bits >= 32 ? 2147483648.0 : static_cast<double>(std::int64_t{1} << (bits - 1));
    const double max_value = scale - 1.0;
    double v = static_cast<double>(value);
    if (!(v == v)) { // NaN
        return 0;
    }
    v = std::clamp(v, -1.0, 1.0) * scale;
    // Round half away from zero without depending on the rounding mode.
    v = v >= 0.0 ? std::floor(v + 0.5) : -std::floor(-v + 0.5);
    v = std::clamp(v, -scale, max_value);
    return static_cast<std::int32_t>(static_cast<std::int64_t>(v));
}

namespace {

inline void put_le(unsigned char* dst, std::uint32_t value, std::uint32_t bytes) noexcept {
    for (std::uint32_t i = 0; i < bytes; ++i) {
        dst[i] = static_cast<unsigned char>((value >> (8u * i)) & 0xFFu);
    }
}

inline std::uint32_t get_le(const unsigned char* src, std::uint32_t bytes) noexcept {
    std::uint32_t value = 0;
    for (std::uint32_t i = 0; i < bytes; ++i) {
        value |= std::uint32_t{src[i]} << (8u * i);
    }
    return value;
}

inline void encode(float value, SampleFormat format, unsigned char* dst) noexcept {
    switch (format) {
    case SampleFormat::Float32:
        put_le(dst, std::bit_cast<std::uint32_t>(value), 4);
        return;
    case SampleFormat::Int16:
        put_le(dst, static_cast<std::uint32_t>(float_to_int(value, 16)), 2);
        return;
    case SampleFormat::Int24Packed:
        put_le(dst, static_cast<std::uint32_t>(float_to_int(value, 24)), 3);
        return;
    case SampleFormat::Int24In32:
        put_le(dst, static_cast<std::uint32_t>(float_to_int(value, 24)) << 8u, 4);
        return;
    case SampleFormat::Int32:
        put_le(dst, static_cast<std::uint32_t>(float_to_int(value, 32)), 4);
        return;
    }
}

inline float decode(const unsigned char* src, SampleFormat format) noexcept {
    switch (format) {
    case SampleFormat::Float32:
        return std::bit_cast<float>(get_le(src, 4));
    case SampleFormat::Int16:
        return static_cast<float>(static_cast<std::int16_t>(get_le(src, 2))) * (1.0f / 32768.0f);
    case SampleFormat::Int24Packed: {
        std::uint32_t raw = get_le(src, 3);
        if ((raw & 0x800000u) != 0) {
            raw |= 0xFF000000u;
        }
        return static_cast<float>(static_cast<std::int32_t>(raw)) * (1.0f / 8388608.0f);
    }
    case SampleFormat::Int24In32:
        return static_cast<float>(static_cast<std::int32_t>(get_le(src, 4)) >> 8) * (1.0f / 8388608.0f);
    case SampleFormat::Int32:
        return static_cast<float>(static_cast<double>(static_cast<std::int32_t>(get_le(src, 4))) *
                                  (1.0 / 2147483648.0));
    }
    return 0.0f;
}

} // namespace

void write_interleaved(const float* const* src, std::uint32_t src_channels, std::uint32_t frames, void* dst,
                       SampleFormat format, std::uint32_t dst_channels) noexcept {
    const std::uint32_t bytes = container_bytes(format);
    auto* out = static_cast<unsigned char*>(dst);
    const std::size_t frame_bytes = std::size_t{bytes} * dst_channels;
    if (src == nullptr) {
        std::memset(out, 0, frame_bytes * frames);
        return;
    }
    const std::uint32_t used = std::min(src_channels, dst_channels);
    for (std::uint32_t f = 0; f < frames; ++f) {
        unsigned char* frame = out + frame_bytes * f;
        for (std::uint32_t c = 0; c < used; ++c) {
            encode(src[c][f], format, frame + std::size_t{bytes} * c);
        }
        if (used < dst_channels) {
            std::memset(frame + std::size_t{bytes} * used, 0, std::size_t{bytes} * (dst_channels - used));
        }
    }
}

void read_interleaved(const void* src, SampleFormat format, std::uint32_t src_channels, std::uint32_t frames,
                      float* const* dst, std::uint32_t dst_channels) noexcept {
    const std::uint32_t bytes = container_bytes(format);
    const std::uint32_t used = src == nullptr ? 0 : std::min(src_channels, dst_channels);
    const auto* in = static_cast<const unsigned char*>(src);
    const std::size_t frame_bytes = std::size_t{bytes} * src_channels;
    for (std::uint32_t c = 0; c < dst_channels; ++c) {
        if (c >= used) {
            std::memset(dst[c], 0, sizeof(float) * frames);
            continue;
        }
        for (std::uint32_t f = 0; f < frames; ++f) {
            dst[c][f] = decode(in + frame_bytes * f + std::size_t{bytes} * c, format);
        }
    }
}

bool is_digital_silence(const float* const* buffer, std::uint32_t channels, std::uint32_t frames) noexcept {
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (std::uint32_t f = 0; f < frames; ++f) {
            if (buffer[c][f] != 0.0f) {
                return false;
            }
        }
    }
    return true;
}

bool is_zero_bytes(std::span<const std::byte> bytes) noexcept {
    return std::all_of(bytes.begin(), bytes.end(), [](std::byte b) { return b == std::byte{0}; });
}

std::int64_t frames_to_hns(std::uint32_t frames, std::uint32_t rate) noexcept {
    if (rate == 0) {
        return 0;
    }
    return static_cast<std::int64_t>(10'000.0 * 1000.0 / static_cast<double>(rate) * static_cast<double>(frames) + 0.5);
}

std::uint32_t hns_to_frames(std::int64_t hns, std::uint32_t rate) noexcept {
    if (hns <= 0 || rate == 0) {
        return 0;
    }
    return static_cast<std::uint32_t>((hns * std::int64_t{rate} + 5'000'000) / 10'000'000);
}

std::uint32_t choose_shared_period(std::uint32_t requested, std::uint32_t fundamental, std::uint32_t min_frames,
                                   std::uint32_t max_frames) noexcept {
    if (fundamental == 0 || min_frames == 0 || max_frames < min_frames) {
        return 0;
    }
    if (requested <= min_frames) {
        return min_frames;
    }
    if (requested >= max_frames) {
        return max_frames;
    }
    const std::uint32_t steps = (requested - min_frames + fundamental - 1) / fundamental;
    const std::uint64_t period = std::uint64_t{min_frames} + std::uint64_t{steps} * fundamental;
    return period > max_frames ? max_frames : static_cast<std::uint32_t>(period);
}

std::uint32_t choose_exclusive_period(std::uint32_t requested, std::uint32_t min_frames) noexcept {
    if (requested == 0) {
        return min_frames;
    }
    return std::max(requested, min_frames);
}

std::uint64_t block_budget_ticks(std::uint64_t period_budget_ticks, std::uint32_t block) noexcept {
    const std::uint64_t count = std::uint64_t{block} + 1;
    if (period_budget_ticks > std::numeric_limits<std::uint64_t>::max() / count) {
        return std::numeric_limits<std::uint64_t>::max();
    }
    return period_budget_ticks * count;
}

std::string_view rate_family(std::uint32_t rate) noexcept {
    if (rate != 0 && rate % 11025 == 0) {
        return "44.1k";
    }
    if (rate != 0 && rate % 8000 == 0) {
        return "48k";
    }
    return "other";
}

} // namespace hp::audio
