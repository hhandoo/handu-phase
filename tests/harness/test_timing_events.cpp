// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the OS-free part of the hp-timing-harness event log: the event log sink and its
// agreement with the counter behind it, the callback statistics, the tick-to-UTC conversion and
// the CSV formatting. A scripted clock makes every number exact.

#include "timing_events.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>

using hp::engine::Discontinuity;
using hp::engine::XrunCounter;
using hp::tools::timing::CallbackStats;
using hp::tools::timing::ClockPair;
using hp::tools::timing::Event;
using hp::tools::timing::EventKind;
using hp::tools::timing::EventLog;
using hp::tools::timing::LogMark;
using hp::tools::timing::RunSummary;

namespace timing = hp::tools::timing;

namespace {

std::uint64_t g_ticks = 0;
std::uint64_t scripted_now() noexcept { return g_ticks; }

constexpr std::uint64_t kTps = 10'000'000; // QPC on current Windows: 100 ns ticks

std::size_t count_char(const std::string& s, char c) {
    std::size_t n = 0;
    for (const char x : s) {
        n += x == c ? 1u : 0u;
    }
    return n;
}

} // namespace

TEST_CASE("EventLog records each event with its tick and forwards it to the counter") {
    XrunCounter counter;
    EventLog log(counter, &scripted_now, 8);
    g_ticks = 1000;
    log.late_start(480, 12345); // no callback begun: wake-up and budget unknown
    log.begin_callback(1500, 400);
    g_ticks = 2000;
    log.deadline_miss(960, 777);
    g_ticks = 3000;
    log.discontinuity(Discontinuity::Timeline, 1440, 1920);
    g_ticks = 4000;
    log.discontinuity(Discontinuity::Device, 2400, 2400);

    const auto c = counter.counts();
    CHECK(c.late_starts == 1);
    CHECK(c.deadline_misses == 1);
    CHECK(c.timeline_discontinuities == 1);
    CHECK(c.device_discontinuities == 1);
    CHECK(c.max_late_ticks == 12345);
    CHECK(c.max_over_ticks == 777);

    REQUIRE(log.size() == 4);
    CHECK(log.dropped() == 0);
    CHECK(log.at(0).kind == EventKind::LateStart);
    CHECK(log.at(0).ticks == 1000);
    CHECK(log.at(0).sample_time == 480);
    CHECK(log.at(0).magnitude_ticks == 12345);
    CHECK(log.at(0).wake_ticks == 0);
    CHECK(log.at(0).budget_ticks == 0);
    CHECK(log.at(1).kind == EventKind::DeadlineMiss);
    CHECK(log.at(1).ticks == 2000);
    CHECK(log.at(1).magnitude_ticks == 777);
    CHECK(log.at(1).wake_ticks == 1500);
    CHECK(log.at(1).budget_ticks == 400);
    CHECK(log.at(3).wake_ticks == 1500); // until the next callback begins
    CHECK(log.at(2).kind == EventKind::TimelineDiscontinuity);
    CHECK(log.at(2).sample_time == 1920);
    CHECK(log.at(2).frames_skipped == 480);
    CHECK(log.at(2).magnitude_ticks == 0);
    CHECK_FALSE(log.at(2).timed());
    CHECK(log.at(3).kind == EventKind::DeviceDiscontinuity);
    CHECK(log.at(3).ticks == 4000);
    CHECK(log.at(3).frames_skipped == 0);
}

TEST_CASE("EventLog counts the events that do not fit and still forwards them") {
    XrunCounter counter;
    EventLog log(counter, &scripted_now, 3);
    for (std::uint64_t i = 0; i < 10; ++i) {
        g_ticks = 100 + i;
        log.late_start(static_cast<std::int64_t>(i), i);
    }
    CHECK(log.capacity() == 3);
    CHECK(log.size() == 3);
    CHECK(log.dropped() == 7);
    CHECK(counter.counts().late_starts == 10);
    CHECK(counter.counts().max_late_ticks == 9);
    // The first events are kept.
    CHECK(log.at(0).ticks == 100);
    CHECK(log.at(2).ticks == 102);

    EventLog none(counter, &scripted_now, 0);
    none.deadline_miss(0, 1);
    CHECK(none.size() == 0);
    CHECK(none.dropped() == 1);
    CHECK(counter.counts().deadline_misses == 1);
}

TEST_CASE("mark() reads the log and the counter so that they agree") {
    XrunCounter counter;
    EventLog log(counter, &scripted_now, 2);
    const LogMark empty = timing::mark(log, counter);
    CHECK(empty.consistent);
    CHECK(empty.size == 0);
    CHECK(empty.counts.total() == 0);
    log.late_start(1, 1);
    log.deadline_miss(2, 2);
    log.discontinuity(Discontinuity::Device, 3, 3); // does not fit
    const LogMark m = timing::mark(log, counter);
    CHECK(m.consistent);
    CHECK(m.size == 2);
    CHECK(m.dropped == 1);
    CHECK(m.counts.late_starts == 1);
    CHECK(m.counts.deadline_misses == 1);
    CHECK(m.counts.device_discontinuities == 1);

    // A counter that also hears of events the log did not record never agrees with it.
    counter.late_start(4, 4);
    CHECK_FALSE(timing::mark(log, counter).consistent);
}

TEST_CASE("EventLog can be read and marked while the writer runs") {
    constexpr std::size_t kCapacity = 20000;
    constexpr std::int64_t kEvents = 30000; // some do not fit
    XrunCounter counter;
    EventLog log(counter, &scripted_now, kCapacity);
    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (std::int64_t i = 0; i < kEvents; ++i) {
            log.begin_callback(static_cast<std::uint64_t>(i) + 1, 7);
            if (i % 2 == 0) {
                log.late_start(i, static_cast<std::uint64_t>(i));
            } else {
                log.deadline_miss(i, static_cast<std::uint64_t>(i));
            }
        }
        done.store(true, std::memory_order_release);
    });
    bool marks_agree = true;
    bool slots_intact = true;
    std::size_t previous = 0;
    while (!done.load(std::memory_order_acquire)) {
        const LogMark m = timing::mark(log, counter);
        // A mark that found a quiet moment counts exactly the logged and dropped events, kind by
        // kind (events alternate between the two kinds, starting with a late start).
        const std::uint64_t seen = m.size + m.dropped;
        marks_agree = marks_agree && (!m.consistent || (m.counts.late_starts == (seen + 1) / 2 &&
                                                        m.counts.deadline_misses == seen / 2));
        // Every published slot is complete, also while later ones are being written.
        for (std::size_t i = previous; i < m.size; ++i) {
            const Event& e = log.at(i);
            const auto n = static_cast<std::int64_t>(i);
            slots_intact = slots_intact && e.sample_time == n && e.magnitude_ticks == i && e.wake_ticks == i + 1 &&
                           e.kind == (n % 2 == 0 ? EventKind::LateStart : EventKind::DeadlineMiss);
        }
        previous = m.size;
    }
    writer.join();
    CHECK(marks_agree);
    CHECK(slots_intact);
    const LogMark end = timing::mark(log, counter);
    CHECK(end.consistent);
    CHECK(end.size == kCapacity);
    CHECK(end.dropped == static_cast<std::uint64_t>(kEvents) - kCapacity);
    CHECK(end.counts.total() == static_cast<std::uint64_t>(kEvents));
}

TEST_CASE("CallbackStats keeps maxima and a histogram while armed") {
    CHECK_THROWS_AS(CallbackStats(0), std::invalid_argument);
    CallbackStats stats(kTps); // 1 ms = 10000 ticks
    stats.record(1'000'000, 1'002'000, true);  // not armed: ignored, but sets the previous wake
    stats.arm(true);
    stats.record(1'100'000, 1'105'000, false); // 0.5 ms (<= 0.5 bucket), interval 10 ms
    stats.record(1'100'000, 1'130'000, false); // second block of the same wake: 3 ms, no interval
    stats.record(1'300'000, 1'300'100, false); // 0.01 ms, interval 20 ms
    stats.record(9'000'000, 9'600'000, true);  // restarted: 60 ms, no interval
    stats.record(0, 5, false);                 // wake not measured: ignored
    stats.arm(false);
    stats.record(20'000'000, 30'000'000, false); // disarmed: ignored

    const auto s = stats.snapshot();
    CHECK(s.callbacks == 4);
    CHECK(s.max_duration_ticks == 600'000);
    CHECK(s.max_wake_interval_ticks == 200'000);
    CHECK(s.histogram[0] == 1); // <= 0.25 ms
    CHECK(s.histogram[1] == 1); // <= 0.5 ms
    CHECK(s.histogram[4] == 1); // <= 3 ms
    CHECK(s.histogram[timing::kDurationBuckets - 1] == 1); // > 50 ms
    std::uint64_t total = 0;
    for (const auto n : s.histogram) {
        total += n;
    }
    CHECK(total == s.callbacks);
}

TEST_CASE("FILETIME and tick conversion to UTC") {
    // 2026-12-30T12:34:56.789012Z
    constexpr std::int64_t unix_us = 1798634096789012;
    CHECK(timing::format_utc_iso8601(unix_us) == "2026-12-30T12:34:56.789012Z");
    CHECK(timing::filetime_to_unix_us(116444736000000000) == 0);
    CHECK(timing::filetime_to_unix_us(timing::unix_us_to_filetime(unix_us)) == unix_us);
    CHECK(timing::filetime_to_unix_us(116444736000000009) == 0); // 900 ns: truncated

    const ClockPair ref{5'000'000'000, unix_us};
    CHECK(timing::ticks_to_utc_us(ref, ref.ticks, kTps) == unix_us);
    CHECK(timing::ticks_to_utc_us(ref, ref.ticks + 15, kTps) == unix_us + 2);  // 1.5 us rounds up
    CHECK(timing::ticks_to_utc_us(ref, ref.ticks + 14, kTps) == unix_us + 1);
    CHECK(timing::ticks_to_utc_us(ref, ref.ticks - 10'000'000, kTps) == unix_us - 1'000'000);
    CHECK(timing::ticks_to_utc_us(ref, ref.ticks + 36'000'000'000ULL, kTps) == unix_us + 3'600'000'000LL);
    // A clock that does not divide a microsecond evenly (3 MHz).
    CHECK(timing::ticks_delta_us(3'000'001, 0, 3'000'000) == 1'000'000);
    CHECK(timing::ticks_delta_us(3'000'002, 0, 3'000'000) == 1'000'001);
    CHECK(timing::ticks_delta_us(0, 3'000'002, 3'000'000) == -1'000'001);
    CHECK(timing::ticks_to_ms(12345, kTps) == 1.2345);

    CHECK(timing::format_utc_iso8601(0) == "1970-01-01T00:00:00.000000Z");
    CHECK(timing::format_utc_iso8601(-1) == "1969-12-31T23:59:59.999999Z");
    CHECK(timing::format_utc_iso8601(951782400000000) == "2000-02-29T00:00:00.000000Z");
    CHECK(timing::format_time_of_day_ms(unix_us) == "12:34:56.789");
    CHECK(timing::format_time_of_day_ms(-1) == "23:59:59.999");
}

TEST_CASE("CSV formatting of events and run summaries") {
    CHECK(timing::csv_field("plain") == "plain");
    CHECK(timing::csv_field("a,b") == "\"a,b\"");
    CHECK(timing::csv_field("say \"hi\"") == "\"say \"\"hi\"\"\"");
    CHECK(timing::csv_field("two\nlines") == "\"two\nlines\"");
    CHECK(timing::format_fixed(1.5, 3) == "1.500");
    CHECK(timing::format_fixed(-0.26, 1) == "-0.3");

    const std::string events_header = timing::csv_events_header();
    CHECK(events_header == "run,kind,utc_iso8601,qpc_ticks,wake_qpc,budget_ms,seconds_since_run_start,sample_time,"
                           "magnitude_ms,discontinuity_frames\n");
    const ClockPair start{1'000'000, 1798634096789012};
    const Event late{EventKind::LateStart, 1'000'000 + 52'500'017, 2'400'000, 301'234, 0, 53'499'000, 53'333};
    const std::string late_row = timing::csv_event_row(2, late, start, kTps);
    CHECK(late_row == "2,late_start,2026-12-30T12:35:02.039014Z,53500017,53499000,5.3333,5.250002,2400000,30.1234,\n");
    CHECK(count_char(late_row, ',') == count_char(events_header, ','));
    const Event gap{EventKind::TimelineDiscontinuity, 999'990, 960, 0, -480, 0, 0};
    const std::string gap_row = timing::csv_event_row(1, gap, start, kTps);
    CHECK(gap_row == "1,timeline_discontinuity,2026-12-30T12:34:56.789011Z,999990,,,-0.000001,960,,-480\n");
    CHECK(count_char(gap_row, ',') == count_char(events_header, ','));

    RunSummary s;
    s.run = 3;
    s.passed = false;
    s.device = "Speakers (USB, \"rear\")";
    s.sample_rate = 48000;
    s.period_frames = 480;
    s.ticks_per_second = kTps;
    s.start = start;
    s.end = {start.ticks + 6'000'000'000ULL, start.utc_us + 600'000'250}; // UTC ran 250 us faster
    s.callbacks = 60000;
    s.counts = {34, 19, 0, 0};
    s.events_logged = 53;
    s.max_late_ticks = 301'234;
    s.max_over_ticks = 10'000;
    s.stats.callbacks = 59999;
    s.stats.max_duration_ticks = 123'456;
    s.stats.max_wake_interval_ticks = 400'000;
    s.stats.histogram[0] = 59999;
    CHECK(s.clock_drift_us() == 250);

    const std::string header = timing::csv_summary_header();
    const std::string row = timing::csv_summary_row(s);
    CHECK(header.rfind("run,result,device,sample_rate,period_frames,qpc_frequency,start_utc,end_utc,", 0) == 0);
    CHECK(header.find(",callbacks_le_0.25ms,") != std::string::npos);
    CHECK(header.find(",callbacks_le_7.5ms,") != std::string::npos);
    CHECK(header.find(",callbacks_gt_50ms\n") != std::string::npos);
    CHECK(row.rfind("3,FAIL,\"Speakers (USB, \"\"rear\"\")\",48000,480,10000000,2026-12-30T12:34:56.789012Z,"
                    "2026-12-30T12:44:56.789262Z,1000000,6001000000,250,60000,34,19,0,0,0,0,0,53,0,30.1234,1.0000,"
                    "12.3456,40.0000,59999,59999,",
                    0) == 0);
    CHECK(row.back() == '\n');
    // Same number of columns (the quoted device name holds one comma).
    CHECK(count_char(header, ',') + 1 == count_char(row, ','));
}

TEST_CASE("summary sidecar path") {
    CHECK(timing::summary_path("events.csv") == "events.summary.csv");
    CHECK(timing::summary_path("C:\\temp\\run.1\\events") == "C:\\temp\\run.1\\events.summary.csv");
    CHECK(timing::summary_path("out/ev.data.csv") == "out/ev.data.summary.csv");
    CHECK(timing::summary_path(".csv") == ".csv.summary.csv");
}
