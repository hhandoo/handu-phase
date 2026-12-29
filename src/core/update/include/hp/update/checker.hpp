// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The update check itself (ADR 0012): policy, one request through an IUpdateProbe, the strict
// response decoder and the state update, plus a helper that runs it on a background thread.
//
// The probe is the only part that touches the network; platform layers implement it (Windows:
// hp::platform::win::make_update_probe(), WinHTTP). Only the application's UI process may create
// a probe: the scanner, the plugin host and the renderer never link one.

#pragma once

#include "hp/project/file_system.hpp"
#include "hp/update/policy.hpp"
#include "hp/update/response.hpp"
#include "hp/update/state.hpp"
#include "hp/update/version.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace hp::update {

enum class ProbeError : std::uint8_t {
    none = 0,
    setup,              ///< the HTTP stack could not be initialised
    network,            ///< name resolution, connection, TLS or transfer failed
    timeout,            ///< the connection or overall time limit was reached
    http_status,        ///< a status other than 200 or a followed redirect
    redirect_refused,   ///< a redirect to another host, scheme or an unacceptable path
    too_many_redirects, ///< more than kMaxRedirects redirects
    too_large,          ///< the body is longer than kMaxResponseBytes
};

[[nodiscard]] std::string_view probe_error_name(ProbeError e) noexcept;

struct ProbeResult {
    ProbeError error = ProbeError::none;
    std::uint32_t native = 0;      ///< operating-system error code, if any
    std::uint16_t http_status = 0; ///< last status received, if any
    unsigned requests = 0;         ///< requests sent (1 + redirects followed)
    std::string body;              ///< at most kMaxResponseBytes; valid when error == none

    [[nodiscard]] bool ok() const noexcept { return error == ProbeError::none; }
};

/// Sends the one fixed request of endpoint.hpp and returns the body. Blocking, bounded by the
/// connection and overall time limits. Called on a background thread only.
class IUpdateProbe {
public:
    virtual ~IUpdateProbe() = default;
    IUpdateProbe() = default;
    IUpdateProbe(const IUpdateProbe&) = delete;
    IUpdateProbe& operator=(const IUpdateProbe&) = delete;
    IUpdateProbe(IUpdateProbe&&) = delete;
    IUpdateProbe& operator=(IUpdateProbe&&) = delete;

    [[nodiscard]] virtual ProbeResult fetch_latest_release() = 0;
};

enum class Outcome : std::uint8_t {
    not_run = 0,     ///< the policy did not allow a request (see decision)
    newer_available, ///< `latest` is newer than the running version
    up_to_date,      ///< `latest` is not newer
    failed,          ///< the request or the response failed (silent apart from a log line)
};

[[nodiscard]] std::string_view outcome_name(Outcome o) noexcept;

struct CheckResult {
    Outcome outcome = Outcome::not_run;
    Decision decision = Decision::allowed;
    ProbeError probe_error = ProbeError::none;
    ResponseError response_error = ResponseError::none;
    project::FsStatus save_status;
    std::optional<Version> latest;
    unsigned requests = 0;

    /// One line for the local log. Contains no text from the response.
    [[nodiscard]] std::string log_line() const;
};

struct CheckRequest {
    Trigger trigger = Trigger::automatic;
    bool enabled = false;              ///< the user's setting; off by default
    Version current;                   ///< the running version
    std::int64_t now = 0;              ///< seconds since 1970-01-01 UTC
};

/// Runs one check: asks `policy`, loads the state from `settings`, sends at most one request
/// through `probe` (following at most kMaxRedirects redirects), decodes the answer and stores
/// the new state (the time of this attempt, and the reported version if the answer was valid).
/// A failed attempt is stored as well, so that failures do not cause extra requests.
/// If the state file exists but cannot be read (any error other than not_found, or a damaged
/// file), an automatic check is not run (Decision::state_unreadable): the once-a-day limit
/// cannot be checked, and the save would most likely fail too, so every start would otherwise
/// send a request. A manual check still runs.
[[nodiscard]] CheckResult run_check(IUpdateProbe& probe, project::IBundleFileSystem& settings,
                                    RunPolicy& policy, const CheckRequest& request);

/// Runs run_check() on its own thread. The referenced objects must outlive this object; the
/// destructor waits for the thread, which the probe's time limits bound.
class BackgroundCheck {
public:
    BackgroundCheck() = default;
    ~BackgroundCheck();
    BackgroundCheck(const BackgroundCheck&) = delete;
    BackgroundCheck& operator=(const BackgroundCheck&) = delete;
    BackgroundCheck(BackgroundCheck&&) = delete;
    BackgroundCheck& operator=(BackgroundCheck&&) = delete;

    /// Starts a check unless one is still running. `done` is called on the background thread.
    bool start(IUpdateProbe& probe, project::IBundleFileSystem& settings, RunPolicy& policy,
               const CheckRequest& request, std::function<void(const CheckResult&)> done);
    [[nodiscard]] bool running() const noexcept { return running_.load(std::memory_order_acquire); }
    /// Waits for a started check to finish.
    void wait();

private:
    std::thread thread_;
    std::atomic<bool> running_{false};
};

} // namespace hp::update
