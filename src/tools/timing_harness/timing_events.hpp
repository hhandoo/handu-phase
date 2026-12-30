// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp-timing-harness event log: the operating-system-free parts of the harness's per-event timing
// record, kept apart from main.cpp so that they can be unit tested on every platform.
//
//   EventLog        an IXrunAccounting sink that records each event, with the clock tick at which
//                   it was reported and the wake-up tick and budget of its callback, into a
//                   fixed-capacity array allocated up front, and then forwards the call to
//                   another sink (the harness's XrunCounter)
//   mark()          a reading of an EventLog and of the XrunCounter behind it that agree
//   CallbackStats   the largest callback duration (wake-up to end of render), the largest
//                   wake-to-wake interval and a histogram of callback durations
//   ClockPair       one reading of the tick clock and of UTC wall-clock time, used to convert
//                   event ticks to UTC
//   csv_*           the rows of the events file and of its summary sidecar
//
// Real-time rules: EventLog's IXrunAccounting calls, EventLog::begin_callback() and
// CallbackStats::record() run on the audio thread. They do not allocate, lock, block or do I/O,
// and they are meant for one writing thread at a time (the audio thread). Everything else is for
// a non-real-time thread; reading the log (size(), at(), mark()) is safe while the writer runs.

#pragma once

#include "hp/engine/xrun.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace hp::tools::timing {

enum class EventKind : std::uint8_t {
    LateStart = 0,
    DeadlineMiss = 1,
    TimelineDiscontinuity = 2,
    DeviceDiscontinuity = 3,
};
inline constexpr std::size_t kEventKinds = 4;

/// "late_start", "deadline_miss", "timeline_discontinuity" or "device_discontinuity".
[[nodiscard]] std::string_view to_string(EventKind kind) noexcept;

struct Event {
    EventKind kind = EventKind::LateStart;
    std::uint64_t ticks = 0;           ///< clock when the event was reported
    std::int64_t sample_time = 0;      ///< callback position; for discontinuities the actual one
    std::uint64_t magnitude_ticks = 0; ///< late_by / over_by; 0 for discontinuities
    std::int64_t frames_skipped = 0;   ///< discontinuities: actual - expected position; else 0
    /// Wake-up tick of the callback that reported the event (0: not known). A late start was due
    /// at wake_ticks - magnitude_ticks; a deadline miss had its deadline at wake_ticks +
    /// budget_ticks and its render ended at `ticks`.
    std::uint64_t wake_ticks = 0;
    std::uint64_t budget_ticks = 0; ///< the callback's budget after wake_ticks (0: not known)

    [[nodiscard]] bool timed() const noexcept {
        return kind == EventKind::LateStart || kind == EventKind::DeadlineMiss;
    }
};

/// Real-time safe tick clock (QueryPerformanceCounter in the harness).
using TickClock = std::uint64_t (*)() noexcept;

class EventLog final : public engine::IXrunAccounting {
public:
    /// Not real-time: allocates `capacity` slots. `forward` receives every call, after the event
    /// is recorded, and must outlive the log; `clock` stamps each event.
    EventLog(engine::IXrunAccounting& forward, TickClock clock, std::size_t capacity);

    /// Real-time, the writing thread. Called before each callback renders: the events it reports
    /// carry its wake-up tick and budget (both 0 if not measured).
    void begin_callback(std::uint64_t wake_ticks, std::uint64_t budget_ticks) noexcept {
        wake_ticks_ = wake_ticks;
        budget_ticks_ = budget_ticks;
    }

    void late_start(std::int64_t sample_time, std::uint64_t late_by_ticks) noexcept override;
    void discontinuity(engine::Discontinuity kind, std::int64_t expected_sample_time,
                       std::int64_t actual_sample_time) noexcept override;
    void deadline_miss(std::int64_t sample_time, std::uint64_t over_by_ticks) noexcept override;

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    /// Events recorded so far (at most capacity()); slots [0, size()) are complete.
    [[nodiscard]] std::size_t size() const noexcept { return size_.load(std::memory_order_acquire); }
    /// Events that did not fit (they were still forwarded).
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }
    /// Requires i < size().
    [[nodiscard]] const Event& at(std::size_t i) const noexcept { return slots_[i]; }

private:
    void record(const Event& e) noexcept;

    engine::IXrunAccounting& forward_;
    TickClock clock_;
    std::unique_ptr<Event[]> slots_;
    std::size_t capacity_;
    std::atomic<std::size_t> size_{0};
    std::atomic<std::uint64_t> dropped_{0};
    std::uint64_t wake_ticks_ = 0;   // writing thread only
    std::uint64_t budget_ticks_ = 0; // writing thread only
};

/// A reading of an EventLog and of the XrunCounter it forwards to.
struct LogMark {
    engine::XrunCounts counts;
    std::size_t size = 0;      ///< EventLog::size()
    std::uint64_t dropped = 0; ///< EventLog::dropped()
    /// The counts are exactly those of the events in the log and dropped from it: no event was
    /// recorded but not yet counted. False only if no such moment was found in many attempts.
    bool consistent = false;
};

/// Not real-time; any thread. Reads `log` and `counter` at a moment when they agree, so that the
/// differences of two marks count the same events in both. Requires that `counter` receives
/// events only through `log`. If the writer never pauses long enough, gives up after a bounded
/// number of attempts and returns the last reading with consistent = false.
[[nodiscard]] LogMark mark(const EventLog& log, const engine::XrunCounter& counter);

/// Upper bounds (inclusive, in milliseconds) of the callback-duration histogram buckets; one more
/// bucket holds everything longer than the last bound.
inline constexpr std::array<double, 11> kDurationBucketMs{0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.5, 10.0, 15.0, 20.0, 50.0};
inline constexpr std::size_t kDurationBuckets = kDurationBucketMs.size() + 1;

/// Callback statistics count blocks: a wake-up that renders several blocks (after an underrun)
/// records each of them, timed from the shared wake-up tick, so the duration of a later block
/// includes the blocks rendered before it.
struct CallbackStatsSnapshot {
    std::uint64_t callbacks = 0;            ///< blocks recorded while armed
    std::uint64_t max_duration_ticks = 0;   ///< wake-up to end of render
    std::uint64_t max_wake_interval_ticks = 0;
    std::array<std::uint64_t, kDurationBuckets> histogram{};
};

class CallbackStats {
public:
    /// Not real-time. Throws std::invalid_argument if ticks_per_second is 0.
    explicit CallbackStats(std::uint64_t ticks_per_second);

    /// Real-time, one thread. `wake_ticks` is the wake-up time of the callback (0: not measured,
    /// ignored), `end_ticks` the time render returned. Several blocks of one wake-up share
    /// `wake_ticks`; only the first counts for the wake-to-wake interval. `restarted` marks the
    /// first block of a new stream, whose gap to the previous wake-up is not an interval.
    void record(std::uint64_t wake_ticks, std::uint64_t end_ticks, bool restarted) noexcept;

    /// Any thread. Only callbacks recorded while armed count (the harness arms it for the
    /// measured interval of a run, after the stream has settled).
    void arm(bool on) noexcept { armed_.store(on, std::memory_order_relaxed); }

    [[nodiscard]] CallbackStatsSnapshot snapshot() const noexcept;
    [[nodiscard]] std::uint64_t ticks_per_second() const noexcept { return ticks_per_second_; }

private:
    std::uint64_t ticks_per_second_;
    std::array<std::uint64_t, kDurationBucketMs.size()> bounds_{}; // in ticks
    std::atomic<bool> armed_{false};
    std::uint64_t previous_wake_ = 0; // audio thread only
    std::atomic<std::uint64_t> callbacks_{0};
    std::atomic<std::uint64_t> max_duration_{0};
    std::atomic<std::uint64_t> max_interval_{0};
    std::array<std::atomic<std::uint64_t>, kDurationBuckets> histogram_{};
};

/// One reading of the tick clock and of UTC, taken as close together as the caller could.
struct ClockPair {
    std::uint64_t ticks = 0;
    std::int64_t utc_us = 0; ///< microseconds since 1970-01-01T00:00:00Z
};

/// A Windows FILETIME value (100 ns units since 1601-01-01 UTC) as microseconds since 1970.
[[nodiscard]] std::int64_t filetime_to_unix_us(std::int64_t filetime) noexcept;
/// Microseconds since 1970 as a FILETIME value.
[[nodiscard]] std::int64_t unix_us_to_filetime(std::int64_t unix_us) noexcept;

/// Signed tick difference a - b as microseconds, rounded to the nearest microsecond.
[[nodiscard]] std::int64_t ticks_delta_us(std::uint64_t a, std::uint64_t b, std::uint64_t ticks_per_second) noexcept;
/// UTC time of `ticks` (microseconds since 1970), extrapolated from `reference`.
[[nodiscard]] std::int64_t ticks_to_utc_us(const ClockPair& reference, std::uint64_t ticks,
                                           std::uint64_t ticks_per_second) noexcept;
[[nodiscard]] double ticks_to_ms(std::uint64_t ticks, std::uint64_t ticks_per_second) noexcept;

/// "YYYY-MM-DDTHH:MM:SS.uuuuuuZ" for microseconds since 1970 (proleptic Gregorian calendar).
[[nodiscard]] std::string format_utc_iso8601(std::int64_t unix_us);
/// "HH:MM:SS.mmm" (milliseconds truncated) of microseconds since 1970 in some time zone.
[[nodiscard]] std::string format_time_of_day_ms(std::int64_t unix_us);
/// `value` with `decimals` digits after the point (no exponent).
[[nodiscard]] std::string format_fixed(double value, int decimals);

/// One CSV field: quoted when it holds a comma, quote, CR or LF, with quotes doubled.
[[nodiscard]] std::string csv_field(std::string_view text);

/// The events file: one header line, then one line per event (lines end with "\n").
[[nodiscard]] std::string csv_events_header();
/// `run_start` is the run's reference pair; seconds_since_run_start is relative to its ticks.
[[nodiscard]] std::string csv_event_row(unsigned run, const Event& e, const ClockPair& run_start,
                                        std::uint64_t ticks_per_second);

/// What the summary sidecar records for one run.
struct RunSummary {
    unsigned run = 0;
    bool passed = false;
    std::string device;
    std::uint32_t sample_rate = 0;
    std::uint32_t period_frames = 0;
    std::uint64_t ticks_per_second = 0;
    ClockPair start;
    ClockPair end;
    std::uint64_t callbacks = 0; ///< blocks rendered in the measured interval
    std::array<std::uint64_t, kEventKinds> counts{}; ///< by EventKind, from the xrun counter
    std::uint64_t underruns = 0;
    std::uint64_t stalls = 0;
    std::uint64_t stream_losses = 0;
    std::uint64_t events_logged = 0;
    std::uint64_t events_dropped = 0;
    std::uint64_t max_late_ticks = 0;
    std::uint64_t max_over_ticks = 0;
    CallbackStatsSnapshot stats;

    /// UTC elapsed minus tick-clock elapsed between start and end: how far the two clocks drifted
    /// apart during the run (positive: UTC ran faster).
    [[nodiscard]] std::int64_t clock_drift_us() const noexcept;
};

[[nodiscard]] std::string csv_summary_header();
[[nodiscard]] std::string csv_summary_row(const RunSummary& s);

/// The summary sidecar of an events file: "dir/name.csv" -> "dir/name.summary.csv" (the last
/// extension is replaced; a name without one gets ".summary.csv" appended).
[[nodiscard]] std::string summary_path(std::string_view events_path);

} // namespace hp::tools::timing
