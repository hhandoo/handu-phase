// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for the OS-free part of hp-timing-harness --device-session: the parsing of its standard
// input, its CSV rows, the per-stream counter total and the closing summary.

#include "device_session.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>

using hp::tools::timing::parse_session_command;
using hp::tools::timing::SessionCommandKind;
using hp::tools::timing::SessionRow;
using hp::tools::timing::SessionTally;
using hp::tools::timing::StreamTotal;

namespace timing = hp::tools::timing;

TEST_CASE("session input: mark and quit", "[device_session]") {
    auto c = parse_session_command("mark unplug 3 start");
    CHECK(c.kind == SessionCommandKind::Mark);
    CHECK(c.text == "unplug 3 start");

    c = parse_session_command("quit");
    CHECK(c.kind == SessionCommandKind::Quit);
    CHECK(c.text.empty());
}

TEST_CASE("session input: line endings, blanks, case and a byte-order mark", "[device_session]") {
    auto c = parse_session_command("mark a\r");
    CHECK(c.kind == SessionCommandKind::Mark);
    CHECK(c.text == "a");

    c = parse_session_command("  MARK \t two  words \r\n");
    CHECK(c.kind == SessionCommandKind::Mark);
    CHECK(c.text == "two  words");

    c = parse_session_command("\xEF\xBB\xBFquit\r");
    CHECK(c.kind == SessionCommandKind::Quit);

    c = parse_session_command("Quit");
    CHECK(c.kind == SessionCommandKind::Quit);
}

TEST_CASE("session input: a mark without text, blank lines and unknown commands", "[device_session]") {
    auto c = parse_session_command("mark");
    CHECK(c.kind == SessionCommandKind::Mark);
    CHECK(c.text.empty());

    CHECK(parse_session_command("").kind == SessionCommandKind::Empty);
    CHECK(parse_session_command(" \t\r").kind == SessionCommandKind::Empty);

    c = parse_session_command("marker x");
    CHECK(c.kind == SessionCommandKind::Unknown);
    CHECK(c.text == "marker x");
    CHECK(parse_session_command("quit now").kind == SessionCommandKind::Unknown);
    CHECK(parse_session_command("stop").kind == SessionCommandKind::Unknown);
}

TEST_CASE("session CSV: header and rows", "[device_session]") {
    CHECK(timing::session_csv_header() ==
          "utc_iso8601,qpc_ticks,kind,detail,stream_state,rate,period,recoveries,losses,underruns\n");

    SessionRow r;
    r.utc_us = 1'798'761'600'000'000; // 2027-01-01T00:00:00Z
    r.ticks = 123456789;
    r.kind = "recovered";
    r.detail = "recovered (retry after loss), outage 812 ms";
    r.stream_state = "running";
    r.rate = 48000;
    r.period = 480;
    r.counters = {1, 1, 3};
    CHECK(timing::session_csv_row(r) ==
          "2027-01-01T00:00:00.000000Z,123456789,recovered,\"recovered (retry after loss), outage 812 ms\","
          "running,48000,480,1,1,3\n");

    SessionRow m;
    m.utc_us = 1'798'761'600'000'001;
    m.ticks = 5;
    m.kind = "mark";
    m.detail = "say \"hi\"";
    m.stream_state = "waiting";
    CHECK(timing::session_csv_row(m) == "2027-01-01T00:00:00.000001Z,5,mark,\"say \"\"hi\"\"\",waiting,,,0,0,0\n");
}

TEST_CASE("stream total: counters of successive streams add up", "[device_session]") {
    StreamTotal t;
    CHECK(t.update(0, 0) == 0);
    CHECK(t.update(1, 2) == 2);
    CHECK(t.update(1, 5) == 5);
    CHECK(t.update(0, 0) == 5); // the stream was closed after a loss
    CHECK(t.update(2, 1) == 6); // a new stream counts from zero
    CHECK(t.update(3, 4) == 10); // another stream without a closed one in between
    CHECK(t.update(3, 1) == 11); // a lower value: a new stream at the same address
    CHECK(t.total() == 11);
}

TEST_CASE("session tally: rows per kind, counters, outage and the last stream", "[device_session]") {
    SessionTally tally;
    CHECK(tally.summary() == "  no rows\n");

    SessionRow r;
    r.utc_us = 1'798'761'600'000'000;
    r.kind = "session-start";
    r.stream_state = "stopped";
    tally.add(r);
    r.kind = "started";
    r.stream_state = "running";
    r.rate = 48000;
    r.period = 480;
    tally.add(r);
    r.utc_us += 2'000'000;
    r.kind = "mark";
    tally.add(r);
    r.kind = "lost";
    r.stream_state = "waiting";
    r.rate = 0;
    r.period = 0;
    r.counters = {0, 1, 0};
    tally.add(r);
    r.kind = "recovered";
    r.stream_state = "running";
    r.rate = 44100;
    r.period = 441;
    r.counters = {1, 1, 2};
    tally.add(r, 812);
    r.utc_us += 500'000;
    r.kind = "mark";
    r.stream_state = "stopped";
    r.rate = 0;
    r.period = 0;
    tally.add(r);

    CHECK(tally.rows() == 6);
    CHECK(tally.count("mark") == 2);
    CHECK(tally.count("lost") == 1);
    CHECK(tally.count("underrun") == 0);
    CHECK(tally.longest_outage_ms() == 812);
    CHECK(tally.counters().underruns == 2);
    CHECK(tally.summary() ==
          "  from 2027-01-01T00:00:00.000000Z to 2027-01-01T00:00:02.500000Z (2.5 s)\n"
          "  rows 6: session-start 1, started 1, mark 2, lost 1, recovered 1\n"
          "  losses 1, recoveries 1, underruns 2, longest outage 812 ms\n"
          "  last state stopped; last stream 44100 Hz, period 441 frames\n");
}
