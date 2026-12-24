// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/encoding.hpp"

namespace hp::project {

bool is_valid_utf8(std::string_view text) noexcept {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    const std::size_t n = text.size();
    std::size_t i = 0;
    while (i < n) {
        const unsigned c = p[i];
        if (c < 0x80u) {
            ++i;
            continue;
        }
        std::size_t len = 0;
        unsigned lo = 0x80u;
        unsigned hi = 0xBFu;
        if (c >= 0xC2u && c <= 0xDFu) {
            len = 2;
        } else if (c == 0xE0u) {
            len = 3;
            lo = 0xA0u; // no overlong three-byte forms
        } else if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            len = 3;
        } else if (c == 0xEDu) {
            len = 3;
            hi = 0x9Fu; // no UTF-16 surrogates
        } else if (c == 0xF0u) {
            len = 4;
            lo = 0x90u; // no overlong four-byte forms
        } else if (c >= 0xF1u && c <= 0xF3u) {
            len = 4;
        } else if (c == 0xF4u) {
            len = 4;
            hi = 0x8Fu; // nothing above U+10FFFF
        } else {
            return false;
        }
        if (n - i < len) {
            return false;
        }
        if (p[i + 1] < lo || p[i + 1] > hi) {
            return false;
        }
        for (std::size_t k = 2; k < len; ++k) {
            if (p[i + k] < 0x80u || p[i + k] > 0xBFu) {
                return false;
            }
        }
        i += len;
    }
    return true;
}

namespace detail {

int base64_value(char c) noexcept {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

} // namespace detail

std::optional<std::uint64_t> base64_decoded_length(std::string_view text) noexcept {
    if (text.size() % 4 != 0) {
        return std::nullopt;
    }
    if (text.empty()) {
        return std::uint64_t{0};
    }
    const std::size_t body = text.size() - 4;
    for (std::size_t i = 0; i < body; ++i) {
        if (detail::base64_value(text[i]) < 0) {
            return std::nullopt;
        }
    }
    // Last quantum: "xxxx", "xxx=" or "xx==". Unused bits before the padding must be zero so
    // that every byte sequence has exactly one encoding.
    const char a = text[body];
    const char b = text[body + 1];
    const char c = text[body + 2];
    const char d = text[body + 3];
    if (detail::base64_value(a) < 0 || detail::base64_value(b) < 0) {
        return std::nullopt;
    }
    std::uint64_t bytes = std::uint64_t{body / 4} * 3;
    if (c == '=') {
        if (d != '=' || (detail::base64_value(b) & 0x0F) != 0) {
            return std::nullopt;
        }
        return bytes + 1;
    }
    if (detail::base64_value(c) < 0) {
        return std::nullopt;
    }
    if (d == '=') {
        if ((detail::base64_value(c) & 0x03) != 0) {
            return std::nullopt;
        }
        return bytes + 2;
    }
    if (detail::base64_value(d) < 0) {
        return std::nullopt;
    }
    return bytes + 3;
}

std::string base64_encode(std::span<const std::uint8_t> bytes) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 3 <= bytes.size(); i += 3) {
        const std::uint32_t v = (std::uint32_t{bytes[i]} << 16) | (std::uint32_t{bytes[i + 1]} << 8) |
                                std::uint32_t{bytes[i + 2]};
        out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 6) & 0x3Fu]);
        out.push_back(kAlphabet[v & 0x3Fu]);
    }
    const std::size_t rest = bytes.size() - i;
    if (rest == 1) {
        const std::uint32_t v = std::uint32_t{bytes[i]} << 16;
        out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
        out.append("==");
    } else if (rest == 2) {
        const std::uint32_t v = (std::uint32_t{bytes[i]} << 16) | (std::uint32_t{bytes[i + 1]} << 8);
        out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 6) & 0x3Fu]);
        out.push_back('=');
    }
    return out;
}

std::string to_hex(std::span<const std::uint8_t> bytes) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const std::uint8_t b : bytes) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 0x0Fu]);
    }
    return out;
}

bool is_lower_hex(std::string_view text, std::size_t digits) noexcept {
    if (text.size() != digits) {
        return false;
    }
    for (const char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

} // namespace hp::project
