// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/scan/scanner.hpp"

#include "hp/scan/fingerprint.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <set>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

namespace hp::scan {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr milliseconds kPollInterval{50}; // how often a wait looks at the cancel flag

std::string hex32(std::uint32_t value) {
    constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "0x";
    for (int shift = 28; shift >= 0; shift -= 4) {
        out.push_back(kHex[(value >> shift) & 0xFu]);
    }
    return out;
}

char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool has_extension(const std::filesystem::path& path, const std::string& extension) {
    const std::string actual = path_to_utf8(path.extension());
    if (actual.size() != extension.size()) {
        return false;
    }
    for (std::size_t i = 0; i < actual.size(); ++i) {
        if (ascii_lower(actual[i]) != ascii_lower(extension[i])) {
            return false;
        }
    }
    return true;
}

bool is_under(const std::filesystem::path& file, std::span<const std::filesystem::path> roots) {
    for (const std::filesystem::path& root : roots) {
        const std::filesystem::path relative = file.lexically_normal().lexically_relative(root.lexically_normal());
        if (!relative.empty() && *relative.begin() != std::filesystem::path("..")) {
            return true;
        }
    }
    return false;
}

bool cancelled(const std::atomic<bool>* cancel) noexcept {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

/// One scanner process and its protocol state.
class Session {
public:
    Session(IScannerLauncher& launcher, const ScanOptions& options, ScanReport& report, const std::atomic<bool>* cancel)
        : launcher_(launcher), options_(options), report_(report), cancel_(cancel) {}

    ~Session() { quit(); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    Session(Session&&) = delete;
    Session& operator=(Session&&) = delete;

    enum class Probe : std::uint8_t { Done, Cancelled, LaunchFailed, Retry };

    /// Probes one module and fills `entry` (state, result and plugins).
    Probe probe(const std::string& path, CacheEntry& entry) {
        if (!ensure_running()) {
            return cancelled(cancel_) ? Probe::Cancelled : Probe::LaunchFailed;
        }
        const std::uint32_t seq = ++seq_;
        std::vector<std::byte> frame;
        if (!encode(ProbeMsg{seq, path}, frame)) {
            entry.state = EntryState::Failed;
            entry.result = ProbeResult::BadPath;
            entry.detail = "the path is too long or not valid UTF-8";
            return Probe::Done;
        }
        ++report_.probes;
        if (!channel_->write(frame)) {
            // The process died between probes (for example a thread left behind by the previous
            // module); the module was never started, so try once more in a fresh process.
            discard();
            return Probe::Retry;
        }

        // Wait for Begin: until it arrives, a dead process is not this module's fault.
        bool begun = false;
        auto last_message = Clock::now();
        auto deadline = last_message + options_.probe_timeout;
        entry.plugins.clear();
        for (;;) {
            const auto silence_deadline = last_message + options_.heartbeat_timeout;
            Message message;
            const Wait wait = wait_message(message, std::min(deadline, silence_deadline));
            if (wait == Wait::Cancelled) {
                discard();
                return Probe::Cancelled;
            }
            if (wait == Wait::Closed) {
                if (!begun) {
                    discard();
                    return Probe::Retry;
                }
                const std::optional<std::uint32_t> code = channel_->wait_exit(options_.exit_timeout);
                entry.state = EntryState::Crashed;
                entry.exit_code = code.value_or(0);
                entry.detail = code ? "the scanner process ended with status " + hex32(*code) + " while loading the module"
                                    : "the scanner closed its pipe while loading the module";
                discard();
                return Probe::Done;
            }
            if (wait == Wait::Timeout) {
                if (!begun) {
                    discard(); // the process stopped responding before it touched the module
                    return Probe::Retry;
                }
                entry.state = EntryState::Hung;
                if (Clock::now() >= deadline) {
                    entry.detail = "the probe did not finish within " + std::to_string(options_.probe_timeout.count()) +
                                   " ms; the scanner process was killed";
                } else {
                    entry.detail = "the scanner sent no heartbeat for " +
                                   std::to_string(options_.heartbeat_timeout.count()) +
                                   " ms; the scanner process was killed";
                }
                discard();
                return Probe::Done;
            }
            if (wait == Wait::ProtocolError) {
                entry.state = EntryState::ProtocolError;
                entry.detail = std::string("the scanner sent invalid data (") + decode_error_name(reader_.error()) + ")";
                discard();
                return Probe::Done;
            }
            if (const auto* beat = std::get_if<HeartbeatMsg>(&message); beat != nullptr && beat->seq < seq) {
                // A heartbeat of an earlier probe that crossed its End: harmless, and not this
                // module's doing. It does not count as a sign of life either.
                continue;
            }
            last_message = Clock::now();
            const bool seq_ok = std::visit(
                [&](const auto& m) {
                    using T = std::decay_t<decltype(m)>;
                    if constexpr (std::is_same_v<T, BeginMsg> || std::is_same_v<T, HeartbeatMsg> ||
                                  std::is_same_v<T, PluginMsg> || std::is_same_v<T, EndMsg>) {
                        return m.seq == seq;
                    } else {
                        return false;
                    }
                },
                message);
            if (!seq_ok || (!begun && !std::holds_alternative<BeginMsg>(message)) ||
                (begun && std::holds_alternative<BeginMsg>(message))) {
                entry.state = EntryState::ProtocolError;
                entry.detail = "the scanner sent an unexpected message";
                discard();
                return Probe::Done;
            }
            if (std::holds_alternative<BeginMsg>(message)) {
                begun = true;
                deadline = last_message + options_.probe_timeout;
                continue;
            }
            if (std::holds_alternative<HeartbeatMsg>(message)) {
                continue;
            }
            if (auto* plugin_msg = std::get_if<PluginMsg>(&message)) {
                if (entry.plugins.size() >= kMaxPluginsPerModule) {
                    entry.state = EntryState::ProtocolError;
                    entry.detail = "the scanner reported too many plugins";
                    entry.plugins.clear();
                    discard();
                    return Probe::Done;
                }
                entry.plugins.push_back(std::move(plugin_msg->info));
                continue;
            }
            const EndMsg& end = std::get<EndMsg>(message);
            entry.result = end.result;
            entry.os_error = end.os_error;
            if (end.result == ProbeResult::Ok) {
                entry.state = entry.plugins.empty() ? EntryState::Empty : EntryState::Ok;
                entry.detail.clear();
            } else {
                entry.state = EntryState::Failed;
                entry.plugins.clear();
                entry.detail = probe_result_name(end.result);
                if (end.os_error != 0) {
                    entry.detail += " (system error " + std::to_string(end.os_error) + ")";
                }
                if (!end.detail.empty()) {
                    entry.detail += ": " + end.detail;
                }
            }
            return Probe::Done;
        }
    }

    /// Ends the process in an orderly way, or kills it.
    void quit() noexcept {
        if (channel_ == nullptr) {
            return;
        }
        try {
            std::vector<std::byte> frame;
            if (encode(QuitMsg{}, frame) && channel_->write(frame) && channel_->wait_exit(options_.exit_timeout)) {
                channel_.reset();
                return;
            }
        } catch (...) {
            // Out of memory while quitting: fall through to kill.
        }
        discard();
    }

private:
    enum class Wait : std::uint8_t { Got, Timeout, Closed, ProtocolError, Cancelled };

    Wait wait_message(Message& out, Clock::time_point deadline) {
        for (;;) {
            const FrameReader::Status status = reader_.next(out);
            if (status == FrameReader::Status::Ready) {
                return Wait::Got;
            }
            if (status == FrameReader::Status::Error) {
                return Wait::ProtocolError;
            }
            if (cancelled(cancel_)) {
                return Wait::Cancelled;
            }
            const auto now = Clock::now();
            if (now >= deadline) {
                return Wait::Timeout;
            }
            const auto remaining = std::chrono::duration_cast<milliseconds>(deadline - now) + milliseconds(1);
            const ReadResult read = channel_->read(buffer_, std::min(remaining, kPollInterval));
            if (read.kind == ReadResult::Kind::Closed) {
                return Wait::Closed;
            }
            if (read.kind == ReadResult::Kind::Data &&
                !reader_.feed(std::span<const std::byte>(buffer_.data(), read.bytes))) {
                return Wait::ProtocolError;
            }
        }
    }

    bool ensure_running() {
        if (channel_ != nullptr) {
            // A process that exited after its last probe cannot take another one.
            if (!channel_->wait_exit(milliseconds(0))) {
                return true;
            }
            discard();
        }
        std::string error;
        channel_ = launcher_.launch(error);
        if (channel_ == nullptr) {
            report_.launch_error = error.empty() ? "the scanner process could not be started" : error;
            return false;
        }
        ++report_.processes_started;
        reader_ = FrameReader();
        Message message;
        const Wait wait = wait_message(message, Clock::now() + options_.startup_timeout);
        const auto* hello = std::get_if<HelloMsg>(&message);
        if (wait != Wait::Got || hello == nullptr || hello->version != kProtocolVersion) {
            report_.launch_error = wait == Wait::Got ? "the scanner did not identify itself correctly"
                                                         : "the scanner did not start in time";
            discard();
            return false;
        }
        return true;
    }

    void discard() noexcept {
        if (channel_ != nullptr) {
            channel_->kill();
            (void)channel_->wait_exit(options_.exit_timeout);
            channel_.reset();
        }
        reader_ = FrameReader();
    }

    IScannerLauncher& launcher_;
    const ScanOptions& options_;
    ScanReport& report_;
    const std::atomic<bool>* cancel_;
    std::unique_ptr<IScannerChannel> channel_;
    FrameReader reader_;
    std::uint32_t seq_ = 0;
    std::array<std::byte, 4096> buffer_{};
};

ModuleReport make_report(const std::string& path, Outcome outcome, const CacheEntry* entry) {
    ModuleReport report;
    report.path = path;
    report.outcome = outcome;
    if (entry != nullptr) {
        report.state = entry->state;
        report.detail = entry->detail;
        report.plugins = entry->plugins.size();
    }
    return report;
}

} // namespace

const char* outcome_name(Outcome outcome) noexcept {
    switch (outcome) {
    case Outcome::Cached:
        return "cached";
    case Outcome::Scanned:
        return "scanned";
    case Outcome::SkippedFailed:
        return "skipped-failed";
    case Outcome::Interrupted:
        return "interrupted";
    case Outcome::Unreadable:
        return "unreadable";
    case Outcome::Cancelled:
        return "cancelled";
    case Outcome::LaunchFailed:
        return "launch-failed";
    }
    return "unknown";
}

const ModuleReport* ScanReport::find(const std::string& path) const {
    for (const ModuleReport& module : modules) {
        if (module.path == path) {
            return &module;
        }
    }
    return nullptr;
}

namespace {

/// What a listing saw: the roots it could open, and the folders (or entries) under them that it
/// could not read completely. Only a module under a listed root and outside every unread folder
/// can be shown to be gone: a missing root (for example an unplugged drive), a folder that cannot
/// be opened (for example one whose permissions deny listing) or a folder that fails part-way
/// says nothing about which modules in it are gone.
struct Listing {
    std::vector<std::filesystem::path> roots;
    std::vector<std::filesystem::path> unread;

    [[nodiscard]] bool vouches_for(const std::filesystem::path& file) const {
        return is_under(file, roots) && !is_under(file, unread);
    }
};

/// list_modules(), and also what the listing could vouch for. Walks each folder with its own
/// directory_iterator so that a folder that cannot be read is recorded and its siblings are
/// still listed. Directory links and junctions are not followed.
std::vector<std::filesystem::path> list_modules_into(std::span<const std::filesystem::path> roots,
                                                     const ScanOptions& options, bool& truncated,
                                                     Listing* listing) {
    std::set<std::filesystem::path> found;
    bool cut = false;
    const auto unread = [&](const std::filesystem::path& path) {
        if (listing != nullptr) {
            listing->unread.push_back(path);
        }
    };
    for (const std::filesystem::path& root : roots) {
        std::error_code ec;
        if (!std::filesystem::is_directory(root, ec)) {
            continue;
        }
        // Folders still to list, with the depth of their entries (0 for the root's own).
        std::vector<std::pair<std::filesystem::path, std::uint32_t>> pending{{root, 0}};
        bool root_opened = false;
        while (!pending.empty() && !cut) {
            const auto [folder, depth] = pending.back();
            pending.pop_back();
            std::error_code open_ec;
            std::filesystem::directory_iterator it(folder, open_ec);
            if (open_ec) {
                unread(folder);
                continue;
            }
            if (folder == root) {
                root_opened = true;
            }
            const std::filesystem::directory_iterator end;
            std::error_code step_ec;
            for (; !step_ec && it != end; it.increment(step_ec)) {
                const std::filesystem::directory_entry& entry = *it;
                std::error_code type_ec;
                const std::filesystem::file_status own = entry.symlink_status(type_ec);
                if (type_ec) {
                    unread(entry.path());
                    continue;
                }
                if (std::filesystem::is_directory(own)) {
                    if (depth < options.max_depth) {
                        pending.emplace_back(entry.path(), depth + 1);
                    }
                    continue;
                }
                if (!has_extension(entry.path(), options.extension)) {
                    continue;
                }
                const bool regular = entry.is_regular_file(type_ec);
                if (type_ec) {
                    unread(entry.path());
                    continue;
                }
                if (!regular) {
                    continue;
                }
                if (found.size() >= options.max_modules) {
                    cut = true;
                    break;
                }
                found.insert(entry.path().lexically_normal());
            }
            if (step_ec) {
                unread(folder);
            }
        }
        if (cut) {
            break;
        }
        if (root_opened && listing != nullptr) {
            listing->roots.push_back(root);
        }
    }
    truncated = cut;
    return {found.begin(), found.end()};
}

} // namespace

std::vector<std::filesystem::path> list_modules(std::span<const std::filesystem::path> roots,
                                                const ScanOptions& options, bool* truncated) {
    bool cut = false;
    std::vector<std::filesystem::path> found = list_modules_into(roots, options, cut, nullptr);
    if (truncated != nullptr) {
        *truncated = cut;
    }
    return found;
}

ScanReport run_scan(std::span<const std::filesystem::path> roots, ScanCache& cache, IScannerLauncher& launcher,
                    const ScanOptions& options, const std::atomic<bool>* cancel, ScanProgress* progress) {
    const auto start = Clock::now();
    ScanReport report;
    Listing listing;
    const std::vector<std::filesystem::path> modules = list_modules_into(roots, options, report.truncated, &listing);
    if (progress != nullptr) {
        progress->total.store(static_cast<std::uint32_t>(modules.size()), std::memory_order_relaxed);
        progress->done.store(0, std::memory_order_relaxed);
    }

    // Drop entries for files that are gone from the scanned roots. When the listing was cut
    // short nothing is dropped, and nothing under a root or folder that could not be listed
    // completely (a missing root, for example an unplugged drive, or a folder that could not be
    // opened or failed part-way), because absence there proves nothing.
    std::set<std::string> present;
    for (const std::filesystem::path& module : modules) {
        present.insert(path_to_utf8(module));
    }
    if (!report.truncated) {
        std::vector<std::string> gone;
        for (const auto& [path, entry] : cache.entries()) {
            if (!present.contains(path) && listing.vouches_for(path_from_utf8(path))) {
                gone.push_back(path);
            }
        }
        for (const std::string& path : gone) {
            cache.erase(path);
            report.removed.push_back(path);
        }
    }

    const auto persist = [&] {
        if (options.persist) {
            options.persist(cache);
        }
    };
    const auto finish_module = [&] {
        if (progress != nullptr) {
            progress->done.fetch_add(1, std::memory_order_relaxed);
        }
    };

    Session session(launcher, options, report, cancel);
    bool launch_failed = false;
    for (const std::filesystem::path& module : modules) {
        const std::string key = path_to_utf8(module);
        if (cancelled(cancel) || launch_failed) {
            report.cancelled = report.cancelled || cancelled(cancel);
            report.modules.push_back(
                make_report(key, launch_failed ? Outcome::LaunchFailed : Outcome::Cancelled, cache.find(key)));
            finish_module();
            continue;
        }
        const std::optional<FileStat> stat = stat_file(module);
        CacheEntry* entry = cache.find(key);
        if (!stat) {
            report.modules.push_back(make_report(key, Outcome::Unreadable, entry));
            finish_module();
            continue;
        }

        if (entry != nullptr && entry->state == EntryState::InProgress) {
            // An earlier scan was stopped (the application ended) while it probed this module.
            entry->state = EntryState::Crashed;
            entry->detail = "an earlier scan stopped while loading this module";
            // Blame only the file that was being probed: a module replaced since then is new and
            // is probed below like any changed module.
            const bool unchanged = entry->fingerprint.size == stat->size && entry->fingerprint.mtime == stat->mtime;
            if (unchanged && !options.retry_failed) {
                report.modules.push_back(make_report(key, Outcome::Interrupted, entry));
                finish_module();
                continue;
            }
        }

        const auto reuse = [&](CacheEntry& cached) {
            const bool skip = is_failure(cached.state);
            report.modules.push_back(make_report(key, skip ? Outcome::SkippedFailed : Outcome::Cached, &cached));
            finish_module();
        };

        if (entry != nullptr && !options.always_hash && entry->fingerprint.size == stat->size &&
            entry->fingerprint.mtime == stat->mtime && (!is_failure(entry->state) || !options.retry_failed)) {
            reuse(*entry);
            continue;
        }

        const std::optional<Fingerprint> fingerprint = fingerprint_file(module);
        ++report.hashed;
        if (!fingerprint) {
            report.modules.push_back(make_report(key, Outcome::Unreadable, entry));
            finish_module();
            continue;
        }
        if (entry != nullptr && entry->fingerprint.size == fingerprint->size &&
            entry->fingerprint.sha256 == fingerprint->sha256 &&
            (!is_failure(entry->state) || !options.retry_failed)) {
            entry->fingerprint.mtime = fingerprint->mtime; // touched but unchanged
            reuse(*entry);
            continue;
        }

        // What the cache knew before this probe; put back if the probe does not happen.
        std::optional<CacheEntry> previous;
        if (entry != nullptr) {
            previous = *entry;
        }
        CacheEntry fresh;
        fresh.path = key;
        fresh.fingerprint = *fingerprint;
        fresh.state = EntryState::InProgress;
        cache.put(fresh);
        persist();

        if (progress != nullptr) {
            progress->probing.store(1, std::memory_order_relaxed);
        }
        Session::Probe outcome = session.probe(key, fresh);
        if (outcome == Session::Probe::Retry) {
            outcome = session.probe(key, fresh);
            if (outcome == Session::Probe::Retry) {
                fresh.state = EntryState::Crashed;
                fresh.detail = "the scanner process ended before it started loading the module";
                outcome = Session::Probe::Done;
            }
        }
        if (progress != nullptr) {
            progress->probing.store(0, std::memory_order_relaxed);
        }

        if (outcome == Session::Probe::Done) {
            cache.put(fresh);
            report.modules.push_back(make_report(key, Outcome::Scanned, cache.find(key)));
        } else {
            // Not probed: replace the InProgress mark with what was known before (a failure
            // record that was being retried, or the entry of an older version of the file, which
            // no longer matches and is probed next time), or with nothing.
            if (previous) {
                cache.put(std::move(*previous));
            } else {
                cache.erase(key);
            }
            if (outcome == Session::Probe::LaunchFailed) {
                launch_failed = true;
            } else {
                report.cancelled = true;
            }
            report.modules.push_back(make_report(
                key, outcome == Session::Probe::LaunchFailed ? Outcome::LaunchFailed : Outcome::Cancelled,
                cache.find(key)));
        }
        finish_module();
    }
    session.quit();
    persist();
    report.elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start);
    return report;
}

AsyncScan::AsyncScan(std::vector<std::filesystem::path> roots, ScanCache cache,
                     std::shared_ptr<IScannerLauncher> launcher, ScanOptions options) {
    result_.cache = std::move(cache);
    thread_ = std::thread([this, roots = std::move(roots), launcher = std::move(launcher),
                           options = std::move(options)]() mutable {
        try {
            result_.report = run_scan(roots, result_.cache, *launcher, options, &cancel_, &progress_);
        } catch (const std::exception& error) {
            result_.report.launch_error = std::string("the scan stopped: ") + error.what();
        }
        finished_.store(true, std::memory_order_release);
    });
}

AsyncScan::~AsyncScan() {
    cancel();
    if (thread_.joinable()) {
        thread_.join();
    }
}

AsyncScan::Result AsyncScan::wait() {
    if (thread_.joinable()) {
        thread_.join();
    }
    return std::move(result_);
}

} // namespace hp::scan
