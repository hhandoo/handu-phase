// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/scan/fingerprint.hpp"

#include <array>
#include <fstream>
#include <system_error>

namespace hp::scan {

std::string path_to_utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::filesystem::path path_from_utf8(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::optional<FileStat> stat_file(const std::filesystem::path& path) noexcept {
    try {
        std::error_code ec;
        const auto status = std::filesystem::status(path, ec);
        if (ec || !std::filesystem::is_regular_file(status)) {
            return std::nullopt;
        }
        const std::uintmax_t size = std::filesystem::file_size(path, ec);
        if (ec) {
            return std::nullopt;
        }
        const auto time = std::filesystem::last_write_time(path, ec);
        if (ec) {
            return std::nullopt;
        }
        FileStat stat;
        stat.size = size;
        stat.mtime = time.time_since_epoch().count();
        return stat;
    } catch (...) {
        // Path conversion can throw (for example std::bad_alloc); treat it as unreadable.
        return std::nullopt;
    }
}

std::optional<Digest> hash_file(const std::filesystem::path& path, std::uint64_t max_bytes) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    Sha256 hash;
    std::array<char, 64 * 1024> chunk{};
    std::uint64_t total = 0;
    while (in) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const std::streamsize got = in.gcount();
        if (got <= 0) {
            break;
        }
        total += static_cast<std::uint64_t>(got);
        if (total > max_bytes) {
            return std::nullopt;
        }
        hash.update(chunk.data(), static_cast<std::size_t>(got));
    }
    if (in.bad()) {
        return std::nullopt;
    }
    return hash.finish();
}

std::optional<Fingerprint> fingerprint_file(const std::filesystem::path& path) {
    const std::optional<FileStat> before = stat_file(path);
    if (!before) {
        return std::nullopt;
    }
    const std::optional<Digest> digest = hash_file(path);
    const std::optional<FileStat> after = stat_file(path);
    if (!digest || !after || after->size != before->size || after->mtime != before->mtime) {
        return std::nullopt;
    }
    Fingerprint fingerprint;
    fingerprint.size = before->size;
    fingerprint.mtime = before->mtime;
    fingerprint.sha256 = *digest;
    return fingerprint;
}

bool verify_fingerprint(const std::filesystem::path& path, const Fingerprint& expected) {
    const std::optional<FileStat> stat = stat_file(path);
    if (!stat || stat->size != expected.size) {
        return false;
    }
    const std::optional<Digest> digest = hash_file(path);
    return digest && *digest == expected.sha256;
}

} // namespace hp::scan
