// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/update/checker.hpp"

#include <charconv>
#include <utility>

namespace hp::update {

std::string_view probe_error_name(ProbeError e) noexcept {
    switch (e) {
    case ProbeError::none: return "none";
    case ProbeError::setup: return "setup";
    case ProbeError::network: return "network";
    case ProbeError::timeout: return "timeout";
    case ProbeError::http_status: return "http_status";
    case ProbeError::redirect_refused: return "redirect_refused";
    case ProbeError::too_many_redirects: return "too_many_redirects";
    case ProbeError::too_large: return "too_large";
    }
    return "unknown";
}

std::string_view outcome_name(Outcome o) noexcept {
    switch (o) {
    case Outcome::not_run: return "not_run";
    case Outcome::newer_available: return "newer_available";
    case Outcome::up_to_date: return "up_to_date";
    case Outcome::failed: return "failed";
    }
    return "unknown";
}

std::string CheckResult::log_line() const {
    std::string line = "update check: ";
    line += outcome_name(outcome);
    if (outcome == Outcome::not_run) {
        line += " (";
        line += decision_name(decision);
        line += ")";
        return line;
    }
    if (latest) {
        line += " latest=";
        line += format_tag(*latest);
    }
    if (probe_error != ProbeError::none) {
        line += " probe=";
        line += probe_error_name(probe_error);
    }
    if (response_error != ResponseError::none) {
        line += " response=";
        line += response_error_name(response_error);
    }
    line += " requests=";
    char buffer[12];
    const auto r = std::to_chars(buffer, buffer + sizeof buffer, requests);
    line.append(buffer, r.ptr);
    if (!save_status.ok()) {
        line += " save=";
        line += project::fs_error_name(save_status.error);
    }
    return line;
}

CheckResult run_check(IUpdateProbe& probe, project::IBundleFileSystem& settings, RunPolicy& policy,
                      const CheckRequest& request) {
    CheckResult result;
    const LoadResult loaded = load_state(settings);
    const bool unreadable = !loaded.status.ok() && !loaded.damaged &&
                            loaded.status.error != project::FsError::not_found;
    if (unreadable && request.trigger == Trigger::automatic && request.enabled) {
        result.decision = Decision::state_unreadable;
        return result;
    }
    result.decision = policy.begin(request.trigger, request.enabled, loaded.state, request.now);
    if (result.decision != Decision::allowed) {
        return result;
    }
    struct FinishGuard {
        RunPolicy& policy;
        ~FinishGuard() { policy.finish(); }
    } guard{policy};

    ProbeResult fetched = probe.fetch_latest_release();
    result.requests = fetched.requests;
    State next = loaded.state;
    next.last_check = request.now;
    if (!fetched.ok()) {
        result.outcome = Outcome::failed;
        result.probe_error = fetched.error;
    } else {
        const ResponseResult parsed = parse_latest_release(fetched.body);
        if (!parsed.ok()) {
            result.outcome = Outcome::failed;
            result.response_error = parsed.error;
        } else {
            result.latest = parsed.version;
            next.reported = parsed.version;
            result.outcome = is_newer(parsed.version, request.current) ? Outcome::newer_available
                                                                       : Outcome::up_to_date;
        }
    }
    result.save_status = save_state(settings, next);
    return result;
}

BackgroundCheck::~BackgroundCheck() {
    wait();
}

bool BackgroundCheck::start(IUpdateProbe& probe, project::IBundleFileSystem& settings, RunPolicy& policy,
                            const CheckRequest& request, std::function<void(const CheckResult&)> done) {
    if (running_.load(std::memory_order_acquire)) {
        return false;
    }
    wait(); // join a finished thread
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this, &probe, &settings, &policy, request, done = std::move(done)] {
        const CheckResult result = run_check(probe, settings, policy, request);
        if (done) {
            done(result);
        }
        running_.store(false, std::memory_order_release);
    });
    return true;
}

void BackgroundCheck::wait() {
    if (thread_.joinable()) {
        thread_.join();
    }
}

} // namespace hp::update
