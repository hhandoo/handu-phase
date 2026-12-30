// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "device_session.hpp"

#include "timing_events.hpp"

#include <algorithm>

namespace hp::tools::timing {

namespace {

bool blank(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && blank(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && blank(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

bool equals_ignoring_case(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

std::string number_or_empty(std::uint64_t value) {
    return value == 0 ? std::string{} : std::to_string(value);
}

} // namespace

SessionCommand parse_session_command(std::string_view line) {
    constexpr std::string_view kBom = "\xEF\xBB\xBF";
    if (line.substr(0, kBom.size()) == kBom) {
        line.remove_prefix(kBom.size());
    }
    line = trim(line);
    SessionCommand c;
    if (line.empty()) {
        return c;
    }
    std::size_t word_end = 0;
    while (word_end < line.size() && !blank(line[word_end])) {
        ++word_end;
    }
    const std::string_view word = line.substr(0, word_end);
    const std::string_view rest = trim(line.substr(word_end));
    if (equals_ignoring_case(word, "mark")) {
        c.kind = SessionCommandKind::Mark;
        c.text = std::string(rest);
    } else if (equals_ignoring_case(word, "quit") && rest.empty()) {
        c.kind = SessionCommandKind::Quit;
    } else {
        c.kind = SessionCommandKind::Unknown;
        c.text = std::string(line);
    }
    return c;
}

std::string session_csv_header() {
    return "utc_iso8601,qpc_ticks,kind,detail,stream_state,rate,period,recoveries,losses,underruns\n";
}

std::string session_csv_row(const SessionRow& row) {
    std::string out;
    out += format_utc_iso8601(row.utc_us);
    out += ',';
    out += std::to_string(row.ticks);
    out += ',';
    out += csv_field(row.kind);
    out += ',';
    out += csv_field(row.detail);
    out += ',';
    out += csv_field(row.stream_state);
    out += ',';
    out += number_or_empty(row.rate);
    out += ',';
    out += number_or_empty(row.period);
    out += ',';
    out += std::to_string(row.counters.recoveries);
    out += ',';
    out += std::to_string(row.counters.losses);
    out += ',';
    out += std::to_string(row.counters.underruns);
    out += '\n';
    return out;
}

std::uint64_t StreamTotal::update(std::uintptr_t stream, std::uint64_t value) noexcept {
    if (stream != stream_ || value < current_) {
        closed_ += current_;
        current_ = 0;
        stream_ = stream;
    }
    if (stream != 0) {
        current_ = value;
    }
    return total();
}

void SessionTally::add(const SessionRow& row, std::int64_t outage_ms) {
    if (rows_ == 0) {
        first_utc_us_ = row.utc_us;
    }
    ++rows_;
    const auto it = std::find_if(kinds_.begin(), kinds_.end(), [&](const auto& k) { return k.first == row.kind; });
    if (it == kinds_.end()) {
        kinds_.emplace_back(row.kind, 1);
    } else {
        ++it->second;
    }
    if (row.rate != 0) {
        last_rate_ = row.rate;
        last_period_ = row.period;
    }
    longest_outage_ms_ = (std::max)(longest_outage_ms_, outage_ms);
    last_ = row;
}

std::uint64_t SessionTally::count(std::string_view kind) const noexcept {
    for (const auto& k : kinds_) {
        if (k.first == kind) {
            return k.second;
        }
    }
    return 0;
}

std::string SessionTally::summary() const {
    std::string out;
    if (rows_ == 0) {
        return "  no rows\n";
    }
    const double seconds = static_cast<double>(last_.utc_us - first_utc_us_) / 1e6;
    out += "  from " + format_utc_iso8601(first_utc_us_) + " to " + format_utc_iso8601(last_.utc_us) + " (" +
           format_fixed(seconds, 1) + " s)\n";
    out += "  rows " + std::to_string(rows_) + ":";
    bool first = true;
    for (const auto& [kind, n] : kinds_) {
        out += (first ? " " : ", ") + kind + " " + std::to_string(n);
        first = false;
    }
    out += "\n  losses " + std::to_string(last_.counters.losses) + ", recoveries " +
           std::to_string(last_.counters.recoveries) + ", underruns " + std::to_string(last_.counters.underruns) +
           ", longest outage " + (longest_outage_ms_ < 0 ? std::string("none") : std::to_string(longest_outage_ms_) + " ms") +
           "\n";
    out += "  last state " + (last_.stream_state.empty() ? std::string("unknown") : last_.stream_state);
    if (last_rate_ != 0) {
        out += "; last stream " + std::to_string(last_rate_) + " Hz, period " + std::to_string(last_period_) + " frames";
    }
    out += "\n";
    return out;
}

} // namespace hp::tools::timing
