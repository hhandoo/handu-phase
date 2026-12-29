// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/plugin_api/types.hpp"

namespace hp::plugin {

namespace {

/// Length of the well-formed UTF-8 sequence at data[0..size), or 0 if it is not well formed
/// (truncated, overlong, a surrogate, above U+10FFFF, or NUL).
std::size_t utf8_sequence_length(const unsigned char* data, std::size_t size) noexcept {
    const unsigned char lead = data[0];
    if (lead == 0) {
        return 0;
    }
    if (lead < 0x80) {
        return 1;
    }
    std::size_t length = 0;
    std::uint32_t min_code = 0;
    std::uint32_t code = 0;
    if ((lead & 0xE0u) == 0xC0u) {
        length = 2;
        min_code = 0x80;
        code = lead & 0x1Fu;
    } else if ((lead & 0xF0u) == 0xE0u) {
        length = 3;
        min_code = 0x800;
        code = lead & 0x0Fu;
    } else if ((lead & 0xF8u) == 0xF0u) {
        length = 4;
        min_code = 0x10000;
        code = lead & 0x07u;
    } else {
        return 0;
    }
    if (length > size) {
        return 0;
    }
    for (std::size_t i = 1; i < length; ++i) {
        const unsigned char next = data[i];
        if ((next & 0xC0u) != 0x80u) {
            return 0;
        }
        code = (code << 6) | (next & 0x3Fu);
    }
    if (code < min_code || code > 0x10FFFFu || (code >= 0xD800u && code <= 0xDFFFu)) {
        return 0;
    }
    return length;
}

/// True if data[0..size) is the start of a multi-byte sequence that needs more than `size` bytes.
bool is_cut_sequence(const unsigned char* data, std::size_t size) noexcept {
    const unsigned char lead = data[0];
    std::size_t length = 0;
    if ((lead & 0xE0u) == 0xC0u) {
        length = 2;
    } else if ((lead & 0xF0u) == 0xE0u) {
        length = 3;
    } else if ((lead & 0xF8u) == 0xF0u) {
        length = 4;
    } else {
        return false;
    }
    if (size >= length) {
        return false;
    }
    for (std::size_t i = 1; i < size; ++i) {
        if ((data[i] & 0xC0u) != 0x80u) {
            return false;
        }
    }
    return true;
}

} // namespace

bool is_valid_utf8(const char* data, std::size_t size) noexcept {
    const auto* bytes = reinterpret_cast<const unsigned char*>(data);
    std::size_t i = 0;
    while (i < size) {
        const std::size_t length = utf8_sequence_length(bytes + i, size - i);
        if (length == 0) {
            return false;
        }
        i += length;
    }
    return true;
}

std::string bounded_utf8(const char* text, std::size_t max_bytes) {
    std::string out;
    if (text == nullptr) {
        return out;
    }
    std::size_t size = 0;
    while (size < max_bytes && text[size] != '\0') {
        ++size;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(text);
    out.reserve(size);
    std::size_t i = 0;
    while (i < size) {
        const std::size_t length = utf8_sequence_length(bytes + i, size - i);
        if (length == 0) {
            if (size == max_bytes && is_cut_sequence(bytes + i, size - i)) {
                break; // the limit fell inside a sequence: drop its start instead of replacing it
            }
            out.push_back('?');
            ++i;
            continue;
        }
        out.append(text + i, length);
        i += length;
    }
    return out;
}

} // namespace hp::plugin
