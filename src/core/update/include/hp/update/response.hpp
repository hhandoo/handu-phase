// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Decoder for the latest-release response (ADR 0012 item 8, ADR 0013 item 2).
//
// The response is untrusted. The decoder is total and bounded: it checks the length before it
// reads anything, validates the whole body as strict JSON (RFC 8259: UTF-8 without a byte-order
// mark, no comments, no trailing commas, no leading zeros, no lone surrogates, nothing after the
// top-level value) with a nesting limit, allocates no memory and runs in time linear in the
// input. It takes exactly one value from the body: the string member "tag_name" of the top-level
// object, which must occur exactly once and must be a valid release tag (version.hpp). A
// top-level "draft" or "prerelease" member that is true makes the response unusable. Every other
// member is validated and then ignored; no other text from the response is ever used.

#pragma once

#include "hp/update/version.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace hp::update {

/// Largest response body accepted, in bytes.
inline constexpr std::size_t kMaxResponseBytes = 128 * 1024;
/// Deepest nesting of arrays and objects accepted (the top-level object is depth 1).
inline constexpr std::size_t kMaxResponseDepth = 16;

enum class ResponseError : std::uint8_t {
    none = 0,
    too_large,       ///< longer than kMaxResponseBytes
    syntax,          ///< not strict JSON (offset says where)
    encoding,        ///< invalid UTF-8, or an escape that is not a valid code point
    too_deep,        ///< nesting beyond kMaxResponseDepth
    not_object,      ///< the top-level value is not an object
    missing_tag,     ///< no "tag_name" member
    duplicate_tag,   ///< "tag_name" occurs more than once
    tag_not_string,  ///< "tag_name" is not a string
    invalid_tag,     ///< "tag_name" is not a valid release tag
    not_a_release,   ///< "draft" or "prerelease" is true
};

[[nodiscard]] std::string_view response_error_name(ResponseError e) noexcept;

struct ResponseResult {
    ResponseError error = ResponseError::none;
    std::size_t offset = 0; ///< byte offset of a syntax or encoding error
    Version version;        ///< valid when error == none

    [[nodiscard]] bool ok() const noexcept { return error == ResponseError::none; }
};

[[nodiscard]] ResponseResult parse_latest_release(std::string_view body) noexcept;

} // namespace hp::update
