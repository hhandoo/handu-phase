// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/json.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace hp::project {

std::string_view decode_error_name(DecodeError e) noexcept {
    switch (e) {
    case DecodeError::none: return "none";
    case DecodeError::too_large: return "too_large";
    case DecodeError::syntax: return "syntax";
    case DecodeError::too_deep: return "too_deep";
    case DecodeError::string_too_long: return "string_too_long";
    case DecodeError::array_too_long: return "array_too_long";
    case DecodeError::object_too_large: return "object_too_large";
    case DecodeError::too_many_values: return "too_many_values";
    case DecodeError::memory_budget: return "memory_budget";
    case DecodeError::duplicate_key: return "duplicate_key";
    case DecodeError::number_range: return "number_range";
    }
    return "unknown";
}

namespace {

/// Forward iterator over the input that publishes how far the lexer has read, so that limit
/// errors raised from SAX callbacks can report a byte offset.
class CountingIterator {
public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = char;
    using difference_type = std::ptrdiff_t;
    using pointer = const char*;
    using reference = const char&;

    CountingIterator() = default;
    CountingIterator(const char* p, const char** cursor) noexcept : p_(p), cursor_(cursor) {}

    reference operator*() const noexcept { return *p_; }
    CountingIterator& operator++() noexcept {
        ++p_;
        *cursor_ = p_;
        return *this;
    }
    CountingIterator operator++(int) noexcept {
        CountingIterator old = *this;
        ++*this;
        return old;
    }
    friend bool operator==(const CountingIterator& a, const CountingIterator& b) noexcept {
        return a.p_ == b.p_;
    }

private:
    const char* p_ = nullptr;
    const char** cursor_ = nullptr;
};

// Estimated heap cost of tree parts, used for the memory budget.
constexpr std::uint64_t kValueCost = sizeof(Json);
constexpr std::uint64_t kMemberCost = sizeof(std::pair<const std::string, Json>);
constexpr std::uint64_t kSmallString = 15; // typical small-string buffer

std::uint64_t string_cost(std::size_t n) noexcept {
    return n > kSmallString ? static_cast<std::uint64_t>(n) + 1 : 0;
}

class BoundedSax {
public:
    using number_integer_t = Json::number_integer_t;
    using number_unsigned_t = Json::number_unsigned_t;
    using number_float_t = Json::number_float_t;
    using string_t = Json::string_t;
    using binary_t = Json::binary_t;

    BoundedSax(const DecodeLimits& limits, const char* begin, const char** cursor) noexcept
        : limits_(limits), begin_(begin), cursor_(cursor) {}

    bool null() { return put(Json(nullptr)); }
    bool boolean(bool v) { return put(Json(v)); }
    bool number_integer(number_integer_t v) { return put(Json(v)); }
    bool number_unsigned(number_unsigned_t v) {
        if (v > static_cast<number_unsigned_t>(std::numeric_limits<std::int64_t>::max())) {
            return fail(DecodeError::number_range, "integer outside the signed 64-bit range");
        }
        return put(Json(static_cast<std::int64_t>(v)));
    }
    bool number_float(number_float_t v, const string_t& token) {
        if (!std::isfinite(v)) {
            return fail(DecodeError::number_range, "non-finite number");
        }
        // The lexer turns integer literals outside the 64-bit range into doubles; a document
        // integer must fit exactly.
        if (token.find_first_of(".eE") == string_t::npos) {
            return fail(DecodeError::number_range, "integer outside the signed 64-bit range");
        }
        return put(Json(v));
    }
    bool string(string_t& v) {
        if (v.size() > limits_.max_string_bytes) {
            return fail(DecodeError::string_too_long, "string longer than the limit");
        }
        if (!charge(string_cost(v.size()))) {
            return false;
        }
        return put(Json(std::move(v)));
    }
    bool binary(binary_t&) { return fail(DecodeError::syntax, "binary values are not JSON"); }

    bool start_object(std::size_t) { return open(Json::object(), true); }
    bool start_array(std::size_t) { return open(Json::array(), false); }

    bool key(string_t& k) {
        Frame& f = frames_.back();
        if (k.size() > limits_.max_string_bytes) {
            return fail(DecodeError::string_too_long, "key longer than the limit");
        }
        if (f.count >= limits_.max_object_members) {
            return fail(DecodeError::object_too_large, "object has more members than the limit");
        }
        auto& members = f.node->get_ref<Json::object_t&>();
        // Small objects: linear scan. Larger objects switch to a hash set, so the check stays
        // linear in the number of members overall.
        constexpr std::size_t kLinearMembers = 16;
        if (f.keys) {
            if (!f.keys->insert(k).second) {
                return fail(DecodeError::duplicate_key, "duplicate key");
            }
        } else {
            for (const auto& m : members) {
                if (m.first == k) {
                    return fail(DecodeError::duplicate_key, "duplicate key");
                }
            }
            if (members.size() + 1 > kLinearMembers) {
                f.keys = std::make_unique<std::unordered_set<std::string>>();
                f.keys->reserve(members.size() * 2 + 2);
                for (const auto& m : members) {
                    f.keys->insert(m.first);
                }
                f.keys->insert(k);
            }
        }
        if (!charge(kMemberCost + string_cost(k.size()))) {
            return false;
        }
        // Append directly: the duplicate check above already ran, and ordered_map's own
        // emplace would search the members again.
        members.Container::emplace_back(std::move(k), Json());
        slot_ = &members.back().second;
        ++f.count;
        return true;
    }

    bool end_object() { return close(); }
    bool end_array() { return close(); }

    bool parse_error(std::size_t position, const std::string&, const nlohmann::detail::exception& ex) {
        if (error_ == DecodeError::none) {
            // 406: a number that overflows a double ("1e999").
            error_ = ex.id == 406 ? DecodeError::number_range : DecodeError::syntax;
            // `position` counts the characters read, end of input included: the offending
            // byte is the one before it.
            offset_ = position > 0 ? position - 1 : 0;
            message_ = ex.what();
        }
        return false;
    }

    Json take_root() { return std::move(root_); }
    [[nodiscard]] DecodeError error() const noexcept { return error_; }
    [[nodiscard]] std::uint64_t offset() const noexcept { return offset_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }
    [[nodiscard]] std::uint64_t values() const noexcept { return values_; }
    [[nodiscard]] std::uint64_t memory() const noexcept { return memory_; }

private:
    struct Frame {
        Json* node = nullptr;
        bool object = false;
        std::uint64_t count = 0;
        std::unique_ptr<std::unordered_set<std::string>> keys;
    };

    bool fail(DecodeError e, const char* what) {
        if (error_ == DecodeError::none) {
            error_ = e;
            offset_ = static_cast<std::uint64_t>(*cursor_ - begin_);
            message_ = what;
        }
        return false;
    }

    bool charge(std::uint64_t bytes) {
        memory_ += bytes;
        if (memory_ > limits_.max_memory_bytes) {
            return fail(DecodeError::memory_budget, "decoded tree exceeds the memory budget");
        }
        return true;
    }

    /// Stores a value at the current insertion point and returns where it went.
    Json* place(Json&& v) {
        if (++values_ > limits_.max_values) {
            fail(DecodeError::too_many_values, "document has more values than the limit");
            return nullptr;
        }
        if (!charge(kValueCost)) {
            return nullptr;
        }
        if (frames_.empty()) {
            if (have_root_) {
                fail(DecodeError::syntax, "more than one top-level value");
                return nullptr;
            }
            have_root_ = true;
            root_ = std::move(v);
            return &root_;
        }
        Frame& f = frames_.back();
        if (f.object) {
            Json* target = slot_;
            slot_ = nullptr;
            *target = std::move(v);
            return target;
        }
        if (f.count >= limits_.max_array_elements) {
            fail(DecodeError::array_too_long, "array has more elements than the limit");
            return nullptr;
        }
        ++f.count;
        auto& elements = f.node->get_ref<Json::array_t&>();
        elements.push_back(std::move(v));
        return &elements.back();
    }

    bool put(Json&& v) { return place(std::move(v)) != nullptr; }

    bool open(Json&& container, bool object) {
        if (frames_.size() + 1 > limits_.max_depth) {
            return fail(DecodeError::too_deep, "nesting deeper than the limit");
        }
        Json* node = place(std::move(container));
        if (node == nullptr) {
            return false;
        }
        Frame f;
        f.node = node;
        f.object = object;
        frames_.push_back(std::move(f));
        return true;
    }

    bool close() {
        frames_.pop_back();
        return true;
    }

    const DecodeLimits& limits_;
    const char* begin_;
    const char** cursor_;
    Json root_;
    bool have_root_ = false;
    std::vector<Frame> frames_;
    Json* slot_ = nullptr;
    DecodeError error_ = DecodeError::none;
    std::uint64_t offset_ = 0;
    std::string message_;
    std::uint64_t values_ = 0;
    std::uint64_t memory_ = 0;
};

} // namespace

DecodeResult decode_json(std::string_view text, const DecodeLimits& limits) {
    DecodeResult result;
    if (text.size() > limits.max_document_bytes) {
        result.error = DecodeError::too_large;
        result.offset = limits.max_document_bytes;
        result.message = "document longer than the limit";
        return result;
    }
    const char* begin = text.data();
    const char* cursor = begin;
    BoundedSax sax(limits, begin, &cursor);
    try {
        const bool ok = Json::sax_parse(CountingIterator(begin, &cursor),
                                        CountingIterator(begin + text.size(), &cursor), &sax,
                                        Json::input_format_t::json, /*strict=*/true,
                                        /*ignore_comments=*/false);
        result.values = sax.values();
        result.memory_estimate = sax.memory();
        if (!ok || sax.error() != DecodeError::none) {
            result.error = sax.error() == DecodeError::none ? DecodeError::syntax : sax.error();
            result.offset = std::min<std::uint64_t>(sax.offset(), text.size());
            result.message = sax.message();
            return result;
        }
        result.value = sax.take_root();
    } catch (const std::bad_alloc&) {
        result = DecodeResult{};
        result.error = DecodeError::memory_budget;
        result.message = "out of memory while decoding";
    }
    return result;
}

std::string canonical_text(const Json& value) {
    std::string text = value.dump(2, ' ', /*ensure_ascii=*/false, Json::error_handler_t::strict);
    text.push_back('\n');
    return text;
}

} // namespace hp::project
