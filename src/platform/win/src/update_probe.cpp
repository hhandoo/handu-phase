// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Windows UpdateProbe on WinHTTP; see hp/platform/win/update_probe.hpp for the rules it follows.

#include "hp/platform/win/update_probe.hpp"

#include "update_probe_internal.hpp"

#include "hp/update/endpoint.hpp"
#include "hp/update/response.hpp"

#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

namespace hp::platform::win {

namespace {

using update::ProbeError;
using update::ProbeResult;
using Clock = std::chrono::steady_clock;

struct Config {
    update::Target target;
    std::vector<std::string> allowed_hosts;
    std::uint32_t connect_timeout_ms = update::kConnectTimeoutMs;
    std::uint32_t total_timeout_ms = update::kTotalTimeoutMs;
};

class Handle {
public:
    explicit Handle(HINTERNET h = nullptr) noexcept : h_(h) {}
    ~Handle() {
        if (h_ != nullptr) {
            WinHttpCloseHandle(h_);
        }
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&&) = delete;
    Handle& operator=(Handle&&) = delete;

    [[nodiscard]] HINTERNET get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != nullptr; }

private:
    HINTERNET h_;
};

// The endpoint values are ASCII (checked by resolve_redirect for redirect targets).
std::wstring widen_ascii(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (const char c : s) {
        out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    }
    return out;
}

ProbeError classify(DWORD error) noexcept {
    return error == ERROR_WINHTTP_TIMEOUT ? ProbeError::timeout : ProbeError::network;
}

ProbeResult failure(ProbeResult r, ProbeError e, DWORD native = 0) {
    r.error = e;
    r.native = static_cast<std::uint32_t>(native);
    r.body.clear();
    return r;
}

bool set_dword(HINTERNET h, DWORD option, DWORD value) noexcept {
    return WinHttpSetOption(h, option, &value, sizeof value) != FALSE;
}

// Milliseconds left until `deadline`, at least 1 while time is left, 0 once it has passed.
DWORD remaining_ms(Clock::time_point deadline) noexcept {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    if (left <= 0) {
        return 0;
    }
    return left > 0x7FFFFFFF ? DWORD{0x7FFFFFFF} : static_cast<DWORD>(left);
}

// Reads the Location header through the size-checked two-call pattern; refuses anything that is
// not short printable ASCII.
bool query_location(HINTERNET request, std::string& out) {
    DWORD bytes = 0;
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER,
                            &bytes, WINHTTP_NO_HEADER_INDEX) != FALSE ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return false;
    }
    constexpr DWORD kMaxBytes = 4096;
    if (bytes == 0 || bytes > kMaxBytes || bytes % sizeof(wchar_t) != 0) {
        return false;
    }
    std::wstring wide(bytes / sizeof(wchar_t), L'\0');
    DWORD got = bytes;
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, wide.data(), &got,
                            WINHTTP_NO_HEADER_INDEX) == FALSE ||
        got > bytes) {
        return false;
    }
    wide.resize(got / sizeof(wchar_t));
    out.clear();
    out.reserve(wide.size());
    for (const wchar_t c : wide) {
        if (c < 0x21 || c > 0x7E) {
            return false;
        }
        out.push_back(static_cast<char>(c));
    }
    return true;
}

class WinHttpUpdateProbe final : public update::IUpdateProbe {
public:
    explicit WinHttpUpdateProbe(Config config) : config_(std::move(config)) {}

    ProbeResult fetch_latest_release() override {
        ProbeResult result;
        const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(config_.total_timeout_ms);
        const std::wstring agent = widen_ascii(update::kUserAgent);
        Handle session(WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session) {
            return failure(std::move(result), ProbeError::setup, GetLastError());
        }
        const int connect_ms = static_cast<int>(config_.connect_timeout_ms);
        const int total_ms = static_cast<int>(config_.total_timeout_ms);
        if (WinHttpSetTimeouts(session.get(), connect_ms, connect_ms, total_ms, total_ms) == FALSE) {
            return failure(std::move(result), ProbeError::setup, GetLastError());
        }
        if (config_.target.secure) {
            if (!set_dword(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS,
                           WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3) &&
                !set_dword(session.get(), WINHTTP_OPTION_SECURE_PROTOCOLS, WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2)) {
                return failure(std::move(result), ProbeError::setup, GetLastError());
            }
        }

        std::vector<std::string_view> allowed;
        allowed.reserve(config_.allowed_hosts.size());
        for (const std::string& h : config_.allowed_hosts) {
            allowed.emplace_back(h);
        }

        update::Target target = config_.target;
        for (unsigned attempt = 0;; ++attempt) {
            if (attempt > update::kMaxRedirects) {
                return failure(std::move(result), ProbeError::too_many_redirects);
            }
            if (remaining_ms(deadline) == 0) {
                return failure(std::move(result), ProbeError::timeout);
            }
            std::string location;
            const Step step = request_once(session.get(), target, deadline, result, location);
            if (step == Step::done || step == Step::failed) {
                return result;
            }
            const std::optional<update::Target> next = update::resolve_redirect(location, target, allowed);
            if (!next) {
                return failure(std::move(result), ProbeError::redirect_refused);
            }
            target = *next;
        }
    }

private:
    enum class Step : std::uint8_t { done, failed, redirect };

    Step fail_step(ProbeResult& result, ProbeError e, DWORD native = 0) {
        result = failure(std::move(result), e, native);
        return Step::failed;
    }

    Step request_once(HINTERNET session, const update::Target& target, Clock::time_point deadline,
                      ProbeResult& result, std::string& location) {
        const std::wstring host = widen_ascii(target.host);
        const std::wstring path = widen_ascii(target.path);
        const std::wstring method = widen_ascii(update::kMethod);
        const std::wstring accept = L"Accept: " + widen_ascii(update::kAccept);

        Handle connection(WinHttpConnect(session, host.c_str(), target.port, 0));
        if (!connection) {
            return fail_step(result, ProbeError::network, GetLastError());
        }
        Handle request(WinHttpOpenRequest(connection.get(), method.c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES,
                                          target.secure ? WINHTTP_FLAG_SECURE : 0));
        if (!request) {
            return fail_step(result, ProbeError::setup, GetLastError());
        }
        const DWORD features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION |
                               WINHTTP_DISABLE_KEEP_ALIVE;
        if (!set_dword(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, features) ||
            !set_dword(request.get(), WINHTTP_OPTION_AUTOLOGON_POLICY, WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH)) {
            return fail_step(result, ProbeError::setup, GetLastError());
        }
        if (target.secure &&
            WinHttpSetOption(request.get(), WINHTTP_OPTION_CLIENT_CERT_CONTEXT, WINHTTP_NO_CLIENT_CERT_CONTEXT, 0) ==
                FALSE) {
            return fail_step(result, ProbeError::setup, GetLastError());
        }
        if (WinHttpAddRequestHeaders(request.get(), accept.c_str(), static_cast<DWORD>(accept.size()),
                                     WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE) == FALSE) {
            return fail_step(result, ProbeError::setup, GetLastError());
        }
        // The overall limit bounds the send and the wait for the response as well.
        const DWORD left = remaining_ms(deadline);
        if (left == 0) {
            return fail_step(result, ProbeError::timeout);
        }
        if (!set_dword(request.get(), WINHTTP_OPTION_SEND_TIMEOUT, left) ||
            !set_dword(request.get(), WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, left) ||
            !set_dword(request.get(), WINHTTP_OPTION_RECEIVE_TIMEOUT, left)) {
            return fail_step(result, ProbeError::setup, GetLastError());
        }

        ++result.requests;
        if (WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ==
                FALSE ||
            WinHttpReceiveResponse(request.get(), nullptr) == FALSE) {
            const DWORD error = GetLastError();
            return fail_step(result, remaining_ms(deadline) == 0 ? ProbeError::timeout : classify(error), error);
        }

        DWORD status = 0;
        DWORD status_size = sizeof status;
        if (WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX) == FALSE) {
            return fail_step(result, ProbeError::network, GetLastError());
        }
        result.http_status = status <= 0xFFFF ? static_cast<std::uint16_t>(status) : std::uint16_t{0};
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            if (!query_location(request.get(), location)) {
                return fail_step(result, ProbeError::redirect_refused);
            }
            return Step::redirect;
        }
        if (status != 200) {
            return fail_step(result, ProbeError::http_status);
        }

        std::string body;
        std::vector<char> chunk(16 * 1024);
        while (true) {
            const DWORD read_left = remaining_ms(deadline);
            if (read_left == 0) {
                return fail_step(result, ProbeError::timeout);
            }
            if (!set_dword(request.get(), WINHTTP_OPTION_RECEIVE_TIMEOUT, read_left)) {
                return fail_step(result, ProbeError::setup, GetLastError());
            }
            DWORD available = 0;
            if (WinHttpQueryDataAvailable(request.get(), &available) == FALSE) {
                const DWORD error = GetLastError();
                return fail_step(result, remaining_ms(deadline) == 0 ? ProbeError::timeout : classify(error), error);
            }
            if (available == 0) {
                break;
            }
            if (available > update::kMaxResponseBytes - body.size()) {
                return fail_step(result, ProbeError::too_large);
            }
            DWORD want = available < chunk.size() ? available : static_cast<DWORD>(chunk.size());
            DWORD got = 0;
            if (WinHttpReadData(request.get(), chunk.data(), want, &got) == FALSE) {
                const DWORD error = GetLastError();
                return fail_step(result, remaining_ms(deadline) == 0 ? ProbeError::timeout : classify(error), error);
            }
            if (got == 0) {
                break;
            }
            if (got > want) {
                return fail_step(result, ProbeError::network);
            }
            body.append(chunk.data(), got);
        }
        result.body = std::move(body);
        result.error = ProbeError::none;
        return Step::done;
    }

    Config config_;
};

} // namespace

std::unique_ptr<update::IUpdateProbe> make_update_probe() {
    Config config;
    config.target = update::make_production_target();
    for (const std::string_view h : update::kAllowedHosts) {
        config.allowed_hosts.emplace_back(h);
    }
    return std::make_unique<WinHttpUpdateProbe>(std::move(config));
}

#if defined(HP_UPDATE_PROBE_TESTING)
namespace testing {

std::unique_ptr<update::IUpdateProbe> make_update_probe_for_endpoint(const ProbeEndpoint& endpoint) {
    Config config;
    config.target = endpoint.target;
    config.allowed_hosts = endpoint.allowed_hosts;
    config.connect_timeout_ms = endpoint.connect_timeout_ms;
    config.total_timeout_ms = endpoint.total_timeout_ms;
    return std::make_unique<WinHttpUpdateProbe>(std::move(config));
}

} // namespace testing
#endif

} // namespace hp::platform::win
