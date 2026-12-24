// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the project format's text helpers: UTF-8 validation, base64 and SHA-256.

#include "hp/project/encoding.hpp"
#include "hp/project/sha256.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

using namespace hp::project;

TEST_CASE("UTF-8 validation accepts well-formed text and rejects every malformed class", "[project][encoding]") {
    CHECK(is_valid_utf8(""));
    CHECK(is_valid_utf8("plain ASCII"));
    CHECK(is_valid_utf8("\xC3\xA9"));             // U+00E9
    CHECK(is_valid_utf8("\xE2\x82\xAC"));         // U+20AC
    CHECK(is_valid_utf8("\xF0\x9F\x8E\xB5"));     // U+1F3B5
    CHECK(is_valid_utf8("\xF4\x8F\xBF\xBF"));     // U+10FFFF
    CHECK(is_valid_utf8(std::string("a\0b", 3))); // NUL is valid UTF-8 (rejected elsewhere)

    CHECK_FALSE(is_valid_utf8("\x80"));             // lone continuation byte
    CHECK_FALSE(is_valid_utf8("\xC0\xAF"));         // overlong two-byte form
    CHECK_FALSE(is_valid_utf8("\xC1\xBF"));         // overlong two-byte form
    CHECK_FALSE(is_valid_utf8("\xE0\x80\xAF"));     // overlong three-byte form
    CHECK_FALSE(is_valid_utf8("\xF0\x80\x80\xAF")); // overlong four-byte form
    CHECK_FALSE(is_valid_utf8("\xED\xA0\x80"));     // UTF-16 surrogate U+D800
    CHECK_FALSE(is_valid_utf8("\xED\xBF\xBF"));     // UTF-16 surrogate U+DFFF
    CHECK_FALSE(is_valid_utf8("\xF4\x90\x80\x80")); // above U+10FFFF
    CHECK_FALSE(is_valid_utf8("\xF5\x80\x80\x80")); // invalid lead byte
    CHECK_FALSE(is_valid_utf8("\xFF"));
    CHECK_FALSE(is_valid_utf8("\xC3"));             // truncated
    CHECK_FALSE(is_valid_utf8("\xE2\x82"));         // truncated
    CHECK_FALSE(is_valid_utf8("\xE2\x28\xA1"));     // bad continuation
}

TEST_CASE("base64 follows RFC 4648 and accepts only the canonical encoding", "[project][encoding]") {
    const std::vector<std::pair<std::string, std::string>> vectors = {
        {"", ""},          {"f", "Zg=="},         {"fo", "Zm8="},       {"foo", "Zm9v"},
        {"foob", "Zm9vYg=="}, {"fooba", "Zm9vYmE="}, {"foobar", "Zm9vYmFy"}};
    for (const auto& [plain, encoded] : vectors) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(plain.data());
        CHECK(base64_encode(std::span<const std::uint8_t>(p, plain.size())) == encoded);
        const auto len = base64_decoded_length(encoded);
        REQUIRE(len);
        CHECK(*len == plain.size());
        std::string decoded;
        CHECK(base64_decode_chunks(encoded, [&](std::span<const std::uint8_t> c) {
            decoded.append(reinterpret_cast<const char*>(c.data()), c.size());
        }));
        CHECK(decoded == plain);
    }
    CHECK_FALSE(base64_decoded_length("Zg="));      // length not a multiple of four
    CHECK_FALSE(base64_decoded_length("Zh=="));     // non-zero padding bits
    CHECK_FALSE(base64_decoded_length("Zm9="));     // non-zero padding bits
    CHECK_FALSE(base64_decoded_length("Z==="));
    CHECK_FALSE(base64_decoded_length("Zg==Zg==")); // padding in the middle
    CHECK_FALSE(base64_decoded_length("Zm9v\n"));
    CHECK_FALSE(base64_decoded_length("Zm-v"));     // URL-safe alphabet is not accepted

    // Large input crosses the decoder's chunk boundary many times.
    std::string big(100'003, '\0');
    for (std::size_t i = 0; i < big.size(); ++i) {
        big[i] = static_cast<char>((i * 7919u) & 0xFFu);
    }
    const std::string enc =
        base64_encode(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(big.data()), big.size()));
    std::string back;
    REQUIRE(base64_decode_chunks(enc, [&](std::span<const std::uint8_t> c) {
        back.append(reinterpret_cast<const char*>(c.data()), c.size());
    }));
    CHECK(back == big);
}

TEST_CASE("SHA-256 matches the FIPS 180-4 test vectors", "[project][encoding]") {
    CHECK(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    const std::string million(1'000'000, 'a');
    CHECK(sha256_hex(million) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    // Feeding the same bytes in uneven pieces gives the same digest.
    Sha256 h;
    std::size_t at = 0;
    for (std::size_t piece = 1; at < million.size(); piece = piece * 3 % 997 + 1) {
        const std::size_t n = std::min(piece, million.size() - at);
        h.update(std::string_view(million).substr(at, n));
        at += n;
    }
    CHECK(to_hex(h.finish()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("hex helpers", "[project][encoding]") {
    const std::uint8_t bytes[] = {0x00, 0x7f, 0xa5, 0xff};
    CHECK(to_hex(bytes) == "007fa5ff");
    CHECK(is_lower_hex("007fa5ff", 8));
    CHECK_FALSE(is_lower_hex("007FA5FF", 8));
    CHECK_FALSE(is_lower_hex("007fa5f", 8));
    CHECK_FALSE(is_lower_hex("007fa5fg", 8));
}
