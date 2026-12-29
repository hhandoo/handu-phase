// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/update/state.hpp"

#include <charconv>

namespace hp::update {

namespace {

constexpr std::string_view kLastCheckKey = "last-check ";
constexpr std::string_view kReportedKey = "reported ";

// Splits off the next LF-terminated line. False if there is no LF.
bool next_line(std::string_view& rest, std::string_view& line) noexcept {
    const std::size_t lf = rest.find('\n');
    if (lf == std::string_view::npos) {
        return false;
    }
    line = rest.substr(0, lf);
    rest.remove_prefix(lf + 1);
    return true;
}

std::optional<std::int64_t> parse_time(std::string_view digits) noexcept {
    if (digits.empty() || digits.size() > 12 || (digits.size() > 1 && digits.front() == '0')) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') {
            return std::nullopt;
        }
        value = value * 10 + (c - '0'); // at most 12 digits: no overflow
    }
    if (value > kMaxCheckTime) {
        return std::nullopt;
    }
    return value;
}

} // namespace

std::string encode_state(const State& state) {
    std::string out(kStateHeader);
    out.push_back('\n');
    if (state.last_check && *state.last_check >= 0 && *state.last_check <= kMaxCheckTime) {
        out += kLastCheckKey;
        char buffer[24];
        const auto r = std::to_chars(buffer, buffer + sizeof buffer, *state.last_check);
        out.append(buffer, r.ptr);
        out.push_back('\n');
    }
    if (state.reported) {
        out += kReportedKey;
        out += format_tag(*state.reported);
        out.push_back('\n');
    }
    return out;
}

std::optional<State> decode_state(std::string_view text) noexcept {
    if (text.size() > kMaxStateBytes) {
        return std::nullopt;
    }
    std::string_view rest = text;
    std::string_view line;
    if (!next_line(rest, line) || line != kStateHeader) {
        return std::nullopt;
    }
    State state;
    if (!rest.empty() && rest.starts_with(kLastCheckKey)) {
        if (!next_line(rest, line)) {
            return std::nullopt;
        }
        const std::optional<std::int64_t> t = parse_time(line.substr(kLastCheckKey.size()));
        if (!t) {
            return std::nullopt;
        }
        state.last_check = t;
    }
    if (!rest.empty() && rest.starts_with(kReportedKey)) {
        if (!next_line(rest, line)) {
            return std::nullopt;
        }
        const std::optional<Version> v = parse_tag(line.substr(kReportedKey.size()));
        if (!v) {
            return std::nullopt;
        }
        state.reported = v;
    }
    if (!rest.empty()) {
        return std::nullopt;
    }
    return state;
}

LoadResult load_state(project::IBundleFileSystem& folder) {
    LoadResult result;
    std::string text;
    result.status = folder.read_file(kStateFileName, kMaxStateBytes, text);
    if (!result.status.ok()) {
        result.damaged = result.status.error == project::FsError::too_large;
        return result;
    }
    const std::optional<State> state = decode_state(text);
    if (!state) {
        result.damaged = true;
        return result;
    }
    result.state = *state;
    return result;
}

project::FsStatus save_state(project::IBundleFileSystem& folder, const State& state) {
    return folder.write_atomic(kStateFileName, encode_state(state));
}

} // namespace hp::update
