// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/audio/wav.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace hp::audio {

namespace {

constexpr std::uint16_t kTagPcm = 1;
constexpr std::uint16_t kTagFloat = 3;
constexpr std::uint16_t kTagExtensible = 0xFFFE;

void put_u16(std::vector<std::byte>& out, std::uint32_t v) {
    out.push_back(static_cast<std::byte>(v & 0xFFu));
    out.push_back(static_cast<std::byte>((v >> 8) & 0xFFu));
}

void put_u32(std::vector<std::byte>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::byte>((v >> (8 * i)) & 0xFFu));
    }
}

void put_tag(std::vector<std::byte>& out, const char (&tag)[5]) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::byte>(tag[i]));
    }
}

std::uint32_t get_u16(std::span<const std::byte> b, std::size_t at) noexcept {
    return std::to_integer<std::uint32_t>(b[at]) | (std::to_integer<std::uint32_t>(b[at + 1]) << 8);
}

std::uint32_t get_u32(std::span<const std::byte> b, std::size_t at) noexcept {
    return get_u16(b, at) | (get_u16(b, at + 2) << 16);
}

bool tag_is(std::span<const std::byte> b, std::size_t at, const char (&tag)[5]) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
        if (std::to_integer<char>(b[at + i]) != tag[i]) {
            return false;
        }
    }
    return true;
}

bool fail(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

} // namespace

WavEncoder::WavEncoder(const WavSpec& spec) : spec_(spec) {
    if (spec.channels == 0 || spec.channels > 0xFFFFu || spec.sample_rate == 0) {
        throw std::invalid_argument("hp::audio::WavEncoder: invalid channel count or sample rate");
    }
    if (spec.format == SampleFormat::Int24In32) {
        throw std::invalid_argument("hp::audio::WavEncoder: Int24In32 is not a WAV container format");
    }
}

void WavEncoder::append(const float* const* channels, std::uint32_t frames) {
    const std::size_t frame_bytes = std::size_t{container_bytes(spec_.format)} * spec_.channels;
    const std::size_t old = data_.size();
    data_.resize(old + frame_bytes * frames);
    write_interleaved(channels, spec_.channels, frames, data_.data() + old, spec_.format, spec_.channels);
    frames_ += frames;
}

std::vector<std::byte> WavEncoder::finish() {
    const bool fp = is_float(spec_.format);
    const std::uint32_t bytes = container_bytes(spec_.format);
    const std::uint32_t block_align = bytes * spec_.channels;
    const std::uint32_t fmt_size = fp ? 18u : 16u;
    const std::uint32_t fact_size = fp ? 12u : 0u;
    const std::uint64_t riff_size = 4ull + (8ull + fmt_size) + fact_size + 8ull + data_.size() + (data_.size() & 1u);
    if (riff_size > std::numeric_limits<std::uint32_t>::max() || frames_ > std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("hp::audio::WavEncoder: data exceeds the RIFF size limit");
    }
    std::vector<std::byte> out;
    out.reserve(static_cast<std::size_t>(riff_size) + 8);
    put_tag(out, "RIFF");
    put_u32(out, static_cast<std::uint32_t>(riff_size));
    put_tag(out, "WAVE");
    put_tag(out, "fmt ");
    put_u32(out, fmt_size);
    put_u16(out, fp ? kTagFloat : kTagPcm);
    put_u16(out, spec_.channels);
    put_u32(out, spec_.sample_rate);
    put_u32(out, spec_.sample_rate * block_align);
    put_u16(out, block_align);
    put_u16(out, valid_bits(spec_.format));
    if (fp) {
        put_u16(out, 0); // cbSize
        put_tag(out, "fact");
        put_u32(out, 4);
        put_u32(out, static_cast<std::uint32_t>(frames_));
    }
    put_tag(out, "data");
    put_u32(out, static_cast<std::uint32_t>(data_.size()));
    // resize + memcpy rather than insert: GCC 13 reports a false stringop-overflow for the
    // range insert at -O3. The pad byte (odd data sizes) is the zero that resize writes.
    const std::size_t header = out.size();
    out.resize(header + data_.size() + (data_.size() & 1u));
    if (!data_.empty()) {
        std::memcpy(out.data() + header, data_.data(), data_.size());
    }
    data_.clear();
    frames_ = 0;
    return out;
}

std::optional<WavData> decode_wav(std::span<const std::byte> file, std::string* error) {
    if (file.size() < 12 || !tag_is(file, 0, "RIFF") || !tag_is(file, 8, "WAVE")) {
        fail(error, "not a RIFF/WAVE file");
        return std::nullopt;
    }
    const std::size_t riff_end = std::min<std::size_t>(file.size(), std::size_t{get_u32(file, 4)} + 8);
    std::size_t at = 12;
    bool have_fmt = false;
    std::uint32_t tag = 0;
    std::uint32_t bits = 0;
    WavData result;
    std::span<const std::byte> data;
    bool have_data = false;
    while (at + 8 <= riff_end) {
        const std::uint32_t size = get_u32(file, at + 4);
        const std::size_t body = at + 8;
        if (size > riff_end - body) {
            fail(error, "chunk extends past the end of the file");
            return std::nullopt;
        }
        if (tag_is(file, at, "fmt ")) {
            if (size < 16) {
                fail(error, "fmt chunk too small");
                return std::nullopt;
            }
            tag = get_u16(file, body);
            result.spec.channels = get_u16(file, body + 2);
            result.spec.sample_rate = get_u32(file, body + 4);
            bits = get_u16(file, body + 14);
            if (tag == kTagExtensible && size >= 40) {
                // The first two bytes of the sub-format GUID carry the plain format tag.
                tag = get_u16(file, body + 24);
            }
            have_fmt = true;
        } else if (tag_is(file, at, "data")) {
            data = file.subspan(body, size);
            have_data = true;
        }
        at = body + size + (size & 1u);
    }
    if (!have_fmt || !have_data) {
        fail(error, "missing fmt or data chunk");
        return std::nullopt;
    }
    if (result.spec.channels == 0 || result.spec.sample_rate == 0) {
        fail(error, "invalid channel count or sample rate");
        return std::nullopt;
    }
    if (tag == kTagFloat && bits == 32) {
        result.spec.format = SampleFormat::Float32;
    } else if (tag == kTagPcm && bits == 16) {
        result.spec.format = SampleFormat::Int16;
    } else if (tag == kTagPcm && bits == 24) {
        result.spec.format = SampleFormat::Int24Packed;
    } else if (tag == kTagPcm && bits == 32) {
        result.spec.format = SampleFormat::Int32;
    } else {
        fail(error, "unsupported sample format");
        return std::nullopt;
    }
    const std::size_t frame_bytes = std::size_t{container_bytes(result.spec.format)} * result.spec.channels;
    result.frames = data.size() / frame_bytes;
    result.channels.assign(result.spec.channels, std::vector<float>(static_cast<std::size_t>(result.frames)));
    std::vector<float*> rows(result.spec.channels);
    for (std::uint32_t c = 0; c < result.spec.channels; ++c) {
        rows[c] = result.channels[c].data();
    }
    read_interleaved(data.data(), result.spec.format, result.spec.channels, static_cast<std::uint32_t>(result.frames),
                     rows.data(), result.spec.channels);
    return result;
}

std::uint64_t fnv1a64(std::span<const std::byte> bytes, std::uint64_t hash) noexcept {
    for (const std::byte b : bytes) {
        hash ^= std::to_integer<std::uint64_t>(b);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::string hash_hex(std::uint64_t hash) {
    constexpr std::array<char, 16> kDigits{'0', '1', '2', '3', '4', '5', '6', '7',
                                           '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kDigits[hash & 0xFu];
        hash >>= 4;
    }
    return out;
}

} // namespace hp::audio
