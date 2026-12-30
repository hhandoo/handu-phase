// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// The operating-system-free parts of hp-timing-harness --device-session (see main.cpp):
//   parse_session_command()  one line of the session's standard input ("mark <text>", "quit")
//   session_csv_*            the header and the rows of the session's CSV file
//   StreamTotal              a counter summed over the streams the device manager opens in turn
//   SessionTally             what the session prints when it ends
// None of this runs on the audio thread.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hp::tools::timing {

enum class SessionCommandKind : std::uint8_t {
    Empty = 0, ///< a blank line; ignored
    Mark,      ///< "mark" or "mark <text>": a marker row with the text
    Quit,      ///< "quit" (or the end of the input)
    Unknown,   ///< anything else; ignored with a warning
};

struct SessionCommand {
    SessionCommandKind kind = SessionCommandKind::Empty;
    std::string text; ///< Mark: the text after "mark", trimmed; Unknown: the trimmed line
};

/// Parses one input line. A trailing CR (CRLF input), a leading UTF-8 byte-order mark and
/// surrounding blanks are ignored; the command word is case-insensitive and must be followed by
/// a blank or the end of the line ("marker" is Unknown). "quit" takes no text.
[[nodiscard]] SessionCommand parse_session_command(std::string_view line);

/// Running counters written on every row.
struct SessionCounters {
    std::uint32_t recoveries = 0;
    std::uint32_t losses = 0;
    std::uint64_t underruns = 0;
};

/// One row of the session file.
struct SessionRow {
    std::int64_t utc_us = 0;   ///< microseconds since 1970, UTC
    std::uint64_t ticks = 0;   ///< performance-counter (QPC) ticks
    std::string kind;          ///< "mark", "state", "underrun", a device-manager notice, ...
    std::string detail;
    std::string stream_state;  ///< device-manager state when the row was written
    std::uint32_t rate = 0;    ///< of the running stream; 0 (an empty field) when none runs
    std::uint32_t period = 0;  ///< frames; 0 (an empty field) when no stream runs
    SessionCounters counters;
};

/// "utc_iso8601,qpc_ticks,kind,detail,stream_state,rate,period,recoveries,losses,underruns\n".
[[nodiscard]] std::string session_csv_header();
/// One line ending with "\n"; kind, detail and stream_state are quoted when they need it.
[[nodiscard]] std::string session_csv_row(const SessionRow& row);

/// Sums a per-stream counter (underruns, non-silent blocks) over the streams that the device
/// manager opens one after another; each new stream counts from zero again.
class StreamTotal {
public:
    /// `stream` identifies the open stream (0: none is open); `value` is its counter. A different
    /// stream, or a value below the previous one, starts a new stream. Returns total().
    std::uint64_t update(std::uintptr_t stream, std::uint64_t value) noexcept;
    [[nodiscard]] std::uint64_t total() const noexcept { return closed_ + current_; }

private:
    std::uintptr_t stream_ = 0;
    std::uint64_t closed_ = 0;  ///< sum over the streams before the current one
    std::uint64_t current_ = 0; ///< the current stream's counter
};

/// Counts the rows of a session for its closing summary.
class SessionTally {
public:
    /// `outage_ms` is the outage a "recovered" row reports (-1: none).
    void add(const SessionRow& row, std::int64_t outage_ms = -1);

    [[nodiscard]] std::uint64_t rows() const noexcept { return rows_; }
    /// Rows of `kind` (0 if none).
    [[nodiscard]] std::uint64_t count(std::string_view kind) const noexcept;
    [[nodiscard]] std::int64_t longest_outage_ms() const noexcept { return longest_outage_ms_; }
    [[nodiscard]] const SessionCounters& counters() const noexcept { return last_.counters; }

    /// The summary lines (each ending with "\n"): the time span, the rows per kind in the order
    /// first seen, the counters and the longest outage, and the last state and stream.
    [[nodiscard]] std::string summary() const;

private:
    std::uint64_t rows_ = 0;
    std::vector<std::pair<std::string, std::uint64_t>> kinds_;
    std::int64_t first_utc_us_ = 0;
    SessionRow last_;
    std::uint32_t last_rate_ = 0;   ///< of the latest row with a running stream
    std::uint32_t last_period_ = 0;
    std::int64_t longest_outage_ms_ = -1;
};

} // namespace hp::tools::timing
