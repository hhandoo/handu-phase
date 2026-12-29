// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/autosave.hpp"

#include <utility>

namespace hp::project {

namespace {

constexpr std::uint64_t kMarkerBytes = 4096;

DecodeLimits small_limits() {
    DecodeLimits l = default_decode_limits();
    l.max_document_bytes = kMarkerBytes;
    l.max_depth = 4;
    l.max_string_bytes = 1024;
    l.max_array_elements = 16;
    l.max_object_members = 16;
    l.max_values = 64;
    l.max_memory_bytes = 64 * 1024;
    return l;
}

} // namespace

FsStatus write_session_marker(IBundleFileSystem& fs, const SessionInfo& info) {
    FsStatus st = fs.create_folder(layout::snapshots);
    if (!st.ok()) {
        return st;
    }
    Json j = Json::object();
    j["processId"] = info.process_id;
    j["started"] = info.started;
    j["host"] = info.host;
    std::string text;
    try {
        text = canonical_text(j);
    } catch (const std::exception&) {
        return FsStatus::failure(FsError::invalid_path, 0, "session information is not valid UTF-8");
    }
    return fs.write_atomic(layout::session_marker, text);
}

FsStatus clear_session_marker(IBundleFileSystem& fs) {
    const FsStatus st = fs.remove_file(layout::session_marker);
    return st.error == FsError::not_found ? FsStatus::success() : st;
}

std::optional<SessionInfo> read_session_marker(IBundleFileSystem& fs) {
    std::string text;
    const FsStatus st = fs.read_file(layout::session_marker, kMarkerBytes, text);
    if (st.error == FsError::not_found) {
        return std::nullopt;
    }
    SessionInfo info;
    if (!st.ok()) {
        return info;
    }
    const DecodeResult d = decode_json(text, small_limits());
    if (!d.ok() || !d.value.is_object()) {
        return info;
    }
    for (const auto& [key, value] : d.value.get_ref<const Json::object_t&>()) {
        if (key == "processId" && value.is_number_integer() && value.get<std::int64_t>() >= 0) {
            info.process_id = static_cast<std::uint64_t>(value.get<std::int64_t>());
        } else if (key == "started" && value.is_string()) {
            info.started = value.get<std::string>();
        } else if (key == "host" && value.is_string()) {
            info.host = value.get<std::string>();
        }
    }
    return info;
}

FsStatus begin_recovery(IBundleFileSystem& fs) {
    FsStatus st = fs.create_folder(layout::snapshots);
    if (!st.ok()) {
        return st;
    }
    return fs.write_atomic(layout::recovery_guard, "{}\n");
}

FsStatus end_recovery(IBundleFileSystem& fs) {
    const FsStatus st = fs.remove_file(layout::recovery_guard);
    return st.error == FsError::not_found ? FsStatus::success() : st;
}

// ---- schedule -----------------------------------------------------------------------------------

AutosaveSchedule::AutosaveSchedule(Clock::duration interval) noexcept : interval_(interval) {}

void AutosaveSchedule::edited(Clock::time_point now) noexcept {
    if (running_) {
        if (!edit_during_run_) {
            edit_during_run_ = now;
        }
        return;
    }
    if (!pending_since_) {
        pending_since_ = now;
    }
}

void AutosaveSchedule::saved(Clock::time_point) noexcept {
    pending_since_.reset();
    edit_during_run_.reset();
}

bool AutosaveSchedule::due(Clock::time_point now) const noexcept {
    return !running_ && pending_since_ && now - *pending_since_ >= interval_;
}

void AutosaveSchedule::started(Clock::time_point) noexcept {
    running_ = true;
    edit_during_run_.reset();
}

void AutosaveSchedule::finished(Clock::time_point now, bool ok) noexcept {
    running_ = false;
    if (ok) {
        // Changes made while the snapshot was written are pending from when they happened.
        pending_since_ = edit_during_run_;
    } else if (pending_since_ || edit_during_run_) {
        // Retry one interval from now.
        pending_since_ = now;
    }
    edit_during_run_.reset();
}

// ---- snapshots ----------------------------------------------------------------------------------

FsStatus write_snapshot(IBundleFileSystem& fs, const Project& project, std::size_t keep, std::string& path_out,
                        const ProductMaxima& maxima) {
    path_out.clear();
    const SerializeResult s = serialize_document(project, maxima);
    if (!s.ok()) {
        return FsStatus::failure(FsError::io, 0, "project failed validation: " + s.issue->message);
    }
    FsStatus st = fs.create_folder(layout::snapshots);
    if (!st.ok()) {
        return st;
    }
    std::vector<NumberedFile> existing;
    st = list_numbered(fs, layout::snapshots, layout::snapshot_prefix, layout::snapshot_suffix, existing);
    if (!st.ok()) {
        return st;
    }
    const std::uint64_t next = existing.empty() ? 1 : existing.back().number + 1;
    path_out = numbered_path(layout::snapshots, layout::snapshot_prefix, next, layout::snapshot_suffix);
    st = fs.write_atomic(path_out, s.text);
    if (!st.ok()) {
        return st;
    }
    return prune_numbered(fs, layout::snapshots, layout::snapshot_prefix, layout::snapshot_suffix,
                          keep == 0 ? 1 : keep);
}

SessionAssessment assess_previous_session(IBundleFileSystem& fs, const LoadOptions& load) {
    SessionAssessment a;
    a.previous = read_session_marker(fs);
    a.abnormal_exit = a.previous.has_value();
    DirEntry e;
    a.recovery_crashed = fs.stat(layout::recovery_guard, e).ok();
    std::vector<NumberedFile> snaps;
    if (!list_numbered(fs, layout::snapshots, layout::snapshot_prefix, layout::snapshot_suffix, snaps).ok()) {
        return a;
    }
    std::string document;
    const bool have_document = fs.read_file(layout::document, load.limits.max_document_bytes, document).ok();
    for (auto it = snaps.rbegin(); it != snaps.rend(); ++it) {
        std::string text;
        if (!fs.read_file(it->path, load.limits.max_document_bytes, text).ok()) {
            continue;
        }
        if (load_document(text, load).ok()) {
            a.newest_snapshot = it->path;
            a.snapshot_differs = !have_document || text != document;
            break;
        }
    }
    return a;
}

FsStatus restore_snapshot(IBundleFileSystem& fs, std::string_view snapshot, const LoadOptions& load,
                          const SaveOptions& save) {
    std::string text;
    FsStatus st = fs.read_file(snapshot, load.limits.max_document_bytes, text);
    if (!st.ok()) {
        return st;
    }
    const LoadResult r = load_document(text, load);
    if (!r.ok()) {
        return FsStatus::failure(FsError::not_a_file, 0, "snapshot does not load: " + r.message);
    }
    SaveOptions opts = save;
    if (opts.keep_backups == 0) {
        opts.keep_backups = 1; // the document being replaced must survive as a backup
    }
    const SaveResult saved = save_document_text(fs, text, opts);
    return saved.status;
}

// ---- writer -------------------------------------------------------------------------------------

AutosaveWriter::AutosaveWriter(IBundleFileSystem& fs, std::size_t keep)
    : fs_(fs), keep_(keep), thread_([this] { run(); }) {}

AutosaveWriter::~AutosaveWriter() {
    stop();
}

void AutosaveWriter::submit(std::shared_ptr<const Project> snapshot) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return;
        }
        pending_ = std::move(snapshot);
    }
    wake_.notify_one();
}

void AutosaveWriter::flush() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_.wait(lock, [this] { return (!pending_ && !busy_) || stopping_; });
}

void AutosaveWriter::stop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        pending_.reset();
    }
    wake_.notify_all();
    idle_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

std::uint64_t AutosaveWriter::written() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return written_;
}

std::uint64_t AutosaveWriter::failed() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return failed_;
}

FsStatus AutosaveWriter::last_status() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return last_;
}

void AutosaveWriter::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return pending_ || stopping_; });
        if (stopping_) {
            break;
        }
        std::shared_ptr<const Project> job = std::move(pending_);
        pending_.reset();
        busy_ = true;
        lock.unlock();
        std::string path;
        FsStatus st;
        try {
            st = write_snapshot(fs_, *job, keep_, path);
        } catch (const std::exception& e) {
            st = FsStatus::failure(FsError::io, 0, e.what());
        }
        job.reset();
        lock.lock();
        busy_ = false;
        last_ = st;
        if (st.ok()) {
            ++written_;
        } else {
            ++failed_;
        }
        idle_.notify_all();
    }
    busy_ = false;
    idle_.notify_all();
}

} // namespace hp::project
