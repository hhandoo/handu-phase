// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "process_clock.hpp"

#include <windows.h>

#include <QDir>

#include <cstdint>
#include <vector>

namespace hp::ui {

namespace {

std::uint64_t ticks_of(const FILETIME& ft) noexcept {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

} // namespace

double process_uptime_ms() noexcept {
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == FALSE) {
        return -1.0;
    }
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    const std::uint64_t a = ticks_of(created);
    const std::uint64_t b = ticks_of(now);
    if (b < a) {
        return -1.0;
    }
    return static_cast<double>(b - a) / 10000.0; // 100 ns units
}

QString executable_dir() {
    std::vector<wchar_t> buffer(512);
    for (int attempt = 0; attempt < 8; ++attempt) {
        const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0) {
            return {};
        }
        if (n < buffer.size()) {
            const QString path = QString::fromWCharArray(buffer.data(), static_cast<qsizetype>(n));
            return QDir::cleanPath(QDir::fromNativeSeparators(path).section(QLatin1Char('/'), 0, -2));
        }
        buffer.resize(buffer.size() * 2);
    }
    return {};
}

} // namespace hp::ui
