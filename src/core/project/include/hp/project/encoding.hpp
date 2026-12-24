// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Small, allocation-free text helpers used by the project format: UTF-8 validation, base64
// validation and decoding, lower-case hexadecimal.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace hp::project {

/// True if `text` is well-formed UTF-8 (no overlong forms, no surrogates, at most U+10FFFF).
[[nodiscard]] bool is_valid_utf8(std::string_view text) noexcept;

/// Decoded length of a base64 string (standard alphabet, '=' padding, no line breaks), or
/// nullopt if the text is not valid base64 of that form. Linear, no allocation.
[[nodiscard]] std::optional<std::uint64_t> base64_decoded_length(std::string_view text) noexcept;

/// Decodes base64 text that base64_decoded_length() accepted, calling `sink` with chunks of
/// decoded bytes. Returns false if the text is invalid.
template <typename Sink>
bool base64_decode_chunks(std::string_view text, Sink&& sink);

/// Encodes bytes as base64 (standard alphabet, '=' padding).
[[nodiscard]] std::string base64_encode(std::span<const std::uint8_t> bytes);

/// Lower-case hexadecimal form of `bytes`.
[[nodiscard]] std::string to_hex(std::span<const std::uint8_t> bytes);

/// True if `text` is exactly `digits` lower-case hexadecimal characters.
[[nodiscard]] bool is_lower_hex(std::string_view text, std::size_t digits) noexcept;

// ---- implementation -----------------------------------------------------------------------------

namespace detail {
/// Value of a base64 character, or -1.
[[nodiscard]] int base64_value(char c) noexcept;
} // namespace detail

template <typename Sink>
bool base64_decode_chunks(std::string_view text, Sink&& sink) {
    if (!base64_decoded_length(text)) {
        return false;
    }
    std::uint8_t chunk[192];
    std::size_t used = 0;
    for (std::size_t i = 0; i < text.size(); i += 4) {
        const int a = detail::base64_value(text[i]);
        const int b = detail::base64_value(text[i + 1]);
        const int c = text[i + 2] == '=' ? 0 : detail::base64_value(text[i + 2]);
        const int d = text[i + 3] == '=' ? 0 : detail::base64_value(text[i + 3]);
        const std::uint32_t v = (static_cast<std::uint32_t>(a) << 18) |
                                (static_cast<std::uint32_t>(b) << 12) |
                                (static_cast<std::uint32_t>(c) << 6) | static_cast<std::uint32_t>(d);
        chunk[used++] = static_cast<std::uint8_t>(v >> 16);
        if (text[i + 2] != '=') {
            chunk[used++] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
        }
        if (text[i + 3] != '=') {
            chunk[used++] = static_cast<std::uint8_t>(v & 0xFFu);
        }
        if (used + 3 > sizeof(chunk)) {
            sink(std::span<const std::uint8_t>(chunk, used));
            used = 0;
        }
    }
    if (used != 0) {
        sink(std::span<const std::uint8_t>(chunk, used));
    }
    return true;
}

} // namespace hp::project
