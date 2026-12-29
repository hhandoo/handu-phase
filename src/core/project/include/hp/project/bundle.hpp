// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The project folder bundle: layout, save procedure and open-with-recovery (ADR 0006, items 1,
// 5 and 8). Works on any IBundleFileSystem, so the same code runs on every platform and in
// tests with an in-memory file system.
//
// Save order (each step durable before the next starts):
//   1. new plugin state files (state/<sha256>.bin), written atomically, never changed again;
//   2. a copy of the current document in backups/ (written atomically);
//   3. the new document, written to a temporary file, flushed and renamed over the old one;
//   4. old backups beyond the retention count are removed.
// A crash at any point leaves project.hdp.json holding the old or the new document.
//
// Open order:
//   1. the document is read (size-checked first) and loaded;
//   2. if it loads, stale temporary files are removed;
//   (steps 2 and 3 change the bundle, so they run only while the caller holds the bundle lock:
//   without it a temporary file may belong to a save that another session is running;)
//   3. if it is missing, the only complete temporary document or else the newest valid backup
//      is put in its place, and the result says so;
//   4. a document this build cannot read (newer format, or damaged) is never replaced
//      automatically: the result lists the candidates and the caller asks the user, then
//      calls restore_document().

#pragma once

#include "hp/project/document.hpp"
#include "hp/project/file_system.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hp::project {

namespace layout {
inline constexpr std::string_view document = "project.hdp.json";
inline constexpr std::string_view media = "media";
inline constexpr std::string_view media_recorded = "media/recorded";
inline constexpr std::string_view media_imported = "media/imported";
inline constexpr std::string_view state = "state";
inline constexpr std::string_view snapshots = "snapshots";
inline constexpr std::string_view backups = "backups";
inline constexpr std::string_view renders = "renders";
inline constexpr std::string_view cache = "cache";
inline constexpr std::string_view lock = ".lock";
/// Prefix and suffix of numbered backups: backups/project-000042.hdp.json.
inline constexpr std::string_view backup_prefix = "project-";
inline constexpr std::string_view backup_suffix = ".hdp.json";
/// Damaged documents are renamed to project.hdp.json.damaged-<n> before a restore.
inline constexpr std::string_view damaged_infix = ".damaged-";
} // namespace layout

/// Creates every folder of the layout (existing real folders are kept).
FsStatus create_layout(IBundleFileSystem& fs);

/// Writes a plugin state file for `bytes` unless one with that digest and size exists.
/// `sha256_out` receives the digest. The file is written atomically.
FsStatus put_state(IBundleFileSystem& fs, std::string_view bytes, std::string& sha256_out);

// ---- numbered files (backups, snapshots) --------------------------------------------------------

struct NumberedFile {
    std::uint64_t number = 0;
    std::string path; ///< bundle path
};

/// Files "<folder>/<prefix><6+ digits><suffix>", oldest first. Links and other non-files are
/// ignored, and so are names with more than 6 digits and a leading zero (not a form that
/// numbered_path() writes), so that each number belongs to one name.
FsStatus list_numbered(IBundleFileSystem& fs, std::string_view folder, std::string_view prefix,
                       std::string_view suffix, std::vector<NumberedFile>& out);

/// Highest number a numbered file can carry (18 digits).
inline constexpr std::uint64_t kMaxSeriesNumber = 999'999'999'999'999'999ULL;

/// The number for the next file of a series: one above the highest number used by any entry
/// of that name form (files, links, folders alike, so that a name taken by something that is
/// not a file never blocks the series), 1 for an empty series. Gaps and names that are not of
/// the form are ignored. If the highest number is kMaxSeriesNumber, the series is renumbered
/// first: its files are renamed, oldest first, to 1, 2, 3, ... (renames that keep the order,
/// so a crash part-way leaves a valid series), and the next number follows them, skipping any
/// number that something other than a file holds.
FsStatus next_numbered(IBundleFileSystem& fs, std::string_view folder, std::string_view prefix,
                       std::string_view suffix, std::uint64_t& next);

/// Bundle path for number `n` in a numbered series.
[[nodiscard]] std::string numbered_path(std::string_view folder, std::string_view prefix,
                                        std::uint64_t n, std::string_view suffix);

/// Removes the oldest files of a series so that at most `keep` remain.
FsStatus prune_numbered(IBundleFileSystem& fs, std::string_view folder, std::string_view prefix,
                        std::string_view suffix, std::size_t keep);

// ---- save ---------------------------------------------------------------------------------------

struct SaveOptions {
    ProductMaxima maxima = product_maxima();
    std::size_t keep_backups = 10; ///< 0 keeps no backup
};

struct SaveResult {
    FsStatus status;
    std::optional<ValidationIssue> issue; ///< set if the project failed validation
    std::string backup;                   ///< bundle path of the backup made, if any
    std::uint64_t bytes = 0;              ///< document size

    [[nodiscard]] bool ok() const noexcept { return status.ok() && !issue; }
};

/// Saves a project. File-based plugin state must already be in state/ (see put_state()); a
/// project that refers to a missing state file is not saved.
SaveResult save_project(IBundleFileSystem& fs, const Project& project, const SaveOptions& options = {});

/// Steps 2 to 4 of the save procedure for already serialised document text.
SaveResult save_document_text(IBundleFileSystem& fs, std::string_view text, const SaveOptions& options = {});

// ---- open ---------------------------------------------------------------------------------------

enum class OpenStatus : std::uint8_t {
    ok,             ///< the document loaded as it was
    recovered,      ///< the document was missing and was restored from `recovered_from`
    newer_version,  ///< the document needs a newer build; nothing was changed
    needs_decision, ///< the document is damaged (or several candidates exist); nothing was
                    ///< changed; `candidates` lists what restore_document() can use
    not_found,      ///< no document and nothing to recover from
    io_error,       ///< the file system failed; see `fs`
};

[[nodiscard]] std::string_view open_status_name(OpenStatus s) noexcept;

struct OpenOptions {
    LoadOptions load;
    bool recover = true;              ///< allow the automatic steps 2 and 3
    bool verify_state_hashes = false; ///< also hash every state file (size is always checked)
    /// The owner text this session passed to acquire_lock(). Steps 2 and 3 run only if the
    /// lock file holds exactly this text (see holds_lock()); otherwise open_project() changes
    /// nothing, as with `recover = false`, and sets OpenResult::lock_not_held.
    std::string lock_owner;
};

struct OpenResult {
    OpenStatus status = OpenStatus::io_error;
    LoadResult load;                     ///< the loaded document (or why it did not load)
    FsStatus fs;
    std::string recovered_from;          ///< recovered: bundle path used
    std::vector<std::string> candidates; ///< needs_decision: loadable documents, best first
    std::vector<std::string> removed;    ///< stale temporary files removed
    std::vector<std::string> missing_state; ///< state files that are missing or do not match
    bool lock_not_held = false; ///< recovery was allowed but skipped: the lock is not ours

    [[nodiscard]] bool usable() const noexcept {
        return status == OpenStatus::ok || status == OpenStatus::recovered;
    }
};

OpenResult open_project(IBundleFileSystem& fs, const OpenOptions& options = {});

/// Replaces the document with `candidate` (a bundle path from OpenResult::candidates, or any
/// loadable document in the bundle) after renaming the current document, if any, to
/// "project.hdp.json.damaged-<n>". `aside` receives that name. The candidate must load.
/// The candidate is first put in a complete temporary document next to the document, so a
/// crash at any point leaves either the old document, or the candidate as the document, or no
/// document but that temporary file, which open_project() restores (or lists) as usual.
/// Refuses with FsError::access_denied unless the bundle lock is held by `lock_owner`, because
/// a candidate may be the temporary document of a save that another session is running.
FsStatus restore_document(IBundleFileSystem& fs, std::string_view candidate, std::string_view lock_owner,
                          std::string& aside, const LoadOptions& load = {});

/// Removes stale temporary files in the bundle's own folders (the project folder, state/,
/// backups/ and snapshots/). Refuses with FsError::access_denied unless the bundle lock is held
/// by `lock_owner` (see holds_lock()), because a temporary file may belong to a save that
/// another session is running.
FsStatus remove_stale_temporaries(IBundleFileSystem& fs, std::string_view lock_owner,
                                  std::vector<std::string>& removed);

// ---- lock ---------------------------------------------------------------------------------------

/// Creates the lock file exclusively with `owner` (free text, for example process and host).
/// Fails with FsError::exists if another session holds it; `holder` then receives its text.
FsStatus acquire_lock(IBundleFileSystem& fs, std::string_view owner, std::string& holder);
/// Replaces a lock left behind by a session that no longer runs (a crash keeps its lock file).
/// Whether `stale_holder` (the text acquire_lock() reported) is stale is the caller's decision,
/// for example because the user confirms it or its process is known to have ended; the lock is
/// taken over only if it still holds exactly that text. Fails with FsError::exists, `holder`
/// receiving the current text, if another session holds or took the lock in the meantime.
/// `owner` must not be empty or equal to `stale_holder`. A crash while a lock is being created
/// can leave it empty; an empty `stale_holder` takes over such a lock.
FsStatus take_over_lock(IBundleFileSystem& fs, std::string_view stale_holder, std::string_view owner,
                        std::string& holder);
FsStatus release_lock(IBundleFileSystem& fs);
/// True if the lock file exists and holds exactly `owner` (which must not be empty). Owner
/// texts must therefore be unique per session.
[[nodiscard]] bool holds_lock(IBundleFileSystem& fs, std::string_view owner);

} // namespace hp::project
