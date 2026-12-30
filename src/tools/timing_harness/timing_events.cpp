// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "timing_events.hpp"

#include <charconv>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace hp::tools::timing {

namespace {

// FILETIME of 1970-01-01T00:00:00Z.
constexpr std::int64_t kUnixEpochFiletime = 116444736000000000;
constexpr std::int64_t kUsPerDay = 86400LL * 1000000LL;

// Single writer: a plain load and store keep the maximum.
void store_max(std::atomic<std::uint64_t>& target, std::uint64_t value) noexcept {
    if (value > target.load(std::memory_order_relaxed)) {
        target.store(value, std::memory_order_relaxed);
    }
}

std::int64_t floor_div(std::int64_t a, std::int64_t b) noexcept {
    const std::int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

void append_padded(std::string& out, std::int64_t value, int width) {
    char buf[24];
    const auto r = std::to_chars(buf, buf + sizeof buf, value);
    const auto digits = static_cast<int>(r.ptr - buf);
    for (int i = digits; i < width; ++i) {
        out += '0';
    }
    out.append(buf, r.ptr);
}

template <class T>
std::string to_text(T value) {
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof buf, value);
    return std::string(buf, r.ptr);
}

struct Civil {
    std::int64_t year;
    int month;
    int day;
};

// Days since 1970-01-01 to a proleptic Gregorian date (H. Hinnant's civil_from_days).
Civil civil_from_days(std::int64_t z) noexcept {
    z += 719468;
    const std::int64_t era = floor_div(z, 146097);
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const auto day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    const auto month = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    return {yoe + era * 400 + (month <= 2 ? 1 : 0), month, day};
}

void append_time_of_day(std::string& out, std::int64_t us_of_day) {
    append_padded(out, us_of_day / 3600000000LL, 2);
    out += ':';
    append_padded(out, us_of_day / 60000000LL % 60, 2);
    out += ':';
    append_padded(out, us_of_day / 1000000LL % 60, 2);
}

std::string ms_or_empty(bool present, std::uint64_t ticks, std::uint64_t tps) {
    return present ? format_fixed(ticks_to_ms(ticks, tps), 4) : std::string{};
}

} // namespace

std::string_view to_string(EventKind kind) noexcept {
    switch (kind) {
    case EventKind::LateStart:
        return "late_start";
    case EventKind::DeadlineMiss:
        return "deadline_miss";
    case EventKind::TimelineDiscontinuity:
        return "timeline_discontinuity";
    case EventKind::DeviceDiscontinuity:
        return "device_discontinuity";
    }
    return "unknown";
}

// ---- EventLog -------------------------------------------------------------------------------------

EventLog::EventLog(engine::IXrunAccounting& forward, TickClock clock, std::size_t capacity)
    : forward_(forward), clock_(clock), slots_(std::make_unique<Event[]>(capacity)), capacity_(capacity) {}

void EventLog::record(const Event& e) noexcept {
    const std::size_t i = size_.load(std::memory_order_relaxed);
    if (i >= capacity_) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    slots_[i] = e;
    size_.store(i + 1, std::memory_order_release); // publishes the slot to readers
}

// Each event is recorded before it is forwarded, so at any moment the counter behind the log has
// seen a subset of the events in the log (mark() relies on that).
void EventLog::late_start(std::int64_t sample_time, std::uint64_t late_by_ticks) noexcept {
    record({EventKind::LateStart, clock_(), sample_time, late_by_ticks, 0, wake_ticks_, budget_ticks_});
    forward_.late_start(sample_time, late_by_ticks);
}

void EventLog::deadline_miss(std::int64_t sample_time, std::uint64_t over_by_ticks) noexcept {
    record({EventKind::DeadlineMiss, clock_(), sample_time, over_by_ticks, 0, wake_ticks_, budget_ticks_});
    forward_.deadline_miss(sample_time, over_by_ticks);
}

void EventLog::discontinuity(engine::Discontinuity kind, std::int64_t expected_sample_time,
                             std::int64_t actual_sample_time) noexcept {
    const EventKind k =
        kind == engine::Discontinuity::Timeline ? EventKind::TimelineDiscontinuity : EventKind::DeviceDiscontinuity;
    record({k, clock_(), actual_sample_time, 0, actual_sample_time - expected_sample_time, wake_ticks_, budget_ticks_});
    forward_.discontinuity(kind, expected_sample_time, actual_sample_time);
}

LogMark mark(const EventLog& log, const engine::XrunCounter& counter) {
    // Events are recorded before they are counted, and the log only grows. If the log reads the
    // same before and after the counts, and the counts add up to it, the counter had seen
    // exactly the logged and dropped events when it was read.
    constexpr int kAttempts = 1000;
    LogMark m;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        const std::size_t size = log.size();
        const std::uint64_t dropped = log.dropped();
        m.counts = counter.counts();
        m.size = log.size();
        m.dropped = log.dropped();
        m.consistent = m.size == size && m.dropped == dropped && m.counts.total() == m.size + m.dropped;
        if (m.consistent) {
            break;
        }
        std::this_thread::yield();
    }
    return m;
}

// ---- CallbackStats --------------------------------------------------------------------------------

CallbackStats::CallbackStats(std::uint64_t ticks_per_second) : ticks_per_second_(ticks_per_second) {
    if (ticks_per_second == 0) {
        throw std::invalid_argument("CallbackStats: ticks_per_second must not be 0");
    }
    for (std::size_t i = 0; i < bounds_.size(); ++i) {
        bounds_[i] = static_cast<std::uint64_t>(kDurationBucketMs[i] * static_cast<double>(ticks_per_second) / 1000.0);
    }
}

void CallbackStats::record(std::uint64_t wake_ticks, std::uint64_t end_ticks, bool restarted) noexcept {
    if (wake_ticks == 0) {
        return;
    }
    const bool new_wake = wake_ticks != previous_wake_;
    const bool has_interval = new_wake && !restarted && previous_wake_ != 0 && wake_ticks > previous_wake_;
    const std::uint64_t interval = has_interval ? wake_ticks - previous_wake_ : 0;
    if (new_wake) {
        previous_wake_ = wake_ticks;
    }
    if (!armed_.load(std::memory_order_relaxed)) {
        return;
    }
    const std::uint64_t duration = end_ticks > wake_ticks ? end_ticks - wake_ticks : 0;
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    store_max(max_duration_, duration);
    if (has_interval) {
        store_max(max_interval_, interval);
    }
    std::size_t bucket = 0;
    while (bucket < bounds_.size() && duration > bounds_[bucket]) {
        ++bucket;
    }
    histogram_[bucket].fetch_add(1, std::memory_order_relaxed);
}

CallbackStatsSnapshot CallbackStats::snapshot() const noexcept {
    CallbackStatsSnapshot s;
    s.callbacks = callbacks_.load(std::memory_order_relaxed);
    s.max_duration_ticks = max_duration_.load(std::memory_order_relaxed);
    s.max_wake_interval_ticks = max_interval_.load(std::memory_order_relaxed);
    for (std::size_t i = 0; i < kDurationBuckets; ++i) {
        s.histogram[i] = histogram_[i].load(std::memory_order_relaxed);
    }
    return s;
}

// ---- clocks ---------------------------------------------------------------------------------------

std::int64_t filetime_to_unix_us(std::int64_t filetime) noexcept {
    return floor_div(filetime - kUnixEpochFiletime, 10);
}

std::int64_t unix_us_to_filetime(std::int64_t unix_us) noexcept {
    return unix_us * 10 + kUnixEpochFiletime;
}

std::int64_t ticks_delta_us(std::uint64_t a, std::uint64_t b, std::uint64_t ticks_per_second) noexcept {
    if (ticks_per_second == 0) {
        return 0;
    }
    const bool negative = a < b;
    const std::uint64_t d = negative ? b - a : a - b;
    const std::uint64_t us =
        d / ticks_per_second * 1000000u + ((d % ticks_per_second) * 1000000u + ticks_per_second / 2) / ticks_per_second;
    const auto magnitude = static_cast<std::int64_t>(us);
    return negative ? -magnitude : magnitude;
}

std::int64_t ticks_to_utc_us(const ClockPair& reference, std::uint64_t ticks, std::uint64_t ticks_per_second) noexcept {
    return reference.utc_us + ticks_delta_us(ticks, reference.ticks, ticks_per_second);
}

double ticks_to_ms(std::uint64_t ticks, std::uint64_t ticks_per_second) noexcept {
    return ticks_per_second == 0 ? 0.0 : static_cast<double>(ticks) * 1000.0 / static_cast<double>(ticks_per_second);
}

std::string format_utc_iso8601(std::int64_t unix_us) {
    const std::int64_t days = floor_div(unix_us, kUsPerDay);
    const std::int64_t us_of_day = unix_us - days * kUsPerDay;
    const Civil c = civil_from_days(days);
    std::string out;
    out.reserve(27);
    append_padded(out, c.year, 4);
    out += '-';
    append_padded(out, c.month, 2);
    out += '-';
    append_padded(out, c.day, 2);
    out += 'T';
    append_time_of_day(out, us_of_day);
    out += '.';
    append_padded(out, us_of_day % 1000000, 6);
    out += 'Z';
    return out;
}

std::string format_time_of_day_ms(std::int64_t unix_us) {
    const std::int64_t us_of_day = unix_us - floor_div(unix_us, kUsPerDay) * kUsPerDay;
    std::string out;
    append_time_of_day(out, us_of_day);
    out += '.';
    append_padded(out, us_of_day % 1000000 / 1000, 3);
    return out;
}

std::string format_fixed(double value, int decimals) {
    char buf[400]; // enough for any double in fixed notation
    const auto r = std::to_chars(buf, buf + sizeof buf, value, std::chars_format::fixed, decimals);
    if (r.ec != std::errc{}) {
        return {};
    }
    return std::string(buf, r.ptr);
}

// ---- CSV ------------------------------------------------------------------------------------------

std::string csv_field(std::string_view text) {
    if (text.find_first_of(",\"\r\n") == std::string_view::npos) {
        return std::string(text);
    }
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"') {
            out += '"';
        }
        out += c;
    }
    out += '"';
    return out;
}

std::string csv_events_header() {
    return "run,kind,utc_iso8601,qpc_ticks,wake_qpc,budget_ms,seconds_since_run_start,sample_time,magnitude_ms,"
           "discontinuity_frames\n";
}

std::string csv_event_row(unsigned run, const Event& e, const ClockPair& run_start, std::uint64_t ticks_per_second) {
    const double since = ticks_per_second == 0 ? 0.0
                         : e.ticks >= run_start.ticks
                             ? static_cast<double>(e.ticks - run_start.ticks) / static_cast<double>(ticks_per_second)
                             : -static_cast<double>(run_start.ticks - e.ticks) / static_cast<double>(ticks_per_second);
    std::string row = to_text(run);
    row += ',';
    row += to_string(e.kind);
    row += ',';
    row += format_utc_iso8601(ticks_to_utc_us(run_start, e.ticks, ticks_per_second));
    row += ',';
    row += to_text(e.ticks);
    row += ',';
    if (e.wake_ticks != 0) {
        row += to_text(e.wake_ticks);
    }
    row += ',';
    row += ms_or_empty(e.wake_ticks != 0 && e.budget_ticks != 0, e.budget_ticks, ticks_per_second);
    row += ',';
    row += format_fixed(since, 6);
    row += ',';
    row += to_text(e.sample_time);
    row += ',';
    row += ms_or_empty(e.timed(), e.magnitude_ticks, ticks_per_second);
    row += ',';
    if (!e.timed()) {
        row += to_text(e.frames_skipped);
    }
    row += '\n';
    return row;
}

std::int64_t RunSummary::clock_drift_us() const noexcept {
    return (end.utc_us - start.utc_us) - ticks_delta_us(end.ticks, start.ticks, ticks_per_second);
}

std::string csv_summary_header() {
    std::string h = "run,result,device,sample_rate,period_frames,qpc_frequency,start_utc,end_utc,start_qpc,end_qpc,"
                    "clock_drift_us,callbacks,late_starts,deadline_misses,timeline_discontinuities,"
                    "device_discontinuities,underruns,stalls,stream_losses,events_logged,events_dropped,max_late_ms,"
                    "max_over_ms,max_callback_ms,max_wake_interval_ms,timed_callbacks";
    for (const double bound : kDurationBucketMs) {
        h += ",callbacks_le_";
        char buf[32];
        const auto r = std::to_chars(buf, buf + sizeof buf, bound);
        h.append(buf, r.ptr);
        h += "ms";
    }
    h += ",callbacks_gt_";
    {
        char buf[32];
        const auto r = std::to_chars(buf, buf + sizeof buf, kDurationBucketMs.back());
        h.append(buf, r.ptr);
    }
    h += "ms\n";
    return h;
}

std::string csv_summary_row(const RunSummary& s) {
    const std::uint64_t tps = s.ticks_per_second;
    std::string row = to_text(s.run);
    const auto add = [&row](std::string_view field) {
        row += ',';
        row += field;
    };
    add(s.passed ? "PASS" : "FAIL");
    add(csv_field(s.device));
    add(to_text(s.sample_rate));
    add(to_text(s.period_frames));
    add(to_text(tps));
    add(format_utc_iso8601(s.start.utc_us));
    add(format_utc_iso8601(s.end.utc_us));
    add(to_text(s.start.ticks));
    add(to_text(s.end.ticks));
    add(to_text(s.clock_drift_us()));
    add(to_text(s.callbacks));
    for (const std::uint64_t n : s.counts) {
        add(to_text(n));
    }
    add(to_text(s.underruns));
    add(to_text(s.stalls));
    add(to_text(s.stream_losses));
    add(to_text(s.events_logged));
    add(to_text(s.events_dropped));
    add(format_fixed(ticks_to_ms(s.max_late_ticks, tps), 4));
    add(format_fixed(ticks_to_ms(s.max_over_ticks, tps), 4));
    add(format_fixed(ticks_to_ms(s.stats.max_duration_ticks, tps), 4));
    add(format_fixed(ticks_to_ms(s.stats.max_wake_interval_ticks, tps), 4));
    add(to_text(s.stats.callbacks));
    for (const std::uint64_t n : s.stats.histogram) {
        add(to_text(n));
    }
    row += '\n';
    return row;
}

std::string summary_path(std::string_view events_path) {
    const std::size_t slash = events_path.find_last_of("/\\");
    const std::size_t name_start = slash == std::string_view::npos ? 0 : slash + 1;
    const std::size_t dot = events_path.find_last_of('.');
    // A dot that starts the name (".csv") or lies in a directory part is not an extension.
    const bool has_extension = dot != std::string_view::npos && dot > name_start;
    std::string out(has_extension ? events_path.substr(0, dot) : events_path);
    out += ".summary.csv";
    return out;
}

} // namespace hp::tools::timing
