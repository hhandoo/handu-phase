// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for bounded JSON decoding: every limit, strictness rules and canonical text.

#include "hp/project/json.hpp"
#include "hp/project/limits.hpp"

#include <catch2/catch_test_macros.hpp>

#include <clocale>
#include <string>

using namespace hp::project;

namespace {

DecodeLimits generous() {
    return default_decode_limits();
}

DecodeError error_of(std::string_view text, const DecodeLimits& limits = generous()) {
    return decode_json(text, limits).error;
}

std::string nested_arrays(std::size_t depth) {
    return std::string(depth, '[') + std::string(depth, ']');
}

} // namespace

TEST_CASE("derived limits are consistent with the product maxima", "[project][json]") {
    const ProductMaxima m = product_maxima();
    const DecodeLimits l = default_decode_limits();
    CHECK(l.max_document_bytes == m.document_bytes);
    CHECK(l.max_string_bytes >= base64_length(m.inline_state_bytes));
    CHECK(l.max_string_bytes >= m.path_bytes);
    CHECK(l.max_array_elements >= m.notes);
    CHECK(l.max_array_elements >= m.automation_points);
    CHECK(l.max_values > std::uint64_t{m.notes} * 5);
    CHECK(l.max_memory_bytes > l.max_document_bytes);
}

TEST_CASE("decoding keeps member order and value types", "[project][json]") {
    const DecodeResult r = decode_json(R"({"b":1,"a":[true,null,2.5,"x"],"c":{"z":-3}})");
    REQUIRE(r.ok());
    const auto& members = r.value.get_ref<const Json::object_t&>();
    REQUIRE(members.size() == 3);
    auto it = members.begin();
    CHECK((it++)->first == "b");
    CHECK((it++)->first == "a");
    CHECK(it->first == "c");
    CHECK(r.value["a"][2].is_number_float());
    CHECK(r.value["c"]["z"].get<std::int64_t>() == -3);
    CHECK(r.values == 9);
}

TEST_CASE("each decoder limit rejects input just over it and accepts input at it", "[project][json]") {
    DecodeLimits l = generous();

    SECTION("document size") {
        l.max_document_bytes = 8;
        CHECK(error_of("[1,2,3]", l) == DecodeError::none);
        CHECK(error_of("[1,2,3,4]", l) == DecodeError::too_large);
    }
    SECTION("nesting depth") {
        l.max_depth = 64;
        CHECK(error_of(nested_arrays(64), l) == DecodeError::none);
        const DecodeResult r = decode_json(nested_arrays(65), l);
        CHECK(r.error == DecodeError::too_deep);
        CHECK(r.offset >= 64); // at the bracket that went one level too deep
        CHECK(r.offset <= 66);
        CHECK(error_of(nested_arrays(100'000), l) == DecodeError::too_deep);
    }
    SECTION("string and key length") {
        l.max_string_bytes = 4;
        CHECK(error_of(R"(["abcd"])", l) == DecodeError::none);
        CHECK(error_of(R"(["abcde"])", l) == DecodeError::string_too_long);
        CHECK(error_of(R"({"abcde":1})", l) == DecodeError::string_too_long);
        CHECK(error_of(R"(["\u00e9\u00e9"])", l) == DecodeError::none); // 4 bytes after unescaping
        CHECK(error_of(R"(["\u00e9\u00e9\u00e9"])", l) == DecodeError::string_too_long);
    }
    SECTION("array length") {
        l.max_array_elements = 3;
        CHECK(error_of("[1,2,3]", l) == DecodeError::none);
        CHECK(error_of("[1,2,3,4]", l) == DecodeError::array_too_long);
    }
    SECTION("object members") {
        l.max_object_members = 2;
        CHECK(error_of(R"({"a":1,"b":2})", l) == DecodeError::none);
        CHECK(error_of(R"({"a":1,"b":2,"c":3})", l) == DecodeError::object_too_large);
    }
    SECTION("total values") {
        l.max_values = 4;
        CHECK(error_of("[1,2,3]", l) == DecodeError::none);
        CHECK(error_of("[1,2,3,4]", l) == DecodeError::too_many_values);
    }
    SECTION("memory budget") {
        l.max_memory_bytes = 4096;
        CHECK(error_of("[1,2,3]", l) == DecodeError::none);
        std::string many = "[";
        for (int i = 0; i < 1000; ++i) {
            many += i == 0 ? "0" : ",0";
        }
        many += "]";
        CHECK(error_of(many, l) == DecodeError::memory_budget);
    }
}

TEST_CASE("duplicate keys are rejected in small and large objects", "[project][json]") {
    CHECK(error_of(R"({"a":1,"a":2})") == DecodeError::duplicate_key);
    CHECK(error_of(R"({"a":{"x":1},"b":{"x":1}})") == DecodeError::none); // same key, other objects
    std::string big = "{";
    for (int i = 0; i < 100; ++i) {
        big += (i ? ",\"k" : "\"k") + std::to_string(i) + "\":0";
    }
    CHECK(error_of(big + "}") == DecodeError::none);
    CHECK(error_of(big + ",\"k5\":1}") == DecodeError::duplicate_key);   // early key, after the switch to hashing
    CHECK(error_of(big + ",\"k99\":1}") == DecodeError::duplicate_key);
}

TEST_CASE("numbers must be finite and integers must fit 64 bits", "[project][json]") {
    CHECK(error_of("[9223372036854775807]") == DecodeError::none);
    CHECK(error_of("[-9223372036854775808]") == DecodeError::none);
    CHECK(error_of("[9223372036854775808]") == DecodeError::number_range);
    CHECK(error_of("[-9223372036854775809]") == DecodeError::number_range);
    CHECK(error_of("[18446744073709551616]") == DecodeError::number_range);
    CHECK(error_of("[1e999]") == DecodeError::number_range);
    CHECK(error_of("[-1e999]") == DecodeError::number_range);
    CHECK(error_of("[1.5e308]") == DecodeError::none);
    CHECK(error_of("[NaN]") == DecodeError::syntax);
    CHECK(error_of("[Infinity]") == DecodeError::syntax);
    CHECK(error_of("[-Infinity]") == DecodeError::syntax);
    CHECK(error_of("[01]") == DecodeError::syntax);
    CHECK(error_of("[+1]") == DecodeError::syntax);
    CHECK(error_of("[.5]") == DecodeError::syntax);
}

TEST_CASE("syntax errors and invalid UTF-8 are rejected", "[project][json]") {
    CHECK(error_of("") == DecodeError::syntax);
    CHECK(error_of("   ") == DecodeError::syntax);
    CHECK(error_of("{") == DecodeError::syntax);
    CHECK(error_of("[1,]") == DecodeError::syntax);
    CHECK(error_of("{\"a\":1,}") == DecodeError::syntax);
    CHECK(error_of("[1] [2]") == DecodeError::syntax);
    CHECK(error_of("[1] x") == DecodeError::syntax);
    CHECK(error_of("// comment\n[1]") == DecodeError::syntax);
    CHECK(error_of("['a']") == DecodeError::syntax);
    CHECK(error_of("[\"\xC3\"]") == DecodeError::syntax);           // truncated sequence
    CHECK(error_of("[\"\xED\xA0\x80\"]") == DecodeError::syntax);   // encoded surrogate
    CHECK(error_of("[\"\xC0\xAF\"]") == DecodeError::syntax);       // overlong
    CHECK(error_of("[\"\\ud800\"]") == DecodeError::syntax);        // unpaired escaped surrogate
    CHECK(error_of("[\"a\tb\"]") == DecodeError::syntax);           // raw control character
    CHECK(error_of(std::string("[\"a\0b\"]", 7)) == DecodeError::syntax);
    CHECK(error_of("\xC3\xA9[1]") == DecodeError::syntax);          // non-ASCII outside strings
    CHECK(error_of("[\"\\u00e9\"]") == DecodeError::none);
    CHECK(error_of("\xEF\xBB\xBF[1]") == DecodeError::none);        // a UTF-8 byte-order mark is skipped
}

TEST_CASE("canonical text is fixed, ordered and round-trips numbers exactly", "[project][json]") {
    const DecodeResult r =
        decode_json(R"({"z":{},"a":[],"n":[0.1,1.0,-0.0,1e300,5e-324,123456789012345678,-7],"s":"\u00e9\n"})");
    REQUIRE(r.ok());
    const std::string text = canonical_text(r.value);
    CHECK(text == "{\n"
                  "  \"z\": {},\n"
                  "  \"a\": [],\n"
                  "  \"n\": [\n"
                  "    0.1,\n"
                  "    1.0,\n"
                  "    -0.0,\n"
                  "    1e+300,\n"
                  "    5e-324,\n"
                  "    123456789012345678,\n"
                  "    -7\n"
                  "  ],\n"
                  "  \"s\": \"\xC3\xA9\\n\"\n"
                  "}\n");
    const DecodeResult again = decode_json(text);
    REQUIRE(again.ok());
    CHECK(canonical_text(again.value) == text);
}

TEST_CASE("decoding and canonical text do not depend on the C locale", "[project][json]") {
    const char* names[] = {"de_DE.UTF-8", "de_DE", "de-DE", "German_Germany.1252", "fr_FR.UTF-8"};
    const char* chosen = nullptr;
    for (const char* n : names) {
        if (std::setlocale(LC_NUMERIC, n) != nullptr) {
            chosen = n;
            break;
        }
    }
    if (chosen == nullptr) {
        SKIP("no locale with a decimal comma is installed");
    }
    const DecodeResult r = decode_json("[0.5,1234.25]");
    const std::string text = r.ok() ? canonical_text(r.value) : std::string();
    std::setlocale(LC_NUMERIC, "C");
    REQUIRE(r.ok());
    CHECK(r.value[0].get<double>() == 0.5);
    CHECK(r.value[1].get<double>() == 1234.25);
    CHECK(text == "[\n  0.5,\n  1234.25\n]\n");
}

TEST_CASE("syntax error offsets point at the offending byte", "[project][json]") {
    CHECK(decode_json("").offset == 0);
    CHECK(decode_json("[1,").offset == 3); // end of input
    CHECK(decode_json("[1,]").offset == 3);
    CHECK(decode_json("{\"a\" 1}").offset == 5);
    for (const char* text : {"", "[", "{\"a\":", "\"abc", "tru", "[1,2"}) {
        const DecodeResult r = decode_json(text);
        CHECK(r.error == DecodeError::syntax);
        CHECK(r.offset <= std::string_view(text).size());
    }
}
