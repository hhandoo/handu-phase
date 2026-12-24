// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/scan/cache.hpp"

#include "hp/scan/wire.hpp"
#include "hp/scan/detail/info_codec.hpp"

#include <array>
#include <fstream>
#include <random>
#include <system_error>
#include <utility>

namespace hp::scan {

namespace {

constexpr std::array<std::byte, 8> kMagic = {std::byte{'H'}, std::byte{'P'}, std::byte{'S'}, std::byte{'C'},
                                             std::byte{'A'}, std::byte{'N'}, std::byte{'C'}, std::byte{0}};
constexpr std::size_t kChecksumBytes = 16;
// path length + size + mtime + hash + state + result + os_error + exit_code + detail length +
// plugin count: the smallest possible encoded entry.
constexpr std::size_t kMinEntryBytes = 4 + 8 + 8 + 32 + 1 + 1 + 4 + 4 + 4 + 4;
// id, name, vendor, version, description, feature count, port counts, flags, version.
constexpr std::size_t kMinInfoBytes = 5 * 4 + 4 + 2 * 4 + 4 + 3 * 4;

bool entry_ok(const CacheEntry& entry) noexcept {
    return !entry.path.empty() && detail::string_ok(entry.path, kMaxPathBytes) &&
           detail::string_ok(entry.detail, kMaxDetailBytes) && entry.plugins.size() <= kMaxPluginsPerModule &&
           static_cast<std::uint8_t>(entry.state) >= 1 && static_cast<std::uint8_t>(entry.state) <= kMaxEntryState &&
           static_cast<std::uint8_t>(entry.result) <= kMaxProbeResult;
}

} // namespace

const char* entry_state_name(EntryState state) noexcept {
    switch (state) {
    case EntryState::Ok:
        return "ok";
    case EntryState::Empty:
        return "empty";
    case EntryState::Failed:
        return "failed";
    case EntryState::Crashed:
        return "crashed";
    case EntryState::Hung:
        return "hung";
    case EntryState::InProgress:
        return "in-progress";
    case EntryState::ProtocolError:
        return "protocol-error";
    }
    return "unknown";
}

bool is_failure(EntryState state) noexcept {
    return state == EntryState::Failed || state == EntryState::Crashed || state == EntryState::Hung ||
           state == EntryState::ProtocolError || state == EntryState::InProgress;
}

const CacheEntry* ScanCache::find(const std::string& path) const {
    const auto it = entries_.find(path);
    return it == entries_.end() ? nullptr : &it->second;
}

CacheEntry* ScanCache::find(const std::string& path) {
    const auto it = entries_.find(path);
    return it == entries_.end() ? nullptr : &it->second;
}

void ScanCache::put(CacheEntry entry) {
    std::string key = entry.path;
    entries_.insert_or_assign(std::move(key), std::move(entry));
}

bool ScanCache::erase(const std::string& path) {
    return entries_.erase(path) != 0;
}

bool ScanCache::encode(std::vector<std::byte>& out) const {
    if (entries_.size() > kMaxCacheEntries) {
        return false;
    }
    for (const auto& [path, entry] : entries_) {
        if (path != entry.path || !entry_ok(entry)) {
            return false;
        }
        for (const PluginInfo& info : entry.plugins) {
            if (!detail::info_ok(info)) {
                return false;
            }
        }
    }
    std::vector<std::byte> data;
    WireWriter w(data);
    w.bytes(kMagic.data(), kMagic.size());
    w.u32(kCacheFormatVersion);
    w.u32(static_cast<std::uint32_t>(entries_.size()));
    for (const auto& [path, entry] : entries_) {
        w.str(entry.path);
        w.u64(entry.fingerprint.size);
        w.i64(entry.fingerprint.mtime);
        w.bytes(entry.fingerprint.sha256.data(), entry.fingerprint.sha256.size());
        w.u8(static_cast<std::uint8_t>(entry.state));
        w.u8(static_cast<std::uint8_t>(entry.result));
        w.u32(entry.os_error);
        w.u32(entry.exit_code);
        w.str(entry.detail);
        w.u32(static_cast<std::uint32_t>(entry.plugins.size()));
        for (const PluginInfo& info : entry.plugins) {
            detail::write_info(w, info);
        }
    }
    if (data.size() + kChecksumBytes > kMaxCacheFileBytes) {
        return false;
    }
    const Digest checksum = Sha256::of(data);
    w.bytes(checksum.data(), kChecksumBytes);
    out = std::move(data);
    return true;
}

bool ScanCache::decode(std::span<const std::byte> data) {
    entries_.clear();
    if (data.size() > kMaxCacheFileBytes || data.size() < kMagic.size() + 8 + kChecksumBytes) {
        return false;
    }
    const std::span<const std::byte> body = data.first(data.size() - kChecksumBytes);
    const Digest checksum = Sha256::of(body);
    for (std::size_t i = 0; i < kChecksumBytes; ++i) {
        if (static_cast<std::uint8_t>(data[body.size() + i]) != checksum[i]) {
            return false;
        }
    }
    WireReader r(body);
    std::array<std::byte, 8> magic{};
    std::uint32_t version = 0;
    std::uint32_t count = 0;
    if (!r.bytes(magic) || magic != kMagic || !r.u32(version) || version != kCacheFormatVersion ||
        !r.count(count, kMaxCacheEntries, kMinEntryBytes)) {
        return false;
    }
    std::map<std::string, CacheEntry> entries;
    for (std::uint32_t i = 0; i < count; ++i) {
        CacheEntry entry;
        std::uint8_t state = 0;
        std::uint8_t result = 0;
        std::uint32_t plugins = 0;
        if (!r.str(entry.path, kMaxPathBytes) || entry.path.empty() || !r.u64(entry.fingerprint.size) ||
            !r.i64(entry.fingerprint.mtime) ||
            !r.bytes(std::as_writable_bytes(std::span(entry.fingerprint.sha256))) || !r.u8(state) ||
            state < 1 || state > kMaxEntryState || !r.u8(result) || result > kMaxProbeResult ||
            !r.u32(entry.os_error) || !r.u32(entry.exit_code) || !r.str(entry.detail, kMaxDetailBytes) ||
            !r.count(plugins, kMaxPluginsPerModule, kMinInfoBytes)) {
            return false;
        }
        entry.state = static_cast<EntryState>(state);
        entry.result = static_cast<ProbeResult>(result);
        entry.plugins.resize(plugins);
        for (PluginInfo& info : entry.plugins) {
            if (!detail::read_info(r, info)) {
                return false;
            }
        }
        // encode() writes the entries in strictly increasing path order; anything else (a
        // duplicate or an out-of-order entry) is not a file this code wrote.
        if (!entries.empty() && !(entries.rbegin()->first < entry.path)) {
            return false;
        }
        std::string key = entry.path;
        entries.emplace_hint(entries.end(), std::move(key), std::move(entry));
    }
    if (!r.at_end()) {
        return false;
    }
    entries_ = std::move(entries);
    return true;
}

CacheLoadStatus ScanCache::load(const std::filesystem::path& file) {
    entries_.clear();
    std::error_code ec;
    const auto status = std::filesystem::status(file, ec);
    if (ec || !std::filesystem::exists(status)) {
        return CacheLoadStatus::Missing;
    }
    if (!std::filesystem::is_regular_file(status)) {
        return CacheLoadStatus::Rejected;
    }
    const std::uintmax_t size = std::filesystem::file_size(file, ec);
    if (ec || size > kMaxCacheFileBytes) {
        return CacheLoadStatus::Rejected;
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return CacheLoadStatus::Rejected;
    }
    std::vector<std::byte> data(size);
    in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (in.gcount() != static_cast<std::streamsize>(data.size())) {
        return CacheLoadStatus::Rejected;
    }
    // A file that grew after the size check is read only up to that size, and then fails the
    // checksum or the trailing-byte check.
    return decode(data) ? CacheLoadStatus::Loaded : CacheLoadStatus::Rejected;
}

bool ScanCache::save(const std::filesystem::path& file) const {
    std::vector<std::byte> data;
    if (!encode(data)) {
        return false;
    }
    std::random_device random;
    const std::uint64_t suffix = (std::uint64_t{random()} << 32) ^ std::uint64_t{random()};
    std::filesystem::path temp = file;
    temp += ".tmp-" + std::to_string(suffix);
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out) {
            out.close();
            std::error_code ignored;
            std::filesystem::remove(temp, ignored);
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    if (ec) {
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
        return false;
    }
    return true;
}

} // namespace hp::scan
