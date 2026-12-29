// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/bundle.hpp"

#include "hp/project/sha256.hpp"

#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace hp::project {

std::string_view open_status_name(OpenStatus s) noexcept {
    switch (s) {
    case OpenStatus::ok: return "ok";
    case OpenStatus::recovered: return "recovered";
    case OpenStatus::newer_version: return "newer_version";
    case OpenStatus::needs_decision: return "needs_decision";
    case OpenStatus::not_found: return "not_found";
    case OpenStatus::io_error: return "io_error";
    }
    return "unknown";
}

namespace {

std::string join(std::string_view folder, std::string_view name) {
    if (folder.empty()) {
        return std::string(name);
    }
    std::string p(folder);
    p.push_back('/');
    p.append(name);
    return p;
}

/// Number in "<prefix><digits><suffix>", or nullopt. The digits must be the form that
/// numbered_path() writes (6 digits, or more without a leading zero), so that no two names of
/// a series carry the same number.
std::optional<std::uint64_t> parse_numbered(std::string_view name, std::string_view prefix,
                                            std::string_view suffix) {
    if (name.size() <= prefix.size() + suffix.size() || name.substr(0, prefix.size()) != prefix ||
        name.substr(name.size() - suffix.size()) != suffix) {
        return std::nullopt;
    }
    const std::string_view digits = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    if (digits.size() < 6 || digits.size() > 18 || (digits.size() > 6 && digits.front() == '0')) {
        return std::nullopt;
    }
    std::uint64_t n = 0;
    const auto r = std::from_chars(digits.data(), digits.data() + digits.size(), n);
    if (r.ec != std::errc() || r.ptr != digits.data() + digits.size()) {
        return std::nullopt;
    }
    return n;
}

/// 64 bits for a temporary name, from a digest of `text` (the file system has no random source).
std::uint64_t bits_of(std::string_view text) {
    const std::string digest = sha256_hex(text);
    std::uint64_t bits = 0;
    (void)std::from_chars(digest.data(), digest.data() + 16, bits, 16);
    return bits;
}

/// Reads and loads a document; `status` receives file-system errors.
LoadResult read_and_load(IBundleFileSystem& fs, std::string_view path, const LoadOptions& options,
                         FsStatus& status, std::string* text_out = nullptr) {
    std::string text;
    status = fs.read_file(path, options.limits.max_document_bytes, text);
    LoadResult result;
    if (!status.ok()) {
        if (status.error == FsError::too_large) {
            result.error = LoadError::decode;
            result.decode_error = DecodeError::too_large;
            result.message = "document longer than the limit";
        } else {
            result.error = LoadError::internal;
            result.message = "cannot read " + std::string(path) + ": " +
                             std::string(fs_error_name(status.error));
        }
        return result;
    }
    result = load_document(text, options);
    if (text_out != nullptr) {
        *text_out = std::move(text);
    }
    return result;
}

void check_state_files(IBundleFileSystem& fs, const Project& project, bool hash, OpenResult& result) {
    std::unordered_set<std::string> seen;
    for (const Track& t : project.tracks) {
        for (const PluginSlot& s : t.plugins) {
            if (s.state.storage != StateStorage::file || !seen.insert(s.state.sha256).second) {
                continue;
            }
            const std::string path = state_file_path(s.state.sha256);
            DirEntry e;
            FsStatus st = fs.stat(path, e);
            bool good = st.ok() && e.kind == EntryKind::file && e.size == s.state.size;
            if (good && hash) {
                std::string bytes;
                st = fs.read_file(path, s.state.size, bytes);
                good = st.ok() && sha256_hex(bytes) == s.state.sha256;
            }
            if (!good) {
                result.missing_state.push_back(path);
            }
        }
    }
}

} // namespace

FsStatus create_layout(IBundleFileSystem& fs) {
    for (const std::string_view folder :
         {layout::media, layout::media_recorded, layout::media_imported, layout::state, layout::snapshots,
          layout::backups, layout::renders, layout::cache}) {
        FsStatus st = fs.create_folder(folder);
        if (!st.ok()) {
            return st;
        }
    }
    return FsStatus::success();
}

FsStatus put_state(IBundleFileSystem& fs, std::string_view bytes, std::string& sha256_out) {
    sha256_out = sha256_hex(bytes);
    const std::string path = state_file_path(sha256_out);
    DirEntry e;
    const FsStatus st = fs.stat(path, e);
    if (st.ok() && e.kind == EntryKind::file && e.size == bytes.size()) {
        return FsStatus::success(); // content-addressed: same digest and size, same content
    }
    if (st.ok() && e.kind != EntryKind::file) {
        return FsStatus::failure(e.kind == EntryKind::link ? FsError::link : FsError::not_a_file, 0, path);
    }
    if (!st.ok() && st.error != FsError::not_found) {
        return st;
    }
    return fs.write_atomic(path, bytes);
}

FsStatus list_numbered(IBundleFileSystem& fs, std::string_view folder, std::string_view prefix,
                       std::string_view suffix, std::vector<NumberedFile>& out) {
    out.clear();
    std::vector<DirEntry> entries;
    FsStatus st = fs.list(folder, entries);
    if (!st.ok()) {
        return st;
    }
    for (const DirEntry& e : entries) {
        if (e.kind != EntryKind::file) {
            continue;
        }
        if (const auto n = parse_numbered(e.name, prefix, suffix)) {
            out.push_back(NumberedFile{*n, join(folder, e.name)});
        }
    }
    std::sort(out.begin(), out.end(),
              [](const NumberedFile& a, const NumberedFile& b) { return a.number < b.number; });
    return FsStatus::success();
}

std::string numbered_path(std::string_view folder, std::string_view prefix, std::uint64_t n,
                          std::string_view suffix) {
    std::string digits = std::to_string(n);
    if (digits.size() < 6) {
        digits.insert(0, 6 - digits.size(), '0');
    }
    std::string name(prefix);
    name += digits;
    name += suffix;
    return join(folder, name);
}

FsStatus next_numbered(IBundleFileSystem& fs, std::string_view folder, std::string_view prefix,
                       std::string_view suffix, std::uint64_t& next) {
    next = 0;
    std::vector<DirEntry> entries;
    FsStatus st = fs.list(folder, entries);
    if (!st.ok()) {
        return st;
    }
    std::uint64_t highest = 0;
    std::unordered_set<std::uint64_t> not_files; // numbers held by links, folders, ...
    for (const DirEntry& e : entries) {
        if (const auto n = parse_numbered(e.name, prefix, suffix)) {
            highest = std::max(highest, *n);
            if (e.kind != EntryKind::file) {
                not_files.insert(*n);
            }
        }
    }
    if (highest < kMaxSeriesNumber) {
        next = highest + 1;
        return FsStatus::success();
    }
    // Exhausted (only reachable through files planted or damaged with huge numbers): renumber.
    // The files have distinct numbers in ascending order; each moves down to the lowest number
    // not yet given out and not held by something else, which is never above its own number and
    // is free once the files below it have moved. A rename never replaces anything.
    std::vector<NumberedFile> files;
    st = list_numbered(fs, folder, prefix, suffix, files);
    if (!st.ok()) {
        return st;
    }
    const auto free_after = [&not_files](std::uint64_t k) {
        do {
            ++k;
        } while (not_files.count(k) != 0);
        return k;
    };
    std::uint64_t n = 0;
    for (const NumberedFile& f : files) {
        n = free_after(n);
        const std::string target = numbered_path(folder, prefix, n, suffix);
        if (f.path == target) {
            continue;
        }
        st = fs.rename(f.path, target, /*replace=*/false);
        if (!st.ok()) {
            return st;
        }
    }
    next = free_after(n);
    return FsStatus::success();
}

FsStatus prune_numbered(IBundleFileSystem& fs, std::string_view folder, std::string_view prefix,
                        std::string_view suffix, std::size_t keep) {
    std::vector<NumberedFile> files;
    FsStatus st = list_numbered(fs, folder, prefix, suffix, files);
    if (!st.ok()) {
        return st;
    }
    if (files.size() <= keep) {
        return FsStatus::success();
    }
    for (std::size_t i = 0; i + keep < files.size(); ++i) {
        st = fs.remove_file(files[i].path);
        if (!st.ok() && st.error != FsError::not_found) {
            return st;
        }
    }
    return FsStatus::success();
}

SaveResult save_document_text(IBundleFileSystem& fs, std::string_view text, const SaveOptions& options) {
    SaveResult result;
    result.bytes = text.size();
    // Step 2: keep the current document as the newest backup. A copy (not a hard link), so
    // that the backup never shares data with a file that might be linked from elsewhere.
    if (options.keep_backups > 0) {
        std::string current;
        FsStatus st = fs.read_file(layout::document, options.maxima.document_bytes, current);
        if (st.ok()) {
            st = fs.create_folder(layout::backups);
            std::uint64_t next = 0;
            if (st.ok()) {
                st = next_numbered(fs, layout::backups, layout::backup_prefix, layout::backup_suffix, next);
            }
            if (st.ok()) {
                result.backup = numbered_path(layout::backups, layout::backup_prefix, next, layout::backup_suffix);
                st = fs.write_atomic(result.backup, current);
            }
            if (!st.ok()) {
                result.status = st;
                return result;
            }
        } else if (st.error != FsError::not_found) {
            result.status = st;
            return result;
        }
    }
    // Step 3: the document itself.
    result.status = fs.write_atomic(layout::document, text);
    if (!result.status.ok()) {
        return result;
    }
    // Step 4: retention. A failure here does not affect the saved document.
    if (!result.backup.empty()) {
        (void)prune_numbered(fs, layout::backups, layout::backup_prefix, layout::backup_suffix,
                             options.keep_backups);
    }
    return result;
}

SaveResult save_project(IBundleFileSystem& fs, const Project& project, const SaveOptions& options) {
    SaveResult result;
    SerializeResult serialized = serialize_document(project, options.maxima);
    if (!serialized.ok()) {
        result.issue = std::move(serialized.issue);
        return result;
    }
    // Step 1 is the caller's (put_state()); check that it happened.
    std::unordered_set<std::string> seen;
    for (const Track& t : project.tracks) {
        for (const PluginSlot& s : t.plugins) {
            if (s.state.storage != StateStorage::file || !seen.insert(s.state.sha256).second) {
                continue;
            }
            DirEntry e;
            const std::string path = state_file_path(s.state.sha256);
            const FsStatus st = fs.stat(path, e);
            if (!st.ok() || e.kind != EntryKind::file || e.size != s.state.size) {
                result.status = FsStatus::failure(st.ok() ? FsError::not_a_file : st.error, st.native,
                                                  "state file missing or wrong size: " + path);
                return result;
            }
        }
    }
    return save_document_text(fs, serialized.text, options);
}

FsStatus remove_stale_temporaries(IBundleFileSystem& fs, std::string_view lock_owner,
                                  std::vector<std::string>& removed) {
    if (!holds_lock(fs, lock_owner)) {
        return FsStatus::failure(FsError::access_denied, 0, "the bundle lock is not held by this session");
    }
    for (const std::string_view folder :
         {std::string_view{}, layout::state, layout::backups, layout::snapshots}) {
        std::vector<DirEntry> entries;
        FsStatus st = fs.list(folder, entries);
        if (st.error == FsError::not_found) {
            continue;
        }
        if (!st.ok()) {
            return st;
        }
        for (const DirEntry& e : entries) {
            if ((e.kind == EntryKind::file || e.kind == EntryKind::link) && is_temp_name(e.name)) {
                const std::string path = join(folder, e.name);
                st = fs.remove_file(path);
                if (!st.ok() && st.error != FsError::not_found) {
                    return st;
                }
                removed.push_back(path);
            }
        }
    }
    return FsStatus::success();
}

OpenResult open_project(IBundleFileSystem& fs, const OpenOptions& options) {
    OpenResult result;
    std::vector<DirEntry> root;
    result.fs = fs.list({}, root);
    if (!result.fs.ok()) {
        result.status = OpenStatus::io_error;
        return result;
    }
    bool have_document = false;
    std::vector<std::string> temps;
    for (const DirEntry& e : root) {
        if (e.name == layout::document) {
            have_document = true;
            if (e.kind != EntryKind::file) {
                result.fs = FsStatus::failure(e.kind == EntryKind::link ? FsError::link : FsError::not_a_file, 0,
                                              std::string(layout::document));
                result.status = OpenStatus::io_error;
                return result;
            }
        } else if (e.kind == EntryKind::file && is_temp_name_for(e.name, layout::document)) {
            temps.push_back(e.name);
        }
    }
    std::sort(temps.begin(), temps.end());
    // Steps 2 and 3 remove and rename files that a save in another session may be using.
    const bool may_change = options.recover && holds_lock(fs, options.lock_owner);
    result.lock_not_held = options.recover && !may_change;

    if (have_document) {
        FsStatus st;
        result.load = read_and_load(fs, layout::document, options.load, st);
        if (!st.ok() && st.error != FsError::too_large) {
            result.fs = st;
            result.status = OpenStatus::io_error;
            return result;
        }
        if (result.load.ok()) {
            result.status = OpenStatus::ok;
            if (may_change) {
                result.fs = remove_stale_temporaries(fs, options.lock_owner, result.removed);
            }
            check_state_files(fs, result.load.project, options.verify_state_hashes, result);
            return result;
        }
        if (result.load.error == LoadError::too_new) {
            result.status = OpenStatus::newer_version;
            return result;
        }
        // Damaged: list what could replace it, but change nothing.
        result.status = OpenStatus::needs_decision;
    }

    // Candidates: complete temporary documents, then backups from newest to oldest.
    std::vector<std::string> good_temps;
    for (const std::string& t : temps) {
        FsStatus st;
        if (read_and_load(fs, t, options.load, st).ok()) {
            good_temps.push_back(t);
        }
    }
    std::vector<std::string> good_backups;
    {
        std::vector<NumberedFile> backups;
        const FsStatus st = list_numbered(fs, layout::backups, layout::backup_prefix, layout::backup_suffix, backups);
        if (!st.ok() && st.error != FsError::not_found) {
            result.fs = st;
            result.status = OpenStatus::io_error;
            return result;
        }
        for (auto it = backups.rbegin(); it != backups.rend(); ++it) {
            FsStatus rst;
            if (read_and_load(fs, it->path, options.load, rst).ok()) {
                good_backups.push_back(it->path);
            }
        }
    }

    if (have_document) {
        result.candidates = good_temps;
        result.candidates.insert(result.candidates.end(), good_backups.begin(), good_backups.end());
        return result;
    }

    // The document is missing: an interrupted first save, or a file system that lost the
    // rename. Restore automatically only when the choice is unambiguous.
    if (!may_change) {
        result.candidates = good_temps;
        result.candidates.insert(result.candidates.end(), good_backups.begin(), good_backups.end());
        result.status = result.candidates.empty() ? OpenStatus::not_found : OpenStatus::needs_decision;
        return result;
    }
    if (good_temps.size() > 1) {
        result.candidates = good_temps;
        result.candidates.insert(result.candidates.end(), good_backups.begin(), good_backups.end());
        result.status = OpenStatus::needs_decision;
        return result;
    }
    if (good_temps.size() == 1) {
        result.fs = fs.rename(good_temps.front(), layout::document, /*replace=*/false);
        result.recovered_from = good_temps.front();
    } else if (!good_backups.empty()) {
        std::string text;
        result.fs = fs.read_file(good_backups.front(), options.load.limits.max_document_bytes, text);
        if (result.fs.ok()) {
            result.fs = fs.write_atomic(layout::document, text);
        }
        result.recovered_from = good_backups.front();
    } else {
        result.status = OpenStatus::not_found;
        return result;
    }
    if (!result.fs.ok()) {
        result.status = OpenStatus::io_error;
        return result;
    }
    FsStatus st;
    result.load = read_and_load(fs, layout::document, options.load, st);
    if (!st.ok() || !result.load.ok()) {
        result.fs = st;
        result.status = OpenStatus::io_error;
        return result;
    }
    result.status = OpenStatus::recovered;
    result.fs = remove_stale_temporaries(fs, options.lock_owner, result.removed);
    check_state_files(fs, result.load.project, options.verify_state_hashes, result);
    return result;
}

FsStatus restore_document(IBundleFileSystem& fs, std::string_view candidate, std::string_view lock_owner,
                          std::string& aside, const LoadOptions& load) {
    aside.clear();
    // The renames below would take a temporary document from under a save in another session.
    if (!holds_lock(fs, lock_owner)) {
        return FsStatus::failure(FsError::access_denied, 0, "the bundle lock is not held by this session");
    }
    if (candidate == layout::document) {
        return FsStatus::failure(FsError::invalid_path, 0, "candidate is the document itself");
    }
    std::string text;
    FsStatus st;
    const LoadResult loaded = read_and_load(fs, candidate, load, st, &text);
    if (!st.ok()) {
        return st;
    }
    if (!loaded.ok()) {
        return FsStatus::failure(FsError::not_a_file, 0, "candidate does not load: " + loaded.message);
    }
    DirEntry e;
    st = fs.stat(layout::document, e);
    if (st.error == FsError::not_found) {
        return fs.write_atomic(layout::document, text);
    }
    if (!st.ok()) {
        return st;
    }
    // The document exists and is moved aside, which leaves a moment without a document. A
    // complete temporary document holding the candidate exists before that moment, so a crash
    // in it leaves what open_project() recovers by itself (or lists as a candidate again):
    //   1. the candidate as a complete temporary document (a root temporary is used as it is);
    //   2. the document renamed to project.hdp.json.damaged-<n>;
    //   3. the temporary document renamed to project.hdp.json.
    std::string temp;
    if (candidate.find('/') == std::string_view::npos && is_temp_name_for(candidate, layout::document)) {
        temp = std::string(candidate);
    } else {
        const std::uint64_t bits = bits_of(text);
        for (std::uint64_t attempt = 0;; ++attempt) {
            temp = temp_name_for(layout::document, bits ^ attempt);
            st = fs.create_exclusive(temp, text);
            if (st.ok()) {
                break;
            }
            if (st.error != FsError::exists || attempt == 64) {
                return st;
            }
        }
    }
    for (std::uint64_t n = 1;; ++n) {
        std::string name(layout::document);
        name += layout::damaged_infix;
        name += std::to_string(n);
        DirEntry probe;
        const FsStatus pst = fs.stat(name, probe);
        if (pst.error == FsError::not_found) {
            st = fs.rename(layout::document, name, /*replace=*/false);
            if (!st.ok()) {
                return st;
            }
            aside = name;
            break;
        }
        if (!pst.ok()) {
            return pst;
        }
    }
    return fs.rename(temp, layout::document, /*replace=*/false);
}

FsStatus acquire_lock(IBundleFileSystem& fs, std::string_view owner, std::string& holder) {
    holder.clear();
    FsStatus st = fs.create_exclusive(layout::lock, owner);
    if (st.error == FsError::exists) {
        (void)fs.read_file(layout::lock, 4096, holder);
    }
    return st;
}

FsStatus take_over_lock(IBundleFileSystem& fs, std::string_view stale_view, std::string_view owner,
                        std::string& holder) {
    const std::string stale_holder(stale_view); // `holder` may be what `stale_view` refers to
    holder.clear();
    if (owner.empty() || owner == stale_holder) {
        return FsStatus::failure(FsError::invalid_path, 0, "the new owner text must be new and not empty");
    }
    FsStatus st = fs.read_file(layout::lock, 4096, holder);
    if (st.error == FsError::not_found) {
        return acquire_lock(fs, owner, holder);
    }
    if (!st.ok()) {
        return st;
    }
    if (holder != stale_holder) {
        return FsStatus::failure(FsError::exists, 0, "the lock has another holder");
    }
    // Move the lock aside under a temporary name before checking it again: of two sessions
    // taking over at once only one rename succeeds, and a lock that another session put there
    // in between is put back. A crash leaves the moved file for remove_stale_temporaries().
    const std::string moved = temp_name_for(layout::lock, bits_of(owner));
    st = fs.rename(layout::lock, moved, /*replace=*/false);
    if (st.error == FsError::not_found) {
        (void)fs.read_file(layout::lock, 4096, holder);
        return FsStatus::failure(FsError::exists, 0, "the lock was taken over by another session");
    }
    if (!st.ok()) {
        return st;
    }
    st = fs.read_file(moved, 4096, holder);
    if (!st.ok() || holder != stale_holder) {
        (void)fs.rename(moved, layout::lock, /*replace=*/false);
        return st.ok() ? FsStatus::failure(FsError::exists, 0, "the lock has another holder") : st;
    }
    (void)fs.remove_file(moved);
    return acquire_lock(fs, owner, holder);
}

FsStatus release_lock(IBundleFileSystem& fs) {
    return fs.remove_file(layout::lock);
}

bool holds_lock(IBundleFileSystem& fs, std::string_view owner) {
    if (owner.empty()) {
        return false;
    }
    std::string holder;
    return fs.read_file(layout::lock, 4096, holder).ok() && holder == owner;
}

} // namespace hp::project
