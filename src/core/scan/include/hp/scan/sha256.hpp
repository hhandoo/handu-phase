// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_scan: SHA-256 (FIPS 180-4), used for module fingerprints and cache integrity.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace hp::scan {

using Digest = std::array<std::uint8_t, 32>;

class Sha256 {
public:
    Sha256() noexcept { reset(); }

    void reset() noexcept;
    void update(std::span<const std::byte> data) noexcept;
    void update(const void* data, std::size_t size) noexcept;
    /// Finishes the hash and resets the object.
    [[nodiscard]] Digest finish() noexcept;

    [[nodiscard]] static Digest of(std::span<const std::byte> data) noexcept;

private:
    void compress(const std::uint8_t* block) noexcept;

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffered_ = 0;
    std::uint64_t length_ = 0; ///< bytes hashed so far
};

/// Lower-case hexadecimal form of a digest.
[[nodiscard]] std::string to_hex(const Digest& digest);

} // namespace hp::scan
