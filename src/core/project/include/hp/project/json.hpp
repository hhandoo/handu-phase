// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Bounded JSON decoding for project documents (ADR 0006, item 3).
//
// The decoder runs nlohmann/json's iterative SAX parser and builds an insertion-ordered tree
// itself, so that every limit is checked while the input is read and nothing larger than the
// limits is ever allocated. It rejects, in addition to JSON syntax errors:
//   * input longer than max_document_bytes (checked before parsing starts);
//   * nesting deeper than max_depth;
//   * strings or keys longer than max_string_bytes;
//   * arrays or objects with more members than allowed;
//   * more values in total than max_values, or a tree whose estimated size exceeds
//     max_memory_bytes;
//   * duplicate keys in an object;
//   * integers outside the signed 64-bit range and non-finite numbers;
//   * invalid UTF-8 anywhere (the library's lexer checks strings; any other non-ASCII byte is
//     a syntax error).
// Work is linear in the input length: duplicate keys are detected with a per-object hash set.

#pragma once

#include "hp/project/limits.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hp::project {

/// Insertion-ordered JSON tree: unknown keys keep their original order.
using Json = nlohmann::ordered_json;

enum class DecodeError : std::uint8_t {
    none = 0,
    too_large,         ///< input longer than max_document_bytes
    syntax,            ///< not JSON (includes invalid UTF-8 and trailing content)
    too_deep,          ///< nesting deeper than max_depth
    string_too_long,   ///< string or key longer than max_string_bytes
    array_too_long,    ///< array with more than max_array_elements elements
    object_too_large,  ///< object with more than max_object_members members
    too_many_values,   ///< more than max_values values
    memory_budget,     ///< estimated tree size above max_memory_bytes
    duplicate_key,     ///< the same key twice in one object
    number_range,      ///< integer outside int64, or non-finite number
};

/// Short stable name of an error code (for messages and test corpora).
[[nodiscard]] std::string_view decode_error_name(DecodeError e) noexcept;

struct DecodeResult {
    Json value;                    ///< the tree; null unless error == none
    DecodeError error = DecodeError::none;
    std::uint64_t offset = 0;      ///< byte offset of the error in the input
    std::string message;           ///< human-readable detail (never contains input bytes
                                   ///< beyond a short, escaped excerpt)
    std::uint64_t values = 0;      ///< values decoded
    std::uint64_t memory_estimate = 0;

    [[nodiscard]] bool ok() const noexcept { return error == DecodeError::none; }
};

/// Decodes `text` within `limits`. Never throws for any input; std::bad_alloc is reported as
/// memory_budget.
[[nodiscard]] DecodeResult decode_json(std::string_view text,
                                       const DecodeLimits& limits = default_decode_limits());

/// Canonical text of a tree: two-space indentation, keys in tree order, numbers in shortest
/// round-trip form independent of the locale, non-ASCII characters written as UTF-8, a final
/// newline. The tree must contain valid UTF-8 only (decode_json guarantees that).
[[nodiscard]] std::string canonical_text(const Json& value);

} // namespace hp::project
