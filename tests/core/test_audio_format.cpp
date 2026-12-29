// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Sample formats, interleaving, period arithmetic and WAV encoding.

#include "hp/audio/sample_format.hpp"
#include "hp/audio/wav.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace hp::audio;

TEST_CASE("float to integer conversion is deterministic and saturating", "[audio][format]") {
    CHECK(float_to_int(0.0f, 16) == 0);
    CHECK(float_to_int(-0.0f, 16) == 0);
    CHECK(float_to_int(1.0f, 16) == 32767);
    CHECK(float_to_int(-1.0f, 16) == -32768);
    CHECK(float_to_int(2.0f, 16) == 32767);
    CHECK(float_to_int(-7.0f, 16) == -32768);
    CHECK(float_to_int(0.5f, 16) == 16384);
    CHECK(float_to_int(-0.5f, 16) == -16384);
    CHECK(float_to_int(1.0f, 24) == 8388607);
    CHECK(float_to_int(-1.0f, 24) == -8388608);
    CHECK(float_to_int(1.0f, 32) == 2147483647);
    CHECK(float_to_int(-1.0f, 32) == std::numeric_limits<std::int32_t>::min());
    CHECK(float_to_int(std::numeric_limits<float>::quiet_NaN(), 16) == 0);
    CHECK(float_to_int(std::numeric_limits<float>::infinity(), 24) == 8388607);
    // Half-way values round away from zero: 1.5 / 32768 -> 2, -1.5 / 32768 -> -2.
    CHECK(float_to_int(1.5f / 32768.0f, 16) == 2);
    CHECK(float_to_int(-1.5f / 32768.0f, 16) == -2);
}

TEST_CASE("interleaving writes little-endian samples and silences extra device channels", "[audio][format]") {
    const float left[2] = {0.5f, -1.0f};
    const float right[2] = {-0.5f, 1.0f};
    const float* src[2] = {left, right};

    std::array<unsigned char, 2 * 3 * 2> s16{}; // 2 frames, 3 device channels, 2 bytes
    write_interleaved(src, 2, 2, s16.data(), SampleFormat::Int16, 3);
    const std::array<unsigned char, 12> expected16{0x00, 0x40, 0x00, 0xC0, 0x00, 0x00,
                                                   0x00, 0x80, 0xFF, 0x7F, 0x00, 0x00};
    CHECK(s16 == expected16);

    std::array<unsigned char, 2 * 1 * 3> s24{};
    write_interleaved(src, 2, 2, s24.data(), SampleFormat::Int24Packed, 1); // only the left channel fits
    const std::array<unsigned char, 6> expected24{0x00, 0x00, 0x40, 0x00, 0x00, 0x80};
    CHECK(s24 == expected24);

    std::array<unsigned char, 4> s24in32{};
    const float one[1] = {1.0f};
    const float* mono[1] = {one};
    write_interleaved(mono, 1, 1, s24in32.data(), SampleFormat::Int24In32, 1);
    const std::array<unsigned char, 4> expected24in32{0x00, 0xFF, 0xFF, 0x7F};
    CHECK(s24in32 == expected24in32);

    std::array<unsigned char, 8> f32{};
    write_interleaved(src, 2, 1, f32.data(), SampleFormat::Float32, 2);
    const std::array<unsigned char, 8> expected32{0x00, 0x00, 0x00, 0x3F, 0x00, 0x00, 0x00, 0xBF};
    CHECK(f32 == expected32);

    std::array<unsigned char, 8> zero{};
    zero.fill(0xAA);
    write_interleaved(nullptr, 2, 1, zero.data(), SampleFormat::Float32, 2);
    CHECK(is_zero_bytes(std::as_bytes(std::span(zero))));
}

TEST_CASE("reading interleaved data inverts writing", "[audio][format]") {
    for (const SampleFormat format : kExclusiveFormatOrder) {
        const float a[4] = {0.0f, 0.25f, -0.75f, 0.5f};
        const float b[4] = {-0.125f, 0.0625f, 1.0f, -1.0f};
        const float* src[2] = {a, b};
        std::vector<unsigned char> device(4 * 2 * container_bytes(format));
        write_interleaved(src, 2, 4, device.data(), format, 2);
        float x[4] = {};
        float y[4] = {};
        float z[4] = {9, 9, 9, 9};
        float* dst[3] = {x, y, z};
        read_interleaved(device.data(), format, 2, 4, dst, 3);
        for (int i = 0; i < 4; ++i) {
            // Every test value is exact in every format except +1.0, which saturates.
            const float expected_b = b[i] == 1.0f && !is_float(format) ? 1.0f - 1.0f / static_cast<float>(1u << (valid_bits(format) - 1)) : b[i];
            if (format == SampleFormat::Int32 && b[i] == 1.0f) {
                CHECK(y[i] > 0.9999f);
            } else {
                CHECK(y[i] == expected_b);
            }
            CHECK(x[i] == a[i]);
            CHECK(z[i] == 0.0f);
        }
    }
    float s[3] = {1, 2, 3};
    float* rows[1] = {s};
    read_interleaved(nullptr, SampleFormat::Int16, 2, 3, rows, 1);
    CHECK(is_digital_silence(rows, 1, 3));
}

TEST_CASE("format metadata", "[audio][format]") {
    CHECK(container_bytes(SampleFormat::Int16) == 2);
    CHECK(container_bytes(SampleFormat::Int24Packed) == 3);
    CHECK(container_bytes(SampleFormat::Int24In32) == 4);
    CHECK(valid_bits(SampleFormat::Int24In32) == 24);
    CHECK(std::strcmp(to_string(SampleFormat::Float32), "float32") == 0);
    CHECK(kExclusiveFormatOrder.front() == SampleFormat::Float32);
    CHECK(kExclusiveFormatOrder.back() == SampleFormat::Int16);
    CHECK(rate_family(44100) == "44.1k");
    CHECK(rate_family(88200) == "44.1k");
    CHECK(rate_family(48000) == "48k");
    CHECK(rate_family(96000) == "48k");
    CHECK(rate_family(12345) == "other");
}

TEST_CASE("period arithmetic for buffer-size negotiation", "[audio][period]") {
    // The alignment recipe: frames / rate in 100 ns units, rounded.
    CHECK(frames_to_hns(480, 48000) == 100'000);
    CHECK(frames_to_hns(256, 48000) == 53'333);
    CHECK(frames_to_hns(441, 44100) == 100'000);
    CHECK(frames_to_hns(1, 0) == 0);
    CHECK(hns_to_frames(100'000, 48000) == 480);
    CHECK(hns_to_frames(53'333, 48000) == 256);
    CHECK(hns_to_frames(30'000, 44100) == 132); // 132.3
    CHECK(hns_to_frames(0, 48000) == 0);

    // Shared mode: multiples of the fundamental above the minimum, clamped.
    CHECK(choose_shared_period(0, 48, 144, 480) == 144);
    CHECK(choose_shared_period(100, 48, 144, 480) == 144);
    CHECK(choose_shared_period(145, 48, 144, 480) == 192);
    CHECK(choose_shared_period(256, 48, 144, 480) == 288);
    CHECK(choose_shared_period(288, 48, 144, 480) == 288);
    CHECK(choose_shared_period(5000, 48, 144, 480) == 480);
    CHECK(choose_shared_period(256, 0, 144, 480) == 0);
    CHECK(choose_shared_period(256, 48, 480, 144) == 0);

    CHECK(choose_exclusive_period(0, 128) == 128);
    CHECK(choose_exclusive_period(64, 128) == 128);
    CHECK(choose_exclusive_period(256, 128) == 256);
}

TEST_CASE("blocks that fill one wake-up's buffer are each due one period after the previous", "[audio][period]") {
    // After an underrun the back end fills the whole buffer from one wake-up, one period-sized
    // block at a time; every block is measured from that wake-up, so block n must get n + 1
    // periods (a single period for every block counts the later ones as deadline misses).
    constexpr std::uint64_t kPeriod = 53'333;
    CHECK(block_budget_ticks(kPeriod, 0) == kPeriod);
    CHECK(block_budget_ticks(kPeriod, 1) == 2 * kPeriod);
    CHECK(block_budget_ticks(kPeriod, 3) == 4 * kPeriod);
    CHECK(block_budget_ticks(0, 5) == 0);
    constexpr std::uint64_t kHuge = std::numeric_limits<std::uint64_t>::max() / 2 + 1;
    CHECK(block_budget_ticks(kHuge, 1) == std::numeric_limits<std::uint64_t>::max());
}

TEST_CASE("the WAV encoder writes a canonical file", "[audio][wav]") {
    WavEncoder encoder(WavSpec{48000, 2, SampleFormat::Int16});
    const float l[3] = {0.0f, 0.5f, -1.0f};
    const float r[3] = {1.0f, -0.5f, 0.0f};
    const float* rows[2] = {l, r};
    encoder.append(rows, 2);
    encoder.append(std::array<const float*, 2>{l + 2, r + 2}.data(), 1);
    CHECK(encoder.frames() == 3);
    const std::vector<std::byte> file = encoder.finish();
    REQUIRE(file.size() == 44 + 12);
    const auto u8 = [&](std::size_t i) { return std::to_integer<unsigned>(file[i]); };
    CHECK(u8(0) == 'R');
    CHECK(u8(8) == 'W');
    CHECK(u8(12) == 'f');
    CHECK(u8(16) == 16); // fmt size
    CHECK(u8(20) == 1);  // PCM
    CHECK(u8(22) == 2);  // channels
    CHECK(u8(34) == 16); // bits
    CHECK(u8(36) == 'd');
    CHECK(u8(40) == 12); // data bytes
    CHECK(u8(44) == 0x00);
    CHECK(u8(46) == 0xFF); // right channel 32767 = FF 7F
    CHECK(u8(47) == 0x7F);
    CHECK(encoder.frames() == 0);

    const auto decoded = decode_wav(file);
    REQUIRE(decoded.has_value());
    CHECK(decoded->spec.sample_rate == 48000);
    CHECK(decoded->spec.channels == 2);
    CHECK(decoded->spec.format == SampleFormat::Int16);
    REQUIRE(decoded->frames == 3);
    CHECK(decoded->channels[0][1] == 0.5f);
    CHECK(decoded->channels[0][2] == -1.0f);
    CHECK(decoded->channels[1][1] == -0.5f);
}

TEST_CASE("float WAV files carry a fact chunk and decode exactly", "[audio][wav]") {
    WavEncoder encoder(WavSpec{44100, 1, SampleFormat::Float32});
    const float v[5] = {0.1f, -0.2f, 0.3f, 1.5f, -3.0f};
    const float* rows[1] = {v};
    encoder.append(rows, 5);
    const std::vector<std::byte> file = encoder.finish();
    CHECK(file.size() == 12 + 26 + 12 + 8 + 20);
    const auto decoded = decode_wav(file);
    REQUIRE(decoded.has_value());
    CHECK(decoded->spec.format == SampleFormat::Float32);
    REQUIRE(decoded->frames == 5);
    for (int i = 0; i < 5; ++i) {
        CHECK(decoded->channels[0][static_cast<std::size_t>(i)] == v[i]);
    }
}

TEST_CASE("packed 24-bit WAV data is padded to an even chunk size", "[audio][wav]") {
    WavEncoder encoder(WavSpec{48000, 1, SampleFormat::Int24Packed});
    const float v[1] = {0.5f};
    const float* rows[1] = {v};
    encoder.append(rows, 1);
    const std::vector<std::byte> file = encoder.finish();
    CHECK(file.size() == 44 + 3 + 1);
    const auto decoded = decode_wav(file);
    REQUIRE(decoded.has_value());
    CHECK(decoded->frames == 1);
    CHECK(decoded->channels[0][0] == 0.5f);
}

TEST_CASE("the WAV decoder rejects malformed input", "[audio][wav]") {
    std::string error;
    const std::vector<std::byte> empty;
    CHECK_FALSE(decode_wav(empty, &error).has_value());
    CHECK_FALSE(error.empty());
    WavEncoder encoder(WavSpec{48000, 1, SampleFormat::Int16});
    std::vector<std::byte> file = encoder.finish();
    file[40] = std::byte{0xFF}; // data chunk claims more bytes than exist
    CHECK_FALSE(decode_wav(file, &error).has_value());
    CHECK_THROWS(WavEncoder(WavSpec{48000, 0, SampleFormat::Int16}));
    CHECK_THROWS(WavEncoder(WavSpec{0, 2, SampleFormat::Int16}));
    CHECK_THROWS(WavEncoder(WavSpec{48000, 2, SampleFormat::Int24In32}));
}

TEST_CASE("fnv1a64 and its hexadecimal form", "[audio][wav]") {
    const std::vector<std::byte> none;
    CHECK(fnv1a64(none) == 14695981039346656037ull);
    const std::array<std::byte, 1> a{std::byte{'a'}};
    CHECK(fnv1a64(a) == 0xaf63dc4c8601ec8cull);
    CHECK(hash_hex(0xaf63dc4c8601ec8cull) == "af63dc4c8601ec8c");
    CHECK(hash_hex(0) == "0000000000000000");
}
