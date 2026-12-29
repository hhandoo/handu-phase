// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_scan: the scan cache (ADR 0004 item 5, requirement PLG-002).
//
// One entry per module file: its path, its fingerprint (size, modification time and SHA-256 of
// the content), the scan state and what the scanner reported. The cache is a cache: a missing,
// damaged or foreign file is discarded and rebuilt, never repaired, and deleting it loses no user
// data.
//
// File format (little-endian; see wire.hpp)
//   magic "HPSCANC\0", u32 format version, u32 entry count, entries..., then the first 16 bytes
//   of the SHA-256 of everything before them. The decoder is total and bounded (ADR 0013 rule 2):
//   at most kMaxCacheFileBytes, kMaxCacheEntries entries, and every string and list within the
//   protocol limits.

#pragma once

#include "hp/scan/protocol.hpp"
#include "hp/scan/sha256.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace hp::scan {

inline constexpr std::uint32_t kCacheFormatVersion = 1;
inline constexpr std::uint32_t kMaxCacheEntries = 65536;
inline constexpr std::size_t kMaxCacheFileBytes = 64u * 1024u * 1024u;

/// Size, modification time and content hash of a module file.
struct Fingerprint {
    std::uint64_t size = 0;
    std::int64_t mtime = 0; ///< file-system time stamp in the file clock's own units
    Digest sha256{};

    friend bool operator==(const Fingerprint&, const Fingerprint&) = default;
};

enum class EntryState : std::uint8_t {
    Ok = 1,           ///< scanned; `plugins` lists what it contains
    Empty = 2,        ///< scanned; the module offers no plugin
    Failed = 3,       ///< the scanner reported a failure (see `result`)
    Crashed = 4,      ///< the scanner process died while probing this module
    Hung = 5,         ///< the probe went past its deadline or the scanner stopped sending heartbeats
    InProgress = 6,   ///< a probe started and did not finish (written before every probe)
    ProtocolError = 7 ///< the scanner sent invalid data while probing this module
};
inline constexpr std::uint8_t kMaxEntryState = 7;

[[nodiscard]] const char* entry_state_name(EntryState state) noexcept;
/// True for the states that keep a module out of later scans until the user asks to retry it.
[[nodiscard]] bool is_failure(EntryState state) noexcept;

struct CacheEntry {
    std::string path; ///< absolute, UTF-8; the key
    Fingerprint fingerprint;
    EntryState state = EntryState::InProgress;
    ProbeResult result = ProbeResult::Ok;
    std::uint32_t os_error = 0;
    std::uint32_t exit_code = 0; ///< scanner exit status for Crashed
    std::string detail;          ///< human-readable reason for failures
    std::vector<PluginInfo> plugins;

    friend bool operator==(const CacheEntry&, const CacheEntry&) = default;
};

enum class CacheLoadStatus : std::uint8_t {
    Loaded = 0,
    Missing,  ///< no cache file: start empty
    Rejected, ///< unreadable, too large, damaged or a different format: start empty
};

class ScanCache {
public:
    [[nodiscard]] const CacheEntry* find(const std::string& path) const;
    [[nodiscard]] CacheEntry* find(const std::string& path);
    /// Inserts or replaces the entry with entry.path.
    void put(CacheEntry entry);
    bool erase(const std::string& path);
    void clear() noexcept { entries_.clear(); }
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    [[nodiscard]] const std::map<std::string, CacheEntry>& entries() const noexcept { return entries_; }

    /// Serialises the cache. Returns false if it holds more than kMaxCacheEntries entries or an
    /// entry exceeds a protocol limit.
    bool encode(std::vector<std::byte>& out) const;
    /// Replaces the contents with the decoded cache. On failure the cache is left empty.
    bool decode(std::span<const std::byte> data);

    /// Reads and decodes `file`. Never throws except std::bad_alloc.
    CacheLoadStatus load(const std::filesystem::path& file);
    /// Writes `file` atomically: a temporary file next to it, then a rename over it. Returns false
    /// and leaves any previous file in place on failure.
    bool save(const std::filesystem::path& file) const;

private:
    std::map<std::string, CacheEntry> entries_;
};

} // namespace hp::scan
