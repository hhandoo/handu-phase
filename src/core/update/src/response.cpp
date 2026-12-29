// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/update/response.hpp"

#include <array>

namespace hp::update {

std::string_view response_error_name(ResponseError e) noexcept {
    switch (e) {
    case ResponseError::none: return "none";
    case ResponseError::too_large: return "too_large";
    case ResponseError::syntax: return "syntax";
    case ResponseError::encoding: return "encoding";
    case ResponseError::too_deep: return "too_deep";
    case ResponseError::not_object: return "not_object";
    case ResponseError::missing_tag: return "missing_tag";
    case ResponseError::duplicate_tag: return "duplicate_tag";
    case ResponseError::tag_not_string: return "tag_not_string";
    case ResponseError::invalid_tag: return "invalid_tag";
    case ResponseError::not_a_release: return "not_a_release";
    }
    return "unknown";
}

namespace {

// Decoded string content kept for the few strings the decoder looks at (top-level keys and the
// tag value). Anything longer than the buffer only sets `overflow`.
struct Capture {
    std::array<char, kMaxTagLength> data{};
    std::size_t size = 0;
    bool overflow = false;

    void push(char c) noexcept {
        if (size < data.size()) {
            data[size++] = c;
        } else {
            overflow = true;
        }
    }
    [[nodiscard]] std::string_view view() const noexcept { return {data.data(), size}; }
    [[nodiscard]] bool equals(std::string_view s) const noexcept { return !overflow && view() == s; }
};

enum class TopKey : std::uint8_t { other, tag_name, draft, prerelease };

class Parser {
public:
    explicit Parser(std::string_view text) noexcept : text_(text) {}

    ResponseResult run() noexcept {
        skip_ws();
        if (at_end()) {
            return fail(ResponseError::syntax);
        }
        if (peek() != '{') {
            // Validate anyway so that a malformed body reports a syntax error first.
            if (!value(1, nullptr, nullptr)) {
                return result_;
            }
            return fail(ResponseError::not_object);
        }
        if (!top_object()) {
            return result_;
        }
        skip_ws();
        if (!at_end()) {
            return fail(ResponseError::syntax);
        }
        if (tag_count_ == 0) {
            return fail(ResponseError::missing_tag);
        }
        if (tag_count_ > 1) {
            return fail(ResponseError::duplicate_tag);
        }
        if (!tag_is_string_) {
            return fail(ResponseError::tag_not_string);
        }
        if (draft_or_prerelease_) {
            return fail(ResponseError::not_a_release);
        }
        if (tag_.overflow) {
            return fail(ResponseError::invalid_tag);
        }
        const std::optional<Version> v = parse_tag(tag_.view());
        if (!v) {
            return fail(ResponseError::invalid_tag);
        }
        result_.version = *v;
        return result_;
    }

private:
    [[nodiscard]] bool at_end() const noexcept { return pos_ >= text_.size(); }
    [[nodiscard]] char peek() const noexcept { return text_[pos_]; }
    [[nodiscard]] unsigned char byte_at(std::size_t i) const noexcept {
        return static_cast<unsigned char>(text_[i]);
    }

    ResponseResult fail(ResponseError e) noexcept {
        if (result_.error == ResponseError::none) {
            result_.error = e;
            result_.offset = pos_;
        }
        return result_;
    }
    bool error(ResponseError e) noexcept {
        fail(e);
        return false;
    }

    void skip_ws() noexcept {
        while (!at_end()) {
            const char c = peek();
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                return;
            }
            ++pos_;
        }
    }

    bool expect(char c) noexcept {
        if (at_end() || peek() != c) {
            return error(ResponseError::syntax);
        }
        ++pos_;
        return true;
    }

    bool literal(std::string_view word) noexcept {
        if (text_.size() - pos_ < word.size() || text_.substr(pos_, word.size()) != word) {
            return error(ResponseError::syntax);
        }
        pos_ += word.size();
        return true;
    }

    static void append_utf8(Capture& cap, std::uint32_t cp) noexcept {
        if (cp < 0x80) {
            cap.push(static_cast<char>(cp));
        } else if (cp < 0x800) {
            cap.push(static_cast<char>(0xC0 | (cp >> 6)));
            cap.push(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            cap.push(static_cast<char>(0xE0 | (cp >> 12)));
            cap.push(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            cap.push(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            cap.push(static_cast<char>(0xF0 | (cp >> 18)));
            cap.push(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            cap.push(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            cap.push(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    bool hex4(std::uint32_t& out) noexcept {
        if (text_.size() - pos_ < 4) {
            return error(ResponseError::syntax);
        }
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            std::uint32_t d = 0;
            if (c >= '0' && c <= '9') {
                d = static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                --pos_;
                return error(ResponseError::syntax);
            }
            v = (v << 4) | d;
        }
        out = v;
        return true;
    }

    // One raw UTF-8 sequence starting with a byte >= 0x80 (RFC 3629, table 3-7 of Unicode).
    bool utf8_sequence(Capture* cap) noexcept {
        const unsigned char b0 = byte_at(pos_);
        std::size_t len = 0;
        unsigned char lo = 0x80;
        unsigned char hi = 0xBF;
        if (b0 >= 0xC2 && b0 <= 0xDF) {
            len = 2;
        } else if (b0 == 0xE0) {
            len = 3; lo = 0xA0;
        } else if ((b0 >= 0xE1 && b0 <= 0xEC) || b0 == 0xEE || b0 == 0xEF) {
            len = 3;
        } else if (b0 == 0xED) {
            len = 3; hi = 0x9F; // no surrogates
        } else if (b0 == 0xF0) {
            len = 4; lo = 0x90;
        } else if (b0 >= 0xF1 && b0 <= 0xF3) {
            len = 4;
        } else if (b0 == 0xF4) {
            len = 4; hi = 0x8F;
        } else {
            return error(ResponseError::encoding);
        }
        if (text_.size() - pos_ < len) {
            return error(ResponseError::encoding);
        }
        for (std::size_t i = 1; i < len; ++i) {
            const unsigned char b = byte_at(pos_ + i);
            const unsigned char min = (i == 1) ? lo : 0x80;
            const unsigned char max = (i == 1) ? hi : 0xBF;
            if (b < min || b > max) {
                pos_ += i;
                return error(ResponseError::encoding);
            }
        }
        if (cap != nullptr) {
            for (std::size_t i = 0; i < len; ++i) {
                cap->push(text_[pos_ + i]);
            }
        }
        pos_ += len;
        return true;
    }

    // A string starting at the opening quote. Decoded content goes to `cap` if given.
    bool string(Capture* cap) noexcept {
        if (!expect('"')) {
            return false;
        }
        while (true) {
            if (at_end()) {
                return error(ResponseError::syntax);
            }
            const unsigned char c = byte_at(pos_);
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c < 0x20) {
                return error(ResponseError::syntax);
            }
            if (c >= 0x80) {
                if (!utf8_sequence(cap)) {
                    return false;
                }
                continue;
            }
            if (c != '\\') {
                if (cap != nullptr) {
                    cap->push(static_cast<char>(c));
                }
                ++pos_;
                continue;
            }
            ++pos_;
            if (at_end()) {
                return error(ResponseError::syntax);
            }
            const char e = text_[pos_++];
            char simple = 0;
            switch (e) {
            case '"': simple = '"'; break;
            case '\\': simple = '\\'; break;
            case '/': simple = '/'; break;
            case 'b': simple = '\b'; break;
            case 'f': simple = '\f'; break;
            case 'n': simple = '\n'; break;
            case 'r': simple = '\r'; break;
            case 't': simple = '\t'; break;
            case 'u': {
                std::uint32_t cp = 0;
                if (!hex4(cp)) {
                    return false;
                }
                if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return error(ResponseError::encoding); // lone low surrogate
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (text_.size() - pos_ < 2 || text_[pos_] != '\\' || text_[pos_ + 1] != 'u') {
                        return error(ResponseError::encoding); // lone high surrogate
                    }
                    pos_ += 2;
                    std::uint32_t low = 0;
                    if (!hex4(low)) {
                        return false;
                    }
                    if (low < 0xDC00 || low > 0xDFFF) {
                        return error(ResponseError::encoding);
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                }
                if (cap != nullptr) {
                    append_utf8(*cap, cp);
                }
                continue;
            }
            default:
                --pos_;
                return error(ResponseError::syntax);
            }
            if (cap != nullptr) {
                cap->push(simple);
            }
        }
    }

    bool digits() noexcept {
        const std::size_t start = pos_;
        while (!at_end() && peek() >= '0' && peek() <= '9') {
            ++pos_;
        }
        if (pos_ == start) {
            return error(ResponseError::syntax);
        }
        return true;
    }

    bool number() noexcept {
        if (!at_end() && peek() == '-') {
            ++pos_;
        }
        if (at_end()) {
            return error(ResponseError::syntax);
        }
        if (peek() == '0') {
            ++pos_;
            if (!at_end() && peek() >= '0' && peek() <= '9') {
                return error(ResponseError::syntax); // leading zero
            }
        } else if (!digits()) {
            return false;
        }
        if (!at_end() && peek() == '.') {
            ++pos_;
            if (!digits()) {
                return false;
            }
        }
        if (!at_end() && (peek() == 'e' || peek() == 'E')) {
            ++pos_;
            if (!at_end() && (peek() == '+' || peek() == '-')) {
                ++pos_;
            }
            if (!digits()) {
                return false;
            }
        }
        return true;
    }

    // Any value at nesting level `depth` (the level a container opened here would have).
    // `cap` receives the content if the value is a string; `is_true` is set for the literal true.
    bool value(std::size_t depth, Capture* cap, bool* is_string, bool* is_true = nullptr) noexcept {
        if (at_end()) {
            return error(ResponseError::syntax);
        }
        const char c = peek();
        switch (c) {
        case '{':
            return container(depth, '{', '}');
        case '[':
            return container(depth, '[', ']');
        case '"':
            if (is_string != nullptr) {
                *is_string = true;
            }
            return string(cap);
        case 't':
            if (is_true != nullptr) {
                *is_true = true;
            }
            return literal("true");
        case 'f':
            return literal("false");
        case 'n':
            return literal("null");
        default:
            if (c == '-' || (c >= '0' && c <= '9')) {
                return number();
            }
            return error(ResponseError::syntax);
        }
    }

    // A nested object or array (not the top-level object).
    bool container(std::size_t depth, char open, char close) noexcept {
        if (depth > kMaxResponseDepth) {
            return error(ResponseError::too_deep);
        }
        if (!expect(open)) {
            return false;
        }
        skip_ws();
        if (!at_end() && peek() == close) {
            ++pos_;
            return true;
        }
        while (true) {
            skip_ws();
            if (open == '{') {
                if (!string(nullptr)) {
                    return false;
                }
                skip_ws();
                if (!expect(':')) {
                    return false;
                }
                skip_ws();
            }
            if (!value(depth + 1, nullptr, nullptr)) {
                return false;
            }
            skip_ws();
            if (at_end()) {
                return error(ResponseError::syntax);
            }
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            return expect(close);
        }
    }

    bool top_object() noexcept {
        if (!expect('{')) {
            return false;
        }
        skip_ws();
        if (!at_end() && peek() == '}') {
            ++pos_;
            return true;
        }
        while (true) {
            skip_ws();
            Capture key;
            if (!string(&key)) {
                return false;
            }
            TopKey which = TopKey::other;
            if (key.equals("tag_name")) {
                which = TopKey::tag_name;
            } else if (key.equals("draft")) {
                which = TopKey::draft;
            } else if (key.equals("prerelease")) {
                which = TopKey::prerelease;
            }
            skip_ws();
            if (!expect(':')) {
                return false;
            }
            skip_ws();
            bool is_string = false;
            bool is_true = false;
            if (which == TopKey::tag_name) {
                ++tag_count_;
                Capture value_capture;
                if (!value(2, &value_capture, &is_string)) {
                    return false;
                }
                if (tag_count_ == 1) {
                    tag_ = value_capture;
                    tag_is_string_ = is_string;
                }
            } else {
                if (!value(2, nullptr, nullptr, &is_true)) {
                    return false;
                }
                if (which != TopKey::other && is_true) {
                    draft_or_prerelease_ = true;
                }
            }
            skip_ws();
            if (at_end()) {
                return error(ResponseError::syntax);
            }
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            return expect('}');
        }
    }

    std::string_view text_;
    std::size_t pos_ = 0;
    ResponseResult result_;
    Capture tag_;
    std::size_t tag_count_ = 0;
    bool tag_is_string_ = false;
    bool draft_or_prerelease_ = false;
};

} // namespace

ResponseResult parse_latest_release(std::string_view body) noexcept {
    if (body.size() > kMaxResponseBytes) {
        ResponseResult r;
        r.error = ResponseError::too_large;
        return r;
    }
    Parser parser(body);
    return parser.run();
}

} // namespace hp::update
