// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: xrun accounting.
//
// Three kinds of trouble are counted per audio callback:
//   late start     the callback started later than expected: the interval since the
//                  start of the previous callback that rendered frames exceeds late_factor times
//                  the duration of that block (zero-frame callbacks are not timed).
//   deadline miss  the callback took longer than its budget (the engine measures this when it is
//                  given a clock and a budget, see EngineConfig and CallbackInfo).
//   discontinuity  the stream skipped or repeated samples: either the timeline position does not
//                  follow on from the previous block (Timeline), or the device back end reported
//                  lost or glitched data (Device).
// XrunDetector derives these events from what each callback observes and reports them to an
// IXrunAccounting sink; XrunCounter is the standard sink. Detection and counting are real-time
// safe: no allocation, no locks, no exceptions.

#pragma once

#include <atomic>
#include <cstdint>

namespace hp::engine {

enum class Discontinuity : std::uint8_t {
    Timeline = 0, ///< sample_time did not continue from the previous block
    Device = 1,   ///< reported by the device back end
};

class IXrunAccounting {
public:
    IXrunAccounting() = default;
    virtual ~IXrunAccounting() = default;
    IXrunAccounting(const IXrunAccounting&) = delete;
    IXrunAccounting& operator=(const IXrunAccounting&) = delete;
    IXrunAccounting(IXrunAccounting&&) = delete;
    IXrunAccounting& operator=(IXrunAccounting&&) = delete;

    /// Real-time. The callback for `sample_time` started `late_by_ticks` after it was due.
    virtual void late_start(std::int64_t sample_time, std::uint64_t late_by_ticks) noexcept = 0;
    /// Real-time. A gap in the stream. For Device events both positions are the current one.
    virtual void discontinuity(Discontinuity kind, std::int64_t expected_sample_time,
                               std::int64_t actual_sample_time) noexcept = 0;
    /// Real-time. The callback for `sample_time` ran `over_by_ticks` longer than its budget. The
    /// default implementation ignores the event.
    virtual void deadline_miss(std::int64_t sample_time, std::uint64_t over_by_ticks) noexcept {
        (void)sample_time;
        (void)over_by_ticks;
    }
};

/// Snapshot of an XrunCounter.
struct XrunCounts {
    std::uint64_t late_starts = 0;
    std::uint64_t timeline_discontinuities = 0;
    std::uint64_t device_discontinuities = 0;
    std::uint64_t deadline_misses = 0;
    std::uint64_t max_late_ticks = 0;          ///< largest late_by_ticks seen
    std::uint64_t max_over_ticks = 0;          ///< largest over_by_ticks seen
    std::int64_t last_event_sample_time = -1;  ///< timeline position of the latest event, -1 if none

    [[nodiscard]] std::uint64_t discontinuities() const noexcept {
        return timeline_discontinuities + device_discontinuities;
    }
    [[nodiscard]] std::uint64_t total() const noexcept {
        return late_starts + deadline_misses + discontinuities();
    }
};

/// Events counted after `baseline` was taken, for a snapshot `now` of the same counter: the event
/// counts are differences. The maxima and last_event_sample_time cannot be split that way and are
/// those of `now`. Use this instead of XrunCounter::reset() to measure an interval while the
/// audio thread is running.
[[nodiscard]] XrunCounts counts_since(const XrunCounts& now, const XrunCounts& baseline) noexcept;

/// Counts events with relaxed atomics, so any thread may read a snapshot while the audio thread
/// reports. The fields of one snapshot are read separately and may be from slightly different
/// moments.
class XrunCounter final : public IXrunAccounting {
public:
    void late_start(std::int64_t sample_time, std::uint64_t late_by_ticks) noexcept override;
    void discontinuity(Discontinuity kind, std::int64_t expected_sample_time,
                       std::int64_t actual_sample_time) noexcept override;
    void deadline_miss(std::int64_t sample_time, std::uint64_t over_by_ticks) noexcept override;

    [[nodiscard]] XrunCounts counts() const noexcept;
    /// Not to be called while the audio thread may report (see counts_since()).
    void reset() noexcept;

private:
    std::atomic<std::uint64_t> late_starts_{0};
    std::atomic<std::uint64_t> timeline_{0};
    std::atomic<std::uint64_t> device_{0};
    std::atomic<std::uint64_t> deadline_{0};
    std::atomic<std::uint64_t> max_late_{0};
    std::atomic<std::uint64_t> max_over_{0};
    std::atomic<std::int64_t> last_event_{-1};
};

struct XrunDetectorConfig {
    /// Tick rate of CallbackObservation::start_ticks. 0 disables late-start detection.
    std::uint64_t ticks_per_second = 0;
    /// Late start: interval between starts > late_factor * duration of the previous non-empty block.
    double late_factor = 1.5;
};

/// What one callback knows about itself.
struct CallbackObservation {
    std::uint64_t start_ticks = 0; ///< clock at callback entry; 0 means "not measured"
    std::int64_t sample_time = 0;  ///< timeline position of the first frame
    std::uint32_t frames = 0;
    double sample_rate = 48000.0;
    bool device_discontinuity = false;
};

class XrunDetector {
public:
    /// Not real-time. Throws std::invalid_argument if late_factor is not a positive finite number.
    explicit XrunDetector(const XrunDetectorConfig& config = {});

    /// Real-time, one thread. Compares `now` with the previous observation and reports to `sink`.
    void observe(const CallbackObservation& now, IXrunAccounting& sink) noexcept;

    /// Forgets the previous observation (for example after the stream was restarted on purpose).
    void reset() noexcept {
        has_previous_ = false;
        has_timing_reference_ = false;
    }

    [[nodiscard]] std::uint64_t observed() const noexcept { return observed_; }

private:
    XrunDetectorConfig config_;
    CallbackObservation previous_{};
    bool has_previous_ = false;
    CallbackObservation timing_reference_{}; // latest observation with frames > 0
    bool has_timing_reference_ = false;
    std::uint64_t observed_ = 0;
};

} // namespace hp::engine
