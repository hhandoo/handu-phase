// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp::scan::Sha256 against the FIPS 180-4 example vectors.

#include "hp/scan/sha256.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using hp::scan::Sha256;
using hp::scan::to_hex;

namespace {

std::string hash_text(std::string_view text) {
    Sha256 hash;
    hash.update(text.data(), text.size());
    return to_hex(hash.finish());
}

} // namespace

TEST_CASE("SHA-256 matches the standard test vectors", "[scan][sha256]") {
    CHECK(hash_text("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(hash_text("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(hash_text("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(hash_text("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrs"
                    "mnopqrstnopqrstu") == "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
}

TEST_CASE("SHA-256 of a million 'a' fed in uneven pieces", "[scan][sha256]") {
    const std::string block(997, 'a');
    Sha256 hash;
    std::size_t left = 1'000'000;
    while (left != 0) {
        const std::size_t take = left < block.size() ? left : block.size();
        hash.update(block.data(), take);
        left -= take;
    }
    CHECK(to_hex(hash.finish()) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST_CASE("SHA-256 is independent of how the input is split", "[scan][sha256]") {
    std::vector<std::byte> data(1000);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<std::byte>((i * 131u + 7u) & 0xFFu);
    }
    const auto whole = Sha256::of(data);
    for (std::size_t split = 0; split <= data.size(); split += 37) {
        Sha256 hash;
        hash.update(std::span<const std::byte>(data).first(split));
        hash.update(std::span<const std::byte>(data).subspan(split));
        REQUIRE(hash.finish() == whole);
    }
}
