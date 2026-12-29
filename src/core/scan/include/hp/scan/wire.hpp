// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_scan: little-endian binary encoding shared by the scanner protocol and the scan cache.
//
// WireReader is a total decoder for untrusted bytes (ADR 0013 rule 2): it checks the remaining
// length before every read, never throws, never reads past the end, and validates every string
// as UTF-8 within a caller-supplied limit. Once a read fails the reader stays failed, so a decoder
// can read a whole record and check ok() once.

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace hp::scan {

class WireWriter {
public:
    explicit WireWriter(std::vector<std::byte>& out) noexcept : out_(out) {}

    void u8(std::uint8_t value) { out_.push_back(static_cast<std::byte>(value)); }
    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            u8(static_cast<std::uint8_t>(value >> shift));
        }
    }
    void u64(std::uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            u8(static_cast<std::uint8_t>(value >> shift));
        }
    }
    void i64(std::int64_t value) { u64(static_cast<std::uint64_t>(value)); }
    void f64(double value) {
        std::uint64_t bits = 0;
        static_assert(sizeof bits == sizeof value);
        std::memcpy(&bits, &value, sizeof bits);
        u64(bits);
    }
    /// Length-prefixed (u32) bytes.
    void str(const std::string& value) {
        u32(static_cast<std::uint32_t>(value.size()));
        bytes(value.data(), value.size());
    }
    void bytes(const void* data, std::size_t size) {
        if (size == 0) {
            return;
        }
        // resize + memcpy rather than a range insert, which GCC 13 at -O3 misreads as an
        // overflow (-Wstringop-overflow).
        const std::size_t offset = out_.size();
        out_.resize(offset + size);
        std::memcpy(out_.data() + offset, data, size);
    }

private:
    std::vector<std::byte>& out_;
};

class WireReader {
public:
    explicit WireReader(std::span<const std::byte> data) noexcept : data_(data) {}

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return ok_ ? data_.size() - pos_ : 0; }
    [[nodiscard]] bool at_end() const noexcept { return ok_ && pos_ == data_.size(); }
    void fail() noexcept { ok_ = false; }

    bool u8(std::uint8_t& out) noexcept {
        if (!need(1)) {
            return false;
        }
        out = static_cast<std::uint8_t>(data_[pos_++]);
        return true;
    }
    bool u32(std::uint32_t& out) noexcept {
        if (!need(4)) {
            return false;
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            value |= std::uint32_t{static_cast<std::uint8_t>(data_[pos_++])} << (8 * i);
        }
        out = value;
        return true;
    }
    bool u64(std::uint64_t& out) noexcept {
        if (!need(8)) {
            return false;
        }
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= std::uint64_t{static_cast<std::uint8_t>(data_[pos_++])} << (8 * i);
        }
        out = value;
        return true;
    }
    bool i64(std::int64_t& out) noexcept {
        std::uint64_t value = 0;
        if (!u64(value)) {
            return false;
        }
        out = static_cast<std::int64_t>(value);
        return true;
    }
    /// Reads a double and rejects NaN and infinities.
    bool finite_f64(double& out) noexcept {
        std::uint64_t bits = 0;
        if (!u64(bits)) {
            return false;
        }
        double value = 0.0;
        std::memcpy(&value, &bits, sizeof value);
        if (!std::isfinite(value)) {
            ok_ = false;
            return false;
        }
        out = value;
        return true;
    }
    /// Reads a length-prefixed UTF-8 string of at most `max_bytes` bytes (no NUL bytes).
    bool str(std::string& out, std::size_t max_bytes);
    /// Reads exactly `size` raw bytes.
    bool bytes(std::span<std::byte> out) noexcept {
        if (!need(out.size())) {
            return false;
        }
        if (!out.empty()) {
            std::memcpy(out.data(), data_.data() + pos_, out.size());
        }
        pos_ += out.size();
        return true;
    }
    /// Reads a u32 count and checks it against `max` and against the bytes left, assuming each
    /// item needs at least `min_item_bytes` bytes (so a forged count cannot reserve memory the
    /// input does not back).
    bool count(std::uint32_t& out, std::uint32_t max, std::size_t min_item_bytes) noexcept {
        std::uint32_t value = 0;
        if (!u32(value)) {
            return false;
        }
        if (value > max || (min_item_bytes != 0 && value > remaining() / min_item_bytes)) {
            ok_ = false;
            return false;
        }
        out = value;
        return true;
    }

private:
    bool need(std::size_t size) noexcept {
        if (!ok_ || data_.size() - pos_ < size) {
            ok_ = false;
            return false;
        }
        return true;
    }

    std::span<const std::byte> data_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

} // namespace hp::scan
