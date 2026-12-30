// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_scan: the application side of plugin scanning (ADR 0004 item 5, ADR 0005 item 1).
//
// run_scan() lists the module files under the search roots, decides from the cache which ones
// need a probe, and probes those one at a time through a scanner process. It never loads plugin
// code itself. The process is reached through IScannerChannel, which the platform layer
// implements (a child process in a job object, connected by pipes); tests use an in-process fake.
//
// Rescans are cheap: a module whose path, size and modification time match its cache entry is
// taken from the cache without hashing it and without starting a process. A module whose time
// stamp changed but whose content hash did not is also taken from the cache. Only new or changed
// modules are probed, and one scanner process serves all of them until a probe crashes or hangs.
//
// Attribution
//   * Before each probe the module's entry is set to InProgress and the cache is handed to
//     ScanOptions::persist, so that if the application itself dies the next scan finds the mark
//     and records the module as interrupted (PLG-003).
//   * The scanner exits or its pipe closes before the probe ends: Crashed, with the exit status.
//   * No message for heartbeat_timeout, or the probe runs past probe_timeout: Hung, and the
//     process is killed (PLG-004).
//   * An invalid frame: ProtocolError, and the process is killed.
//   * Failed modules keep their state and are skipped by later scans until retry_failed is set
//     or the file changes.
//   * A probe that does not happen (the scan is cancelled, or no process starts) leaves the
//     module's previous entry as it was.
//   * Entries are dropped only for files missing from a root that was listed completely; a
//     missing root (an unplugged drive) or a cut-short listing drops nothing.

#pragma once

#include "hp/scan/cache.hpp"
#include "hp/scan/protocol.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace hp::scan {

struct ReadResult {
    enum class Kind : std::uint8_t {
        Data,    ///< `bytes` bytes were read
        Timeout, ///< nothing arrived in time
        Closed,  ///< the peer closed its end (normally because it exited)
    };
    Kind kind = Kind::Timeout;
    std::size_t bytes = 0;
};

/// A running scanner process and its two pipes. Used by one thread at a time.
class IScannerChannel {
public:
    IScannerChannel() = default;
    virtual ~IScannerChannel() = default;
    IScannerChannel(const IScannerChannel&) = delete;
    IScannerChannel& operator=(const IScannerChannel&) = delete;
    IScannerChannel(IScannerChannel&&) = delete;
    IScannerChannel& operator=(IScannerChannel&&) = delete;

    /// Writes all of `data`; false if the process can no longer receive.
    virtual bool write(std::span<const std::byte> data) = 0;
    /// Waits up to `timeout` for data and reads at most out.size() bytes.
    virtual ReadResult read(std::span<std::byte> out, std::chrono::milliseconds timeout) = 0;
    /// Kills the process (and anything it started). Idempotent.
    virtual void kill() noexcept = 0;
    /// Waits up to `timeout` for the process to exit; its exit status, or nullopt if it is still
    /// running.
    virtual std::optional<std::uint32_t> wait_exit(std::chrono::milliseconds timeout) = 0;
};

class IScannerLauncher {
public:
    IScannerLauncher() = default;
    virtual ~IScannerLauncher() = default;
    IScannerLauncher(const IScannerLauncher&) = delete;
    IScannerLauncher& operator=(const IScannerLauncher&) = delete;
    IScannerLauncher(IScannerLauncher&&) = delete;
    IScannerLauncher& operator=(IScannerLauncher&&) = delete;

    /// Starts a scanner process. Returns null and sets `error` on failure.
    virtual std::unique_ptr<IScannerChannel> launch(std::string& error) = 0;
};

struct ScanOptions {
    std::chrono::milliseconds probe_timeout{30000};     ///< longest time one module may take
    std::chrono::milliseconds heartbeat_timeout{5000};  ///< longest silence while probing
    std::chrono::milliseconds startup_timeout{10000};   ///< time allowed for Hello
    std::chrono::milliseconds exit_timeout{2000};       ///< time allowed for an orderly exit
    std::string extension = ".clap";                    ///< module file extension (case-insensitive)
    std::uint32_t max_modules = 10000;                  ///< modules listed per scan
    std::uint32_t max_depth = 16;                       ///< directory levels below a root
    bool retry_failed = false;    ///< probe modules whose entry records a failure again
    bool always_hash = false;     ///< hash modules even when size and time stamp match
    /// Called with the cache after a module is marked InProgress and at the end of the scan, so
    /// the caller can store it (for example with ScanCache::save). May be empty.
    std::function<void(const ScanCache&)> persist;
};

enum class Outcome : std::uint8_t {
    Cached = 0,       ///< unchanged; taken from the cache
    Scanned,          ///< probed; see the entry's state for what was found
    SkippedFailed,    ///< a recorded failure that was not retried
    Interrupted,      ///< found InProgress from an earlier scan that never finished; now Failed
    Unreadable,       ///< could not be fingerprinted
    Cancelled,        ///< not probed because the scan was cancelled
    LaunchFailed,     ///< no scanner process could be started
};

[[nodiscard]] const char* outcome_name(Outcome outcome) noexcept;

struct ModuleReport {
    std::string path;
    Outcome outcome = Outcome::Cached;
    EntryState state = EntryState::InProgress; ///< state of the cache entry after the scan
    std::string detail;
    std::size_t plugins = 0;
};

struct ScanReport {
    std::vector<ModuleReport> modules; ///< sorted by path
    std::vector<std::string> removed;  ///< entries dropped because their file is gone
    std::uint32_t processes_started = 0;
    std::uint32_t probes = 0;
    std::uint32_t hashed = 0;
    bool cancelled = false;
    bool truncated = false; ///< more modules than ScanOptions::max_modules
    std::string launch_error;
    std::chrono::nanoseconds elapsed{0};

    [[nodiscard]] const ModuleReport* find(const std::string& path) const;
};

/// Progress for observers on other threads.
struct ScanProgress {
    std::atomic<std::uint32_t> total{0};
    std::atomic<std::uint32_t> done{0};
    std::atomic<std::uint32_t> probing{0}; ///< 1 while a probe is running
};

/// Lists module files under `roots` (recursively, sorted, without following directory links).
[[nodiscard]] std::vector<std::filesystem::path> list_modules(std::span<const std::filesystem::path> roots,
                                                              const ScanOptions& options, bool* truncated = nullptr);

/// Runs a complete scan on the calling thread (which must not be the UI thread). Updates `cache`.
ScanReport run_scan(std::span<const std::filesystem::path> roots, ScanCache& cache, IScannerLauncher& launcher,
                    const ScanOptions& options, const std::atomic<bool>* cancel = nullptr,
                    ScanProgress* progress = nullptr);

/// A scan on its own worker thread (ADR 0004: never on the UI thread). The constructor returns
/// at once; wait() returns the report and the updated cache.
class AsyncScan {
public:
    AsyncScan(std::vector<std::filesystem::path> roots, ScanCache cache, std::shared_ptr<IScannerLauncher> launcher,
              ScanOptions options);
    /// Cancels and joins.
    ~AsyncScan();
    AsyncScan(const AsyncScan&) = delete;
    AsyncScan& operator=(const AsyncScan&) = delete;
    AsyncScan(AsyncScan&&) = delete;
    AsyncScan& operator=(AsyncScan&&) = delete;

    [[nodiscard]] bool done() const noexcept { return finished_.load(std::memory_order_acquire); }
    /// Asks the scan to stop: a running probe is killed and the remaining modules are reported as
    /// Cancelled.
    void cancel() noexcept { cancel_.store(true, std::memory_order_relaxed); }
    [[nodiscard]] const ScanProgress& progress() const noexcept { return progress_; }

    struct Result {
        ScanReport report;
        ScanCache cache;
    };
    /// Blocks until the scan has finished. Call once.
    Result wait();

private:
    std::atomic<bool> cancel_{false};
    std::atomic<bool> finished_{false};
    ScanProgress progress_;
    Result result_;
    std::thread thread_;
};

} // namespace hp::scan
