// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the scanner protocol: framing, round trips, limits and the total decoder.

#include "hp/plugin_api/types.hpp"
#include "hp/scan/protocol.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

using namespace hp::scan;

namespace {

PluginInfo sample_info() {
    PluginInfo info;
    info.descriptor.id = "org.example.test";
    info.descriptor.name = "Test \xC3\xA9"; // UTF-8 e-acute
    info.descriptor.vendor = "Vendor";
    info.descriptor.version = "1.2.3";
    info.descriptor.description = "Description";
    info.descriptor.features = {"audio-effect", "stereo"};
    info.layout.inputs = {2, 1};
    info.layout.outputs = {2};
    info.flags = kInfoInstantiated | kInfoHasState;
    info.format_major = 1;
    info.format_minor = 2;
    info.format_revision = 11;
    return info;
}

std::vector<Message> sample_messages() {
    return {
        HelloMsg{kProtocolVersion, 1234},
        BeginMsg{7},
        HeartbeatMsg{7},
        PluginMsg{7, sample_info()},
        EndMsg{7, ProbeResult::LoadFailed, 126, "detail"},
        ProbeMsg{8, "C:/plugins/x.clap"},
        QuitMsg{},
    };
}

std::vector<std::byte> u32_bytes(std::uint32_t value) {
    std::vector<std::byte> out;
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFFu));
    }
    return out;
}

} // namespace

TEST_CASE("every message survives an encode and decode round trip", "[scan][protocol]") {
    std::vector<std::byte> stream;
    const std::vector<Message> messages = sample_messages();
    for (const Message& message : messages) {
        REQUIRE(encode(message, stream));
    }
    // Feed one byte at a time: framing must not depend on how the stream is cut.
    FrameReader reader;
    std::vector<Message> decoded;
    for (const std::byte b : stream) {
        REQUIRE(reader.feed(std::span<const std::byte>(&b, 1)));
        Message message;
        while (reader.next(message) == FrameReader::Status::Ready) {
            decoded.push_back(message);
        }
    }
    REQUIRE(reader.error() == DecodeError::None);
    REQUIRE(decoded.size() == messages.size());
    for (std::size_t i = 0; i < messages.size(); ++i) {
        CHECK(decoded[i] == messages[i]);
    }
    CHECK(reader.buffered() == 0);
}

TEST_CASE("the encoder refuses values over the limits", "[scan][protocol]") {
    std::vector<std::byte> out;
    PluginInfo info = sample_info();
    info.descriptor.name.assign(hp::plugin::kMaxNameBytes + 1, 'n');
    CHECK_FALSE(encode(PluginMsg{1, info}, out));
    info = sample_info();
    info.descriptor.id.clear();
    CHECK_FALSE(encode(PluginMsg{1, info}, out));
    info = sample_info();
    info.layout.inputs.assign(hp::plugin::kMaxPorts + 1, 2);
    CHECK_FALSE(encode(PluginMsg{1, info}, out));
    info = sample_info();
    info.descriptor.vendor = "bad \xFF utf8";
    CHECK_FALSE(encode(PluginMsg{1, info}, out));
    CHECK_FALSE(encode(ProbeMsg{1, std::string(kMaxPathBytes + 1, 'p')}, out));
    CHECK_FALSE(encode(ProbeMsg{1, ""}, out));
    CHECK_FALSE(encode(EndMsg{1, static_cast<ProbeResult>(200), 0, ""}, out));
    CHECK(out.empty());
}

TEST_CASE("the frame reader rejects an oversized frame from its header alone", "[scan][protocol]") {
    FrameReader reader;
    const std::vector<std::byte> header = {std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0x7F},
                                           std::byte{static_cast<std::uint8_t>(MessageType::Hello)}};
    REQUIRE(reader.feed(header));
    Message message;
    CHECK(reader.next(message) == FrameReader::Status::Error);
    CHECK(reader.error() == DecodeError::FrameTooLarge);
    CHECK_FALSE(reader.feed(header));
    CHECK(reader.next(message) == FrameReader::Status::Error);
}

TEST_CASE("the decoder rejects malformed payloads", "[scan][protocol]") {
    Message message;
    SECTION("unknown type") {
        CHECK(decode_payload(99, {}, message) == DecodeError::UnknownType);
    }
    SECTION("truncated") {
        CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::Hello), u32_bytes(1), message) ==
              DecodeError::Malformed);
    }
    SECTION("trailing bytes") {
        std::vector<std::byte> payload = u32_bytes(1);
        payload.push_back(std::byte{0});
        CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::Begin), payload, message) ==
              DecodeError::TrailingBytes);
        CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::Quit), payload, message) ==
              DecodeError::TrailingBytes);
    }
    SECTION("probe result out of range") {
        std::vector<std::byte> payload = u32_bytes(1);
        payload.push_back(std::byte{200});
        const std::vector<std::byte> rest = u32_bytes(0);
        payload.insert(payload.end(), rest.begin(), rest.end());
        payload.insert(payload.end(), rest.begin(), rest.end());
        CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::End), payload, message) ==
              DecodeError::OutOfRange);
    }
    SECTION("string length beyond the payload") {
        std::vector<std::byte> payload = u32_bytes(1);
        const std::vector<std::byte> length = u32_bytes(1000);
        payload.insert(payload.end(), length.begin(), length.end());
        payload.push_back(std::byte{'x'});
        CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::Probe), payload, message) ==
              DecodeError::Malformed);
    }
    SECTION("invalid UTF-8 and embedded NUL") {
        for (const std::string& bad : {std::string("a\xC0\x80"), std::string("a\0b", 3), std::string("\xED\xA0\x80")}) {
            std::vector<std::byte> payload = u32_bytes(1);
            const std::vector<std::byte> length = u32_bytes(static_cast<std::uint32_t>(bad.size()));
            payload.insert(payload.end(), length.begin(), length.end());
            for (const char c : bad) {
                payload.push_back(static_cast<std::byte>(c));
            }
            CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::Probe), payload, message) ==
                  DecodeError::Malformed);
        }
    }
    SECTION("unknown plugin flags") {
        std::vector<std::byte> stream;
        PluginInfo info = sample_info();
        REQUIRE(encode(PluginMsg{1, info}, stream));
        // The flags field is 16 bytes from the end of the payload (flags + three version fields).
        stream[stream.size() - 16] = std::byte{0x80};
        const std::span<const std::byte> payload = std::span<const std::byte>(stream).subspan(kFrameHeaderBytes);
        CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::Plugin), payload, message) ==
              DecodeError::Malformed);
    }
    SECTION("a feature count larger than the payload can hold") {
        std::vector<std::byte> stream;
        PluginInfo info = sample_info();
        info.descriptor.features.clear();
        info.layout = {};
        REQUIRE(encode(PluginMsg{1, info}, stream));
        std::vector<std::byte> payload(stream.begin() + kFrameHeaderBytes, stream.end());
        // Find the feature count: right after the five strings. Overwrite it with 31.
        std::size_t pos = 4;
        for (int s = 0; s < 5; ++s) {
            std::uint32_t len = 0;
            for (int i = 0; i < 4; ++i) {
                len |= std::uint32_t{static_cast<std::uint8_t>(payload[pos + static_cast<std::size_t>(i)])} << (8 * i);
            }
            pos += 4 + len;
        }
        payload[pos] = std::byte{31};
        CHECK(decode_payload(static_cast<std::uint8_t>(MessageType::Plugin), payload, message) ==
              DecodeError::Malformed);
    }
}

TEST_CASE("bounded_utf8 cuts at the limit and repairs bad sequences", "[scan][protocol][utf8]") {
    using hp::plugin::bounded_utf8;
    CHECK(bounded_utf8(nullptr, 10).empty());
    CHECK(bounded_utf8("hello", 3) == "hel");
    CHECK(bounded_utf8("a\xC3\xA9", 2) == "a");           // the cut falls inside the sequence
    CHECK(bounded_utf8("a\xC3\xA9", 3) == "a\xC3\xA9");
    CHECK(bounded_utf8("a\xFF" "b", 10) == "a?b");
    CHECK(bounded_utf8("\xC0\x80x", 10) == "??x");       // overlong NUL
    CHECK(bounded_utf8("\xF4\x90\x80\x80", 10) == "????"); // above U+10FFFF
    // Reads stop at the limit even without a terminator.
    const char unterminated[4] = {'a', 'b', 'c', 'd'};
    CHECK(bounded_utf8(unterminated, sizeof unterminated) == "abcd");
    CHECK(hp::plugin::is_valid_utf8("\xF0\x9F\x8E\xB5", 4));
    CHECK_FALSE(hp::plugin::is_valid_utf8("\xF0\x9F\x8E", 3));
}
