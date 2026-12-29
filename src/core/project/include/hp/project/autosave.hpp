// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Autosave and crash recovery (ADR 0006, item 6).
//
//   * A session marker (snapshots/session.json) is written when a project is opened and removed
//     when it is closed cleanly. Finding one on open means the previous session ended
//     abnormally.
//   * Snapshots (snapshots/autosave-<n>.hdp.json) are written periodically from an immutable
//     model snapshot on a background thread, with the same atomic procedure as a save, and
//     thinned to a fixed count. They never replace the document by themselves.
//   * A recovery guard (snapshots/recovery.json) is written while the user is offered a
//     recovery and removed afterwards. Finding one means the previous recovery attempt itself
//     crashed, and the application should not open the snapshot automatically again.
//
// The schedule is plain logic driven by the caller's clock, so it is testable without waiting.

#pragma once

#include "hp/project/bundle.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace hp::project {

namespace layout {
inline constexpr std::string_view session_marker = "snapshots/session.json";
inline constexpr std::string_view recovery_guard = "snapshots/recovery.json";
inline constexpr std::string_view snapshot_prefix = "autosave-";
inline constexpr std::string_view snapshot_suffix = ".hdp.json";
} // namespace layout

struct SessionInfo {
    std::uint64_t process_id = 0;
    std::string started; ///< caller-formatted time, for display only
    std::string host;    ///< caller-supplied machine name, for display only
};

FsStatus write_session_marker(IBundleFileSystem& fs, const SessionInfo& info);
FsStatus clear_session_marker(IBundleFileSystem& fs);
/// The marker left by a previous session, if any (a marker that cannot be parsed is reported
/// with default fields).
[[nodiscard]] std::optional<SessionInfo> read_session_marker(IBundleFileSystem& fs);

FsStatus begin_recovery(IBundleFileSystem& fs);
FsStatus end_recovery(IBundleFileSystem& fs);

/// When to take the next snapshot. Not thread-safe; owned by the UI or command thread.
class AutosaveSchedule {
public:
    using Clock = std::chrono::steady_clock;

    explicit AutosaveSchedule(Clock::duration interval = std::chrono::minutes(2)) noexcept;

    void set_interval(Clock::duration interval) noexcept { interval_ = interval; }
    [[nodiscard]] Clock::duration interval() const noexcept { return interval_; }

    /// The model changed.
    void edited(Clock::time_point now) noexcept;
    /// The user saved; changes up to now are on disk.
    void saved(Clock::time_point now) noexcept;
    /// True if a snapshot should start now: there are unsaved changes, no snapshot is
    /// running, and the interval has passed since the first unsnapshotted change.
    [[nodiscard]] bool due(Clock::time_point now) const noexcept;
    /// A snapshot of the model as of `now` has been handed to the writer.
    void started(Clock::time_point now) noexcept;
    /// The writer finished. On failure the changes stay pending and are retried after the
    /// interval.
    void finished(Clock::time_point now, bool ok) noexcept;

    [[nodiscard]] bool dirty() const noexcept { return pending_since_.has_value(); }
    [[nodiscard]] bool running() const noexcept { return running_; }

private:
    Clock::duration interval_;
    std::optional<Clock::time_point> pending_since_; ///< first change not in a snapshot
    std::optional<Clock::time_point> edit_during_run_;
    bool running_ = false;
};

/// Writes one snapshot (validate, serialise, write atomically, thin to `keep`).
FsStatus write_snapshot(IBundleFileSystem& fs, const Project& project, std::size_t keep,
                        std::string& path_out, const ProductMaxima& maxima = product_maxima());

/// What a previous session left behind.
struct SessionAssessment {
    bool abnormal_exit = false;     ///< a session marker was found
    bool recovery_crashed = false;  ///< a recovery guard was found
    std::optional<SessionInfo> previous;
    std::string newest_snapshot;    ///< newest snapshot that loads, if any
    bool snapshot_differs = false;  ///< it differs from the saved document
};

[[nodiscard]] SessionAssessment assess_previous_session(IBundleFileSystem& fs, const LoadOptions& load = {});

/// Makes a snapshot the document. The current document becomes the newest backup first, so
/// nothing is lost.
FsStatus restore_snapshot(IBundleFileSystem& fs, std::string_view snapshot, const LoadOptions& load = {},
                          const SaveOptions& save = {});

/// Background snapshot writer. submit() hands over an immutable model snapshot and returns at
/// once; the worker writes the newest one it has been given (older pending ones are skipped).
/// The file system object must allow use from the worker thread while it is alive.
class AutosaveWriter {
public:
    explicit AutosaveWriter(IBundleFileSystem& fs, std::size_t keep = 5);
    ~AutosaveWriter();
    AutosaveWriter(const AutosaveWriter&) = delete;
    AutosaveWriter& operator=(const AutosaveWriter&) = delete;
    AutosaveWriter(AutosaveWriter&&) = delete;
    AutosaveWriter& operator=(AutosaveWriter&&) = delete;

    void submit(std::shared_ptr<const Project> snapshot);
    /// Waits until nothing is pending or being written.
    void flush();
    /// Stops the worker; pending snapshots that have not started are dropped.
    void stop();

    [[nodiscard]] std::uint64_t written() const;
    [[nodiscard]] std::uint64_t failed() const;
    [[nodiscard]] FsStatus last_status() const;

private:
    void run();

    IBundleFileSystem& fs_;
    std::size_t keep_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::shared_ptr<const Project> pending_;
    bool busy_ = false;
    bool stopping_ = false;
    std::uint64_t written_ = 0;
    std::uint64_t failed_ = 0;
    FsStatus last_;
    std::thread thread_;
};

} // namespace hp::project
