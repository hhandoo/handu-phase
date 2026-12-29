// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Deadline bookkeeping for a thread that renders audio blocks at the pace of the sample rate
// without a device. Qt-free.
//
// The waits of such a thread are coarse (a sleep can end one timer tick late, and the default
// Windows timer tick is longer than a 512-frame block at 48 kHz), so a late wake-up must not lose
// time: due() reports every block whose deadline has passed, and the caller renders them all
// before it sleeps again. Only a lag longer than `max_lag` (a debugger break, a suspended machine)
// is dropped, so that the thread does not then render a long burst.

#pragma once

#include <chrono>
#include <cstdint>

namespace hp::ui {

template <typename Clock>
class BlockPacer {
public:
    using duration = typename Clock::duration;
    using time_point = typename Clock::time_point;

    BlockPacer(duration period, duration max_lag) noexcept : period_(period), max_lag_(max_lag) {}

    /// Sets the first deadline to `now`.
    void start(time_point now) noexcept { next_ = now; }

    /// Number of blocks whose deadline is at or before `now` (0 if none), and moves the deadline
    /// past them. If the oldest due block is later than `max_lag`, one block is reported and the
    /// schedule starts again from `now`.
    [[nodiscard]] std::uint32_t due(time_point now) noexcept {
        if (now < next_ || period_ <= duration::zero()) {
            return 0;
        }
        const duration lag = now - next_;
        if (lag > max_lag_) {
            next_ = now + period_;
            ++dropped_;
            return 1;
        }
        const auto blocks = static_cast<std::uint32_t>(lag / period_) + 1u;
        next_ += period_ * blocks;
        return blocks;
    }

    /// The next deadline: sleep until then.
    [[nodiscard]] time_point next() const noexcept { return next_; }
    /// How many times a lag longer than `max_lag` was dropped.
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

private:
    duration period_;
    duration max_lag_;
    time_point next_{};
    std::uint64_t dropped_ = 0;
};

} // namespace hp::ui
