// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// SEC-001 (a): the Windows UpdateProbe against a loopback HTTP server.
//
// The probe source is compiled into this executable with HP_UPDATE_PROBE_TESTING, which adds a
// way to point it at 127.0.0.1 over plain HTTP; everything else (the agent string, the headers,
// the WinHTTP options, the redirect rules and the limits) is the production code. The server
// records every connection and the raw bytes of every request, so the tests can assert that
// exactly one request with exactly the documented header set is sent, and nothing else.

#include "hp/platform/bundle_fs.hpp"
#include "hp/platform/win/update_probe.hpp"
#include "hp/update/checker.hpp"
#include "hp/update/endpoint.hpp"
#include "hp/update/response.hpp"

#include "update_probe_internal.hpp"

#include "support/temp_dir.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using hp::platform::win::testing::ProbeEndpoint;
using hp::platform::win::testing::make_update_probe_for_endpoint;
using hp::update::ProbeError;

namespace {

struct WinsockScope {
    WinsockScope() {
        WSADATA data{};
        REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    }
    ~WinsockScope() { WSACleanup(); }
    WinsockScope(const WinsockScope&) = delete;
    WinsockScope& operator=(const WinsockScope&) = delete;
    WinsockScope(WinsockScope&&) = delete;
    WinsockScope& operator=(WinsockScope&&) = delete;
};

// Returns the full HTTP response for the n-th request (0-based), or an empty string to keep the
// connection open without answering.
using Responder = std::function<std::string(std::size_t index, const std::string& request)>;

class LoopbackServer {
public:
    explicit LoopbackServer(Responder responder) : responder_(std::move(responder)) {
        listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        REQUIRE(listen_ != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        REQUIRE(bind(listen_, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0);
        REQUIRE(listen(listen_, 8) == 0);
        int len = sizeof addr;
        REQUIRE(getsockname(listen_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
        thread_ = std::thread([this] { serve(); });
    }
    ~LoopbackServer() { stop(); }
    LoopbackServer(const LoopbackServer&) = delete;
    LoopbackServer& operator=(const LoopbackServer&) = delete;
    LoopbackServer(LoopbackServer&&) = delete;
    LoopbackServer& operator=(LoopbackServer&&) = delete;

    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

    /// Waits a moment for late connections, then stops accepting.
    void stop() {
        if (thread_.joinable()) {
            std::this_thread::sleep_for(300ms);
            stop_ = true;
            thread_.join();
        }
        if (listen_ != INVALID_SOCKET) {
            closesocket(listen_);
            listen_ = INVALID_SOCKET;
        }
    }

    [[nodiscard]] std::vector<std::string> requests() {
        const std::lock_guard lock(mutex_);
        return requests_;
    }
    [[nodiscard]] int connections() const noexcept { return connections_.load(); }

private:
    void serve() {
        while (!stop_) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listen_, &set);
            timeval tv{0, 20'000};
            if (select(0, &set, nullptr, nullptr, &tv) <= 0) {
                continue;
            }
            SOCKET client = accept(listen_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                continue;
            }
            ++connections_;
            handle(client);
            closesocket(client);
        }
    }

    void handle(SOCKET client) {
        std::string request;
        const auto give_up = std::chrono::steady_clock::now() + 3s;
        char buffer[2048];
        while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16 * 1024 &&
               std::chrono::steady_clock::now() < give_up && !stop_) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(client, &set);
            timeval tv{0, 20'000};
            if (select(0, &set, nullptr, nullptr, &tv) <= 0) {
                continue;
            }
            const int got = recv(client, buffer, sizeof buffer, 0);
            if (got <= 0) {
                break;
            }
            request.append(buffer, static_cast<std::size_t>(got));
        }
        std::size_t index = 0;
        {
            const std::lock_guard lock(mutex_);
            index = requests_.size();
            requests_.push_back(request);
        }
        const std::string reply = responder_(index, request);
        if (reply.empty()) {
            while (!stop_) {
                std::this_thread::sleep_for(10ms); // never answer
            }
            return;
        }
        std::size_t sent = 0;
        while (sent < reply.size()) {
            const int n = send(client, reply.data() + sent, static_cast<int>(std::min<std::size_t>(reply.size() - sent, 65536)), 0);
            if (n <= 0) {
                break;
            }
            sent += static_cast<std::size_t>(n);
        }
        shutdown(client, SD_SEND);
        // Drain until the client closes, so the reply is not cut by a reset.
        const auto drain_until = std::chrono::steady_clock::now() + 1s;
        while (std::chrono::steady_clock::now() < drain_until) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(client, &set);
            timeval tv{0, 20'000};
            if (select(0, &set, nullptr, nullptr, &tv) > 0 && recv(client, buffer, sizeof buffer, 0) <= 0) {
                break;
            }
        }
    }

    Responder responder_;
    SOCKET listen_ = INVALID_SOCKET;
    std::uint16_t port_ = 0;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<int> connections_{0};
    std::mutex mutex_;
    std::vector<std::string> requests_;
};

std::string http_reply(int status, std::string_view reason, std::string_view body, std::string_view extra = {}) {
    std::string r = "HTTP/1.1 " + std::to_string(status) + " " + std::string(reason) + "\r\n";
    r += "Content-Type: application/json; charset=utf-8\r\n";
    r += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    r += "Connection: close\r\n";
    r += extra;
    r += "\r\n";
    r += body;
    return r;
}

std::string redirect_reply(int status, std::string_view location, std::string_view extra = {}) {
    return http_reply(status, "Moved", "", "Location: " + std::string(location) + "\r\n" + std::string(extra));
}

ProbeEndpoint loopback(std::uint16_t port, std::string path = std::string(hp::update::kLatestReleasePath)) {
    ProbeEndpoint e;
    e.target.secure = false;
    e.target.host = "127.0.0.1";
    e.target.port = port;
    e.target.path = std::move(path);
    e.allowed_hosts = {"127.0.0.1"};
    e.connect_timeout_ms = 2000;
    e.total_timeout_ms = 3000;
    return e;
}

struct ParsedRequest {
    std::string request_line;
    std::vector<std::string> headers; // "Name: value", in the order sent
    std::string rest;                 // bytes after the blank line
};

ParsedRequest parse_request(const std::string& raw) {
    ParsedRequest p;
    const std::size_t end = raw.find("\r\n\r\n");
    REQUIRE(end != std::string::npos);
    std::string head = raw.substr(0, end + 2);
    p.rest = raw.substr(end + 4);
    std::size_t pos = 0;
    bool first = true;
    while (pos < head.size()) {
        const std::size_t lf = head.find("\r\n", pos);
        REQUIRE(lf != std::string::npos);
        const std::string line = head.substr(pos, lf - pos);
        pos = lf + 2;
        if (first) {
            p.request_line = line;
            first = false;
        } else {
            p.headers.push_back(line);
        }
    }
    return p;
}

// The complete header set the probe sends: the Accept header written by the application, the
// agent string given to WinHttpOpen, and the Host and Connection headers that WinHTTP adds.
// Keep-alive is disabled (WINHTTP_DISABLE_KEEP_ALIVE), which WinHTTP expresses as below.
std::vector<std::string> expected_headers(std::uint16_t port) {
    std::vector<std::string> h = {
        "Connection: Close",
        "Accept: application/vnd.github+json",
        "User-Agent: handuPHASE",
        "Host: 127.0.0.1:" + std::to_string(port),
    };
    std::sort(h.begin(), h.end());
    return h;
}

void check_exact_request(const std::string& raw, std::uint16_t port, std::string_view path) {
    const ParsedRequest p = parse_request(raw);
    INFO("raw request:\n" << raw);
    CHECK(p.request_line == "GET " + std::string(path) + " HTTP/1.1");
    std::vector<std::string> sorted = p.headers;
    std::sort(sorted.begin(), sorted.end());
    CHECK(sorted == expected_headers(port));
    CHECK(p.rest.empty());
    // Spelled out, so that a change in the toolkit's defaults is noticed.
    for (const std::string& header : p.headers) {
        const std::string name = header.substr(0, header.find(':'));
        CHECK(name != "Accept-Language");
        CHECK(name != "Accept-Encoding");
        CHECK(name != "Cookie");
        CHECK(name != "Authorization");
        CHECK(name != "Proxy-Authorization");
        CHECK(name != "Referer");
    }
}

} // namespace

TEST_CASE("the probe sends exactly one request with exactly the documented headers", "[update][probe]") {
    WinsockScope winsock;
    const std::string body = R"({"tag_name":"v0.7.1","name":"ignored","draft":false,"prerelease":false})";
    LoopbackServer server([&](std::size_t, const std::string&) { return http_reply(200, "OK", body); });
    auto probe = make_update_probe_for_endpoint(loopback(server.port()));

    const hp::update::ProbeResult result = probe->fetch_latest_release();
    server.stop();
    REQUIRE(result.ok());
    CHECK(result.http_status == 200);
    CHECK(result.requests == 1);
    CHECK(result.body == body);
    const hp::update::ResponseResult parsed = hp::update::parse_latest_release(result.body);
    REQUIRE(parsed.ok());
    CHECK(parsed.version == hp::update::Version{0, 7, 1});

    CHECK(server.connections() == 1);
    const std::vector<std::string> requests = server.requests();
    REQUIRE(requests.size() == 1);
    check_exact_request(requests[0], server.port(), hp::update::kLatestReleasePath);
}

TEST_CASE("redirects within the fixed hosts are followed without cookies or credentials", "[update][probe]") {
    WinsockScope winsock;
    std::uint16_t port = 0;
    LoopbackServer server([&](std::size_t index, const std::string&) {
        if (index == 0) {
            return redirect_reply(301, "http://127.0.0.1:" + std::to_string(port) + "/repositories/7/releases/latest",
                                  "Set-Cookie: session=secret; Path=/\r\nWWW-Authenticate: Negotiate\r\n");
        }
        return http_reply(200, "OK", R"({"tag_name":"v1.0.0"})", "Set-Cookie: other=1\r\n");
    });
    port = server.port();
    auto probe = make_update_probe_for_endpoint(loopback(port));
    const hp::update::ProbeResult result = probe->fetch_latest_release();
    server.stop();
    REQUIRE(result.ok());
    CHECK(result.requests == 2);
    const std::vector<std::string> requests = server.requests();
    REQUIRE(requests.size() == 2);
    check_exact_request(requests[0], port, hp::update::kLatestReleasePath);
    check_exact_request(requests[1], port, "/repositories/7/releases/latest");
}

TEST_CASE("redirects to another host, scheme or a query are refused before any request", "[update][probe]") {
    WinsockScope winsock;
    for (const std::string& location : {std::string("http://localhost:1/x"), std::string("https://127.0.0.1/x"),
                                       std::string("http://evil.example/x"), std::string("/x?y=1"),
                                       std::string("http://user@127.0.0.1/x"), std::string("//127.0.0.1/x")}) {
        INFO(location);
        LoopbackServer server([&](std::size_t, const std::string&) { return redirect_reply(302, location); });
        auto probe = make_update_probe_for_endpoint(loopback(server.port()));
        const hp::update::ProbeResult result = probe->fetch_latest_release();
        server.stop();
        CHECK(result.error == ProbeError::redirect_refused);
        CHECK(result.requests == 1);
        CHECK(server.requests().size() == 1);
        CHECK(server.connections() == 1);
    }
}

TEST_CASE("a redirect loop stops after the redirect limit", "[update][probe]") {
    WinsockScope winsock;
    LoopbackServer server([&](std::size_t, const std::string&) { return redirect_reply(307, "/loop"); });
    auto probe = make_update_probe_for_endpoint(loopback(server.port()));
    const hp::update::ProbeResult result = probe->fetch_latest_release();
    server.stop();
    CHECK(result.error == ProbeError::too_many_redirects);
    CHECK(result.requests == hp::update::kMaxRedirects + 1);
    CHECK(server.requests().size() == hp::update::kMaxRedirects + 1);
}

TEST_CASE("error statuses, oversized bodies and silence end the check", "[update][probe]") {
    WinsockScope winsock;
    SECTION("status 403") {
        LoopbackServer server([&](std::size_t, const std::string&) {
            return http_reply(403, "Forbidden", R"({"message":"rate limited"})");
        });
        auto probe = make_update_probe_for_endpoint(loopback(server.port()));
        const hp::update::ProbeResult result = probe->fetch_latest_release();
        server.stop();
        CHECK(result.error == ProbeError::http_status);
        CHECK(result.http_status == 403);
        CHECK(result.body.empty());
        CHECK(server.requests().size() == 1);
    }
    SECTION("401 with an authentication challenge is not answered") {
        LoopbackServer server([&](std::size_t, const std::string&) {
            return http_reply(401, "Unauthorized", "", "WWW-Authenticate: Negotiate\r\nWWW-Authenticate: NTLM\r\n");
        });
        auto probe = make_update_probe_for_endpoint(loopback(server.port()));
        const hp::update::ProbeResult result = probe->fetch_latest_release();
        server.stop();
        CHECK(result.error == ProbeError::http_status);
        CHECK(result.http_status == 401);
        REQUIRE(server.requests().size() == 1);
        check_exact_request(server.requests()[0], server.port(), hp::update::kLatestReleasePath);
    }
    SECTION("body over the limit") {
        const std::string big(hp::update::kMaxResponseBytes + 1, ' ');
        LoopbackServer server([&](std::size_t, const std::string&) { return http_reply(200, "OK", big); });
        auto probe = make_update_probe_for_endpoint(loopback(server.port()));
        const hp::update::ProbeResult result = probe->fetch_latest_release();
        server.stop();
        CHECK(result.error == ProbeError::too_large);
        CHECK(result.body.empty());
    }
    SECTION("a server that never answers hits the overall time limit") {
        LoopbackServer server([&](std::size_t, const std::string&) { return std::string(); });
        ProbeEndpoint e = loopback(server.port());
        e.total_timeout_ms = 1000;
        auto probe = make_update_probe_for_endpoint(e);
        const auto start = std::chrono::steady_clock::now();
        const hp::update::ProbeResult result = probe->fetch_latest_release();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        server.stop();
        CHECK(result.error == ProbeError::timeout);
        CHECK(elapsed < 5s);
        CHECK(server.requests().size() == 1);
    }
    SECTION("nothing listening") {
        std::uint16_t closed_port = 0;
        {
            LoopbackServer server([&](std::size_t, const std::string&) { return std::string(); });
            closed_port = server.port();
        }
        auto probe = make_update_probe_for_endpoint(loopback(closed_port));
        const hp::update::ProbeResult result = probe->fetch_latest_release();
        // Windows retries a refused loopback connection for a while, so either outcome is fine.
        CHECK((result.error == ProbeError::network || result.error == ProbeError::timeout));
    }
}

TEST_CASE("a full check through the probe stores the state in a real settings folder", "[update][probe]") {
    WinsockScope winsock;
    LoopbackServer server([&](std::size_t, const std::string&) {
        return http_reply(200, "OK", R"({"tag_name":"v0.3.0"})");
    });
    auto probe = make_update_probe_for_endpoint(loopback(server.port()));
    hp::test::TempDir dir("update-state");
    hp::project::FsStatus status;
    auto settings = hp::platform::open_bundle_folder(dir.path(), {}, status);
    REQUIRE(settings);

    hp::update::RunPolicy policy;
    hp::update::CheckRequest request;
    request.trigger = hp::update::Trigger::automatic;
    request.enabled = true;
    request.current = hp::update::Version{0, 2, 0};
    request.now = 1'767'052'800;
    hp::update::BackgroundCheck check;
    hp::update::CheckResult seen;
    REQUIRE(check.start(*probe, *settings, policy, request, [&](const hp::update::CheckResult& r) { seen = r; }));
    check.wait();
    server.stop();
    CHECK(seen.outcome == hp::update::Outcome::newer_available);
    CHECK(seen.save_status.ok());
    CHECK(server.requests().size() == 1);
    const hp::update::LoadResult stored = hp::update::load_state(*settings);
    CHECK(stored.state.last_check == request.now);
    CHECK(stored.state.reported == hp::update::Version{0, 3, 0});

    // The same run does not check again, even when asked automatically after a day.
    request.now += 2 * hp::update::kMinimumInterval;
    const hp::update::CheckResult again = hp::update::run_check(*probe, *settings, policy, request);
    CHECK(again.decision == hp::update::Decision::already_this_run);
}

TEST_CASE("the production probe can be created without any network access", "[update][probe]") {
    // Creating the probe opens nothing; only fetch_latest_release() sends the request, and no test
    // calls it on the production endpoint.
    auto probe = hp::platform::win::make_update_probe();
    CHECK(probe != nullptr);
}
