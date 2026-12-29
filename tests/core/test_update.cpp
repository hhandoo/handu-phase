// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp::update: release tags, the strict latest-release decoder, redirect resolution,
// the once-per-start and once-a-day policy, the local state and its atomic persistence, and the
// check as a whole with a scripted probe.

#include "hp/test/memory_fs.hpp"
#include "hp/update/checker.hpp"
#include "hp/update/endpoint.hpp"
#include "hp/update/policy.hpp"
#include "hp/update/response.hpp"
#include "hp/update/state.hpp"
#include "hp/update/version.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace hp::update;

namespace {

constexpr std::int64_t kDay = kMinimumInterval;
constexpr std::int64_t kNow = 1'767'052'800; // 2025-12-30T00:00:00Z

std::string release_json(std::string_view tag_member) {
    return std::string(R"({"url":"https://api.github.com/x","id":1,"assets":[{"id":2,"name":"a.zip","size":10}],)") +
           std::string(tag_member) + R"(,"draft":false,"prerelease":false,"body":"Notes \u00e9 \ud83c\udfb5"})";
}

class ScriptedProbe final : public IUpdateProbe {
public:
    ProbeResult next;
    std::atomic<int> calls{0};

    ProbeResult fetch_latest_release() override {
        ++calls;
        return next;
    }
};

ProbeResult body_result(std::string body) {
    ProbeResult r;
    r.requests = 1;
    r.http_status = 200;
    r.body = std::move(body);
    return r;
}

} // namespace

// ---- versions ---------------------------------------------------------------------------------

TEST_CASE("update: release tags are parsed strictly", "[update][version]") {
    CHECK(parse_tag("v0.0.0") == Version{0, 0, 0});
    CHECK(parse_tag("v1.2.3") == Version{1, 2, 3});
    CHECK(parse_tag("v999999999.0.10") == Version{999999999, 0, 10});
    for (const std::string_view bad : {"", "v", "1.2.3", "V1.2.3", "v1.2", "v1.2.3.4", "v01.2.3", "v1.02.3", "v1.2.03",
                                       "v1.2.3-rc1", "v1.2.3+build", " v1.2.3", "v1.2.3 ", "v1.2.3\n", "v-1.2.3",
                                       "v+1.2.3", "v1..3", "v1.2.", "v.1.2", "v1000000000.0.0",
                                       "v\xef\xbc\x91.2.3", "vv1.2.3"}) {
        INFO(std::string(bad));
        CHECK_FALSE(parse_tag(bad).has_value());
    }
    CHECK_FALSE(parse_tag(std::string_view("v1.2.3\0", 7)).has_value());
    CHECK_FALSE(parse_tag("v1.2." + std::string(40, '1')).has_value());
}

TEST_CASE("update: versions compare numerically and format back to the same tag", "[update][version]") {
    CHECK(is_newer(Version{0, 10, 0}, Version{0, 9, 9}));
    CHECK(is_newer(Version{1, 0, 0}, Version{0, 999, 999}));
    CHECK(is_newer(Version{0, 0, 2}, Version{0, 0, 1}));
    CHECK_FALSE(is_newer(Version{0, 1, 0}, Version{0, 1, 0}));
    CHECK_FALSE(is_newer(Version{0, 1, 0}, Version{0, 2, 0}));
    for (const Version v : {Version{0, 0, 0}, Version{1, 2, 3}, Version{999999999, 999999999, 999999999}}) {
        CHECK(parse_tag(format_tag(v)) == v);
        CHECK(parse_version(format_version(v)) == v);
    }
    CHECK(format_tag(Version{0, 1, 0}) == "v0.1.0");
    CHECK(parse_version(format_version(current_version())) == current_version());
}

// ---- response decoder -------------------------------------------------------------------------

TEST_CASE("update: a valid latest-release response yields its tag", "[update][response]") {
    const ResponseResult r = parse_latest_release(release_json(R"("tag_name":"v0.4.2")"));
    REQUIRE(r.ok());
    CHECK(r.version == Version{0, 4, 2});
    // Escapes in the key and the value decode before the comparison.
    const ResponseResult escaped = parse_latest_release(R"({"tag\u005fname":"\u0076\u0031.0.0"})");
    REQUIRE(escaped.ok());
    CHECK(escaped.version == Version{1, 0, 0});
    // White space around every token, nested tag_name members are ignored.
    const ResponseResult spaced =
        parse_latest_release(" \r\n\t{ \"a\" : { \"tag_name\" : \"v9.9.9\" } , \"tag_name\" : \"v0.0.1\" } \n");
    REQUIRE(spaced.ok());
    CHECK(spaced.version == Version{0, 0, 1});
}

TEST_CASE("update: the response decoder reports each kind of problem", "[update][response]") {
    struct Case {
        std::string body;
        ResponseError error;
    };
    const std::vector<Case> cases = {
        {"", ResponseError::syntax},
        {"   ", ResponseError::syntax},
        {"\xef\xbb\xbf{\"tag_name\":\"v1.0.0\"}", ResponseError::syntax}, // byte-order mark
        {R"(["tag_name","v1.0.0"])", ResponseError::not_object},
        {R"("v1.0.0")", ResponseError::not_object},
        {R"(null)", ResponseError::not_object},
        {R"({})", ResponseError::missing_tag},
        {R"({"name":"v1.0.0"})", ResponseError::missing_tag},
        {R"({"Tag_name":"v1.0.0"})", ResponseError::missing_tag},
        {R"({"tag_name":"v1.0.0","tag_name":"v2.0.0"})", ResponseError::duplicate_tag},
        {R"({"tag_name":"v1.0.0","tag\u005fname":"v1.0.0"})", ResponseError::duplicate_tag},
        {R"({"tag_name":100})", ResponseError::tag_not_string},
        {R"({"tag_name":null})", ResponseError::tag_not_string},
        {R"({"tag_name":["v1.0.0"]})", ResponseError::tag_not_string},
        {R"({"tag_name":"1.0.0"})", ResponseError::invalid_tag},
        {R"({"tag_name":"v1.0.0-beta"})", ResponseError::invalid_tag},
        {R"({"tag_name":"v1.0.0\n"})", ResponseError::invalid_tag},
        {R"({"tag_name":"v1.0.0\u0000"})", ResponseError::invalid_tag},
        {"{\"tag_name\":\"v1." + std::string(100, '1') + ".0\"}", ResponseError::invalid_tag},
        {R"({"tag_name":"v1.0.0","prerelease":true})", ResponseError::not_a_release},
        {R"({"draft":true,"tag_name":"v1.0.0"})", ResponseError::not_a_release},
        {R"({"tag_name":"v1.0.0",})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0"} x)", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0"}{})", ResponseError::syntax},
        {R"({'tag_name':"v1.0.0"})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0" /* c */})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","n":01})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","n":1.})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","n":.5})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","n":-})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","n":1e})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","n":NaN})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","b":tru})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","s":"\x"})", ResponseError::syntax},
        {R"({"tag_name":"v1.0.0","s":"\u12G4"})", ResponseError::syntax},
        {"{\"tag_name\":\"v1.0.0\",\"s\":\"a\tb\"}", ResponseError::syntax}, // raw control character
        {R"({"tag_name":"v1.0.0","s":"\ud800"})", ResponseError::encoding},
        {R"({"tag_name":"v1.0.0","s":"\udc00"})", ResponseError::encoding},
        {R"({"tag_name":"v1.0.0","s":"\ud800\u0041"})", ResponseError::encoding},
        {"{\"tag_name\":\"v1.0.0\",\"s\":\"\xc0\xaf\"}", ResponseError::encoding},     // overlong
        {"{\"tag_name\":\"v1.0.0\",\"s\":\"\xed\xa0\x80\"}", ResponseError::encoding}, // surrogate
        {"{\"tag_name\":\"v1.0.0\",\"s\":\"\xf4\x90\x80\x80\"}", ResponseError::encoding}, // > U+10FFFF
        {"{\"tag_name\":\"v1.0.0\",\"s\":\"\xe2\x82\"}", ResponseError::encoding},     // truncated
        {"{\"tag_name\":\"v1.0.0\",\"s\":\"\x80\"}", ResponseError::encoding},
        {"{\"tag_name\":\"v1.0.0\",\"s\xff\":1}", ResponseError::encoding},
        {"{\"tag_name\":\"v1.0.0\"}\xff", ResponseError::syntax},
        {"{\"tag_name\":\"v1.0.0\",\"unterminated", ResponseError::syntax},
    };
    for (const Case& c : cases) {
        INFO(c.body);
        const ResponseResult r = parse_latest_release(c.body);
        CHECK(r.error == c.error);
        CHECK(r.offset <= c.body.size());
    }
}

TEST_CASE("update: the response decoder enforces its size and depth limits", "[update][response]") {
    std::string nested = R"({"tag_name":"v1.0.0","x":)";
    // The top-level object is depth 1; kMaxResponseDepth - 1 more levels are accepted.
    for (std::size_t i = 1; i < kMaxResponseDepth; ++i) {
        nested += "[";
    }
    std::string ok = nested;
    for (std::size_t i = 1; i < kMaxResponseDepth; ++i) {
        ok += "]";
    }
    ok += "}";
    CHECK(parse_latest_release(ok).ok());
    std::string deep = nested + "[";
    for (std::size_t i = 0; i < kMaxResponseDepth; ++i) {
        deep += "]";
    }
    deep += "}";
    CHECK(parse_latest_release(deep).error == ResponseError::too_deep);
    // A very deep input stops at the limit instead of exhausting the stack.
    CHECK(parse_latest_release(std::string(100'000, '[')).error == ResponseError::too_deep);

    std::string big = R"({"tag_name":"v1.0.0","pad":")";
    big += std::string(kMaxResponseBytes - big.size() - 2, 'a');
    big += "\"}";
    REQUIRE(big.size() == kMaxResponseBytes);
    CHECK(parse_latest_release(big).ok());
    big.insert(big.size() - 2, "a");
    CHECK(parse_latest_release(big).error == ResponseError::too_large);
}

// ---- endpoint and redirects -------------------------------------------------------------------

TEST_CASE("update: the endpoint constants describe one fixed HTTPS request", "[update][endpoint]") {
    const Target t = make_production_target();
    CHECK(t.secure);
    CHECK(t.host == "api.github.com");
    CHECK(t.port == 443);
    CHECK(t.path == "/repos/hhandoo/handu-phase/releases/latest");
    CHECK(std::string("https://") + t.host + t.path == kLatestReleaseUrl);
    CHECK(kUserAgent == "handuPHASE");
    CHECK(kAccept == "application/vnd.github+json");
    CHECK(t.path.find('?') == std::string::npos);
    CHECK(release_page_url(Version{0, 3, 1}) == "https://github.com/hhandoo/handu-phase/releases/tag/v0.3.1");
}

TEST_CASE("update: redirects are followed only within the fixed hosts", "[update][endpoint]") {
    const Target current = make_production_target();
    const auto allowed = std::span<const std::string_view>(kAllowedHosts);

    const auto same = resolve_redirect("/repositories/42/releases/latest", current, allowed);
    REQUIRE(same.has_value());
    CHECK(same->host == "api.github.com");
    CHECK(same->port == 443);
    CHECK(same->secure);
    CHECK(same->path == "/repositories/42/releases/latest");

    const auto absolute = resolve_redirect("https://API.GitHub.com/repositories/42/releases/latest", current, allowed);
    REQUIRE(absolute.has_value());
    CHECK(absolute->host == "api.github.com");
    CHECK(absolute->port == 443);

    const auto with_port = resolve_redirect("https://api.github.com:8443/x", current, allowed);
    REQUIRE(with_port.has_value());
    CHECK(with_port->port == 8443);

    for (const std::string_view bad : {
             "", "x", "//evil.example/x", "http://api.github.com/x", "ftp://api.github.com/x",
             "https://evil.example/x", "https://api.github.com.evil.example/x", "https://api.github.com",
             "https://user@api.github.com/x", "https://api.github.com:0/x", "https://api.github.com:65536/x",
             "https://api.github.com:0443/x", "https://api.github.com:/x", "https://api.github.com:44a/x",
             "https://[::1]/x", "/x?token=1", "/x#frag", "/x y", "/x\r\nSet-Cookie: a=b", "/%zz", "/%4",
             "/\xc3\xa9", "https://api.github.com/x?y", "relative/path"}) {
        INFO(std::string(bad));
        CHECK_FALSE(resolve_redirect(bad, current, allowed).has_value());
    }
    CHECK_FALSE(resolve_redirect("/" + std::string(kMaxPathLength, 'a'), current, allowed).has_value());
    CHECK(resolve_redirect("/a%2Fb", current, allowed).has_value());

    Target plain;
    plain.secure = false;
    plain.host = "127.0.0.1";
    plain.port = 5000;
    plain.path = "/";
    const std::string_view loopback[] = {"127.0.0.1"};
    const auto http = resolve_redirect("http://127.0.0.1:5001/y", plain, loopback);
    REQUIRE(http.has_value());
    CHECK_FALSE(http->secure);
    CHECK(http->port == 5001);
    CHECK_FALSE(resolve_redirect("https://127.0.0.1/y", plain, loopback).has_value());
    CHECK_FALSE(resolve_redirect("http://localhost/y", plain, loopback).has_value());
}

// ---- policy -----------------------------------------------------------------------------------

TEST_CASE("update: automatic checks run at most once a day and only while enabled", "[update][policy]") {
    State none;
    CHECK(automatic_decision(false, none, kNow) == Decision::disabled);
    CHECK(automatic_decision(true, none, kNow) == Decision::allowed);
    State recent;
    recent.last_check = kNow - kDay + 1;
    CHECK(automatic_decision(true, recent, kNow) == Decision::too_soon);
    recent.last_check = kNow;
    CHECK(automatic_decision(true, recent, kNow) == Decision::too_soon);
    State old;
    old.last_check = kNow - kDay;
    CHECK(automatic_decision(true, old, kNow) == Decision::allowed);
    State future;
    future.last_check = kNow + 1000;
    CHECK(automatic_decision(true, future, kNow) == Decision::allowed);
    CHECK(automatic_decision(false, future, kNow) == Decision::disabled);
}

TEST_CASE("update: one automatic check per run; manual checks always, but never two at once", "[update][policy]") {
    RunPolicy policy;
    const State none;
    CHECK(policy.begin(Trigger::automatic, false, none, kNow) == Decision::disabled);
    CHECK_FALSE(policy.checked_this_run());
    REQUIRE(policy.begin(Trigger::automatic, true, none, kNow) == Decision::allowed);
    CHECK(policy.in_flight());
    CHECK(policy.begin(Trigger::manual, false, none, kNow) == Decision::in_flight);
    policy.finish();
    CHECK(policy.begin(Trigger::automatic, true, none, kNow + 2 * kDay) == Decision::already_this_run);
    REQUIRE(policy.begin(Trigger::manual, false, none, kNow) == Decision::allowed);
    policy.finish();
    REQUIRE(policy.begin(Trigger::manual, false, none, kNow) == Decision::allowed);
    policy.finish();

    RunPolicy manual_first;
    REQUIRE(manual_first.begin(Trigger::manual, false, none, kNow) == Decision::allowed);
    manual_first.finish();
    CHECK(manual_first.begin(Trigger::automatic, true, none, kNow + 2 * kDay) == Decision::already_this_run);
}

// ---- state ------------------------------------------------------------------------------------

TEST_CASE("update: the state file holds exactly two optional values", "[update][state]") {
    CHECK(encode_state(State{}) == "handuPHASE update state 1\n");
    State s;
    s.last_check = kNow;
    s.reported = Version{0, 2, 0};
    const std::string text = encode_state(s);
    CHECK(text == "handuPHASE update state 1\nlast-check 1767052800\nreported v0.2.0\n");
    CHECK(decode_state(text) == s);
    State only_time;
    only_time.last_check = 0;
    CHECK(decode_state(encode_state(only_time)) == only_time);
    State only_version;
    only_version.reported = Version{1, 0, 0};
    CHECK(decode_state(encode_state(only_version)) == only_version);

    for (const std::string_view bad : {
             "", "handuPHASE update state 1", "handuPHASE update state 2\n", "handuPHASE update state 1\r\n",
             "handuPHASE update state 1\nlast-check 01\n", "handuPHASE update state 1\nlast-check -1\n",
             "handuPHASE update state 1\nlast-check \n", "handuPHASE update state 1\nlast-check 1",
             "handuPHASE update state 1\nlast-check 253402300800\n",
             "handuPHASE update state 1\nlast-check 1 \n", "handuPHASE update state 1\nreported 1.0.0\n",
             "handuPHASE update state 1\nreported v1.0.0\nlast-check 1\n",
             "handuPHASE update state 1\nlast-check 1\nlast-check 2\n",
             "handuPHASE update state 1\nother 1\n", "handuPHASE update state 1\n\n"}) {
        INFO(std::string(bad));
        CHECK_FALSE(decode_state(bad).has_value());
    }
    CHECK_FALSE(decode_state(std::string("handuPHASE update state 1\n") + std::string(300, '\n')).has_value());
}

TEST_CASE("update: the state is saved atomically and damaged files are ignored", "[update][state]") {
    hp::test::MemoryFs fs;
    LoadResult first = load_state(fs);
    CHECK(first.status.error == hp::project::FsError::not_found);
    CHECK(first.state == State{});
    CHECK_FALSE(first.damaged);

    State s;
    s.last_check = kNow;
    s.reported = Version{0, 5, 0};
    REQUIRE(save_state(fs, s).ok());
    CHECK(load_state(fs).state == s);
    CHECK(fs.files() == std::vector<std::string>{std::string(kStateFileName)});

    fs.put(std::string(kStateFileName), "garbage\n");
    const LoadResult damaged = load_state(fs);
    CHECK(damaged.damaged);
    CHECK(damaged.state == State{});
    fs.put(std::string(kStateFileName), std::string(kMaxStateBytes + 1, 'x'));
    CHECK(load_state(fs).damaged);

    // A crash at any step of the replacement leaves the old or the new state, never a mixture.
    State next = s;
    next.last_check = kNow + kDay;
    next.reported = Version{0, 6, 0};
    REQUIRE(save_state(fs, s).ok());
    for (std::int64_t steps = 0; steps < 8; ++steps) {
        hp::test::MemoryFs trial;
        trial.assign_from(fs);
        trial.crash_after(steps);
        (void)save_state(trial, next);
        trial.restart();
        const LoadResult after = load_state(trial);
        INFO("crash after " << steps << " steps");
        CHECK_FALSE(after.damaged);
        CHECK((after.state == s || after.state == next));
    }
}

// ---- the check --------------------------------------------------------------------------------

TEST_CASE("update: a check reports a newer version and stores the two values", "[update][check]") {
    hp::test::MemoryFs fs;
    RunPolicy policy;
    ScriptedProbe probe;
    probe.next = body_result(release_json(R"("tag_name":"v0.9.0")"));
    CheckRequest request;
    request.trigger = Trigger::automatic;
    request.enabled = true;
    request.current = Version{0, 8, 5};
    request.now = kNow;

    const CheckResult r = run_check(probe, fs, policy, request);
    CHECK(r.outcome == Outcome::newer_available);
    REQUIRE(r.latest.has_value());
    CHECK(*r.latest == Version{0, 9, 0});
    CHECK(probe.calls == 1);
    CHECK(r.save_status.ok());
    const LoadResult stored = load_state(fs);
    CHECK(stored.state.last_check == kNow);
    CHECK(stored.state.reported == Version{0, 9, 0});
    CHECK(r.log_line() == "update check: newer_available latest=v0.9.0 requests=1");

    // A second automatic check in the same run sends nothing.
    const CheckResult again = run_check(probe, fs, policy, request);
    CHECK(again.outcome == Outcome::not_run);
    CHECK(again.decision == Decision::already_this_run);
    CHECK(probe.calls == 1);

    // The next start within a day sends nothing either.
    RunPolicy next_run;
    request.now = kNow + kDay - 1;
    CHECK(run_check(probe, fs, next_run, request).decision == Decision::too_soon);
    CHECK(probe.calls == 1);
    // After a day it checks again; an equal version is up to date.
    request.now = kNow + kDay;
    request.current = Version{0, 9, 0};
    CHECK(run_check(probe, fs, next_run, request).outcome == Outcome::up_to_date);
    CHECK(probe.calls == 2);
}

TEST_CASE("update: the check is off by default and failures count as attempts", "[update][check]") {
    hp::test::MemoryFs fs;
    ScriptedProbe probe;
    probe.next = body_result(R"({"tag_name":"v9.0.0"})");
    CheckRequest request;
    request.current = Version{0, 1, 0};
    request.now = kNow;
    CHECK_FALSE(request.enabled);

    RunPolicy policy;
    const CheckResult off = run_check(probe, fs, policy, request);
    CHECK(off.outcome == Outcome::not_run);
    CHECK(off.decision == Decision::disabled);
    CHECK(probe.calls == 0);
    CHECK(fs.files().empty());

    // "Check now" works while automatic checks are off.
    request.trigger = Trigger::manual;
    probe.next.error = ProbeError::timeout;
    probe.next.body.clear();
    const CheckResult failed = run_check(probe, fs, policy, request);
    CHECK(failed.outcome == Outcome::failed);
    CHECK(failed.probe_error == ProbeError::timeout);
    CHECK(probe.calls == 1);
    CHECK(load_state(fs).state.last_check == kNow);
    CHECK_FALSE(load_state(fs).state.reported.has_value());

    // A malformed body is a failure that keeps the earlier reported version.
    State earlier;
    earlier.reported = Version{0, 2, 0};
    REQUIRE(save_state(fs, earlier).ok());
    probe.next = body_result(R"({"tag_name":"<script>"})");
    const CheckResult bad = run_check(probe, fs, policy, request);
    CHECK(bad.outcome == Outcome::failed);
    CHECK(bad.response_error == ResponseError::invalid_tag);
    CHECK(load_state(fs).state.reported == Version{0, 2, 0});
    CHECK(bad.log_line().find("<script>") == std::string::npos);
}

TEST_CASE("update: an unreadable state file stops automatic checks, not manual ones", "[update][check]") {
    ScriptedProbe probe;
    probe.next = body_result(R"({"tag_name":"v1.0.0"})");
    CheckRequest request;
    request.trigger = Trigger::automatic;
    request.enabled = true;
    request.current = Version{0, 1, 0};
    request.now = kNow;

    // Every read and write fails (an unreadable, unwritable settings folder): without the rule,
    // each start would send a request because the last check could never be read or stored.
    hp::test::MemoryFs broken;
    broken.crash_after(0);
    (void)broken.create_folder("x");
    REQUIRE(broken.crashed());
    for (int start = 0; start < 3; ++start) {
        RunPolicy policy;
        const CheckResult r = run_check(probe, broken, policy, request);
        CHECK(r.outcome == Outcome::not_run);
        CHECK(r.decision == Decision::state_unreadable);
        CHECK_FALSE(policy.checked_this_run());
        CHECK(r.log_line() == "update check: not_run (state_unreadable)");
    }
    CHECK(probe.calls == 0);

    // A folder where the file should be cannot be replaced either.
    hp::test::MemoryFs folder;
    folder.put_folder(std::string(kStateFileName));
    RunPolicy policy;
    CHECK(run_check(probe, folder, policy, request).decision == Decision::state_unreadable);
    CHECK(probe.calls == 0);

    // Automatic checks that are off still report "disabled".
    request.enabled = false;
    CHECK(run_check(probe, broken, policy, request).decision == Decision::disabled);

    // "Check now" still sends its one request.
    request.trigger = Trigger::manual;
    const CheckResult manual = run_check(probe, broken, policy, request);
    CHECK(manual.decision == Decision::allowed);
    CHECK(manual.outcome == Outcome::newer_available);
    CHECK(probe.calls == 1);
    CHECK_FALSE(manual.save_status.ok());

    // A damaged or oversized file is still ignored: the check runs and replaces it.
    hp::test::MemoryFs damaged;
    damaged.put(std::string(kStateFileName), std::string(kMaxStateBytes + 1, 'x'));
    request.trigger = Trigger::automatic;
    request.enabled = true;
    RunPolicy fresh;
    CHECK(run_check(probe, damaged, fresh, request).outcome == Outcome::newer_available);
    CHECK(probe.calls == 2);
    CHECK(load_state(damaged).state.last_check == kNow);
}

TEST_CASE("update: a background check runs off the calling thread", "[update][check][threads]") {
    hp::test::MemoryFs fs;
    RunPolicy policy;
    ScriptedProbe probe;
    probe.next = body_result(R"({"tag_name":"v1.0.0"})");
    CheckRequest request;
    request.trigger = Trigger::manual;
    request.current = Version{0, 1, 0};
    request.now = kNow;

    std::atomic<int> outcome{-1};
    {
        BackgroundCheck check;
        REQUIRE(check.start(probe, fs, policy, request,
                            [&](const CheckResult& r) { outcome = static_cast<int>(r.outcome); }));
        check.wait();
        CHECK_FALSE(check.running());
        CHECK(outcome == static_cast<int>(Outcome::newer_available));
        REQUIRE(check.start(probe, fs, policy, request, nullptr));
    }
    CHECK(probe.calls == 2);
}
