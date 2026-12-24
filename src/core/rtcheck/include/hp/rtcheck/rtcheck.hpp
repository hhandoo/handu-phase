// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rtcheck: detection of real-time rule violations (allocation and locking on real-time
// threads), intended for debug builds and tests.
//
// Model
//   A thread counts as real-time while it is inside a ScopedRealtime region; the engine opens one
//   around every audio callback and every worker job. Interception points call report(). A report
//   from a real-time thread that is not inside a ScopedAllowNonRealtime region is recorded as a
//   violation (and aborts the process in Mode::Abort).
//
// Interception points
//   * Global operator new and operator delete, every replaceable form, when the executable links
//     the hp_rtcheck_newdelete object library (CMake option HP_RTCHECK, on by default in Debug
//     builds without sanitizers). This catches std::vector growth, std::string, std::function,
//     std::make_shared and anything else that uses the global operator new.
//   * hp::rtcheck::checked_mutex, which reports every lock attempt.
//   * Explicit report() calls placed in code that must never run on a real-time thread.
//   * Operating-system level hooks (malloc family, OS locks and waits, sleeps, file I/O) belong
//     in the platform layer and are not part of this library.
//
// Limits (what is not detected)
//   * Allocation that does not go through the global operator new: malloc/calloc/realloc called
//     directly, class-specific operator new, custom arenas, OS allocation calls.
//   * Locks and waits other than checked_mutex: std::mutex, std::condition_variable, OS
//     primitives, and blocking inside third-party code.
//   * Unbounded spin loops, page faults, priority inversion, system calls in general.
//   * Anything inside a ScopedAllowNonRealtime region, and anything on a thread that never entered
//     a ScopedRealtime region.
//   * Only the first kRecordCapacity violations since the last reset() are kept in detail; the
//     counters keep counting.
//
// Every function here is noexcept, never allocates and never locks, so it may be called from
// allocator hooks and real-time code.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>

namespace hp::rtcheck {

/// Name of this library as used in build checks and diagnostics.
[[nodiscard]] std::string_view library_name() noexcept;

enum class Kind : std::uint8_t {
    Alloc = 0,
    Free,
    Lock,
    Wait,
    Sleep,
    Io,
    ThreadCreate,
    Other,
};
inline constexpr std::size_t kKindCount = 8;

/// Short lower-case name of a kind ("alloc", "lock", ...). Never null.
[[nodiscard]] const char* kind_name(Kind kind) noexcept;

enum class Mode : std::uint8_t {
    Count, ///< record and continue (default)
    Abort, ///< record, then call std::abort()
};

struct Violation {
    Kind kind = Kind::Other;
    const char* what = "";        ///< static string supplied by the interception point
    std::uint64_t sequence = 0;   ///< position among all violations since the last reset()
    std::uint32_t thread_tag = 0; ///< small per-thread number, assigned on the thread's first report
};

/// Interception layers that announce themselves when they are linked in.
enum Layer : std::uint32_t {
    kLayerOperatorNew = 1u << 0,
    kLayerPlatformAlloc = 1u << 1,
    kLayerPlatformSync = 1u << 2,
};

// ---- thread state -------------------------------------------------------------------------------

void set_thread_realtime(bool realtime) noexcept;
[[nodiscard]] bool is_thread_realtime() noexcept;

/// Marks the calling thread as real-time for the scope; restores the previous flag on exit.
class ScopedRealtime {
public:
    ScopedRealtime() noexcept;
    ~ScopedRealtime();
    ScopedRealtime(const ScopedRealtime&) = delete;
    ScopedRealtime& operator=(const ScopedRealtime&) = delete;
    ScopedRealtime(ScopedRealtime&&) = delete;
    ScopedRealtime& operator=(ScopedRealtime&&) = delete;

private:
    bool previous_;
};

/// Suspends checking on the calling thread for the scope (for example around a call that is
/// accounted for separately). Nests.
class ScopedAllowNonRealtime {
public:
    ScopedAllowNonRealtime() noexcept;
    ~ScopedAllowNonRealtime();
    ScopedAllowNonRealtime(const ScopedAllowNonRealtime&) = delete;
    ScopedAllowNonRealtime& operator=(const ScopedAllowNonRealtime&) = delete;
    ScopedAllowNonRealtime(ScopedAllowNonRealtime&&) = delete;
    ScopedAllowNonRealtime& operator=(ScopedAllowNonRealtime&&) = delete;
};

/// Suppresses reports on the calling thread for the scope. Interception layers use it so that one
/// event is not reported twice by a lower layer (operator new calling a hooked malloc). Nests.
class ScopedReportSuppress {
public:
    ScopedReportSuppress() noexcept;
    ~ScopedReportSuppress();
    ScopedReportSuppress(const ScopedReportSuppress&) = delete;
    ScopedReportSuppress& operator=(const ScopedReportSuppress&) = delete;
    ScopedReportSuppress(ScopedReportSuppress&&) = delete;
    ScopedReportSuppress& operator=(ScopedReportSuppress&&) = delete;
};

// ---- reporting ----------------------------------------------------------------------------------

/// True if a report() from the calling thread would be recorded right now.
[[nodiscard]] bool should_report() noexcept;

/// Records a violation if should_report() is true. `what` must point to static storage.
/// Returns true if the event was recorded.
bool report(Kind kind, const char* what) noexcept;

void set_mode(Mode mode) noexcept;
[[nodiscard]] Mode mode() noexcept;

[[nodiscard]] std::uint64_t violation_count() noexcept;
[[nodiscard]] std::uint64_t violation_count(Kind kind) noexcept;

inline constexpr std::size_t kRecordCapacity = 1024;

/// Copies up to `max` recorded violations, in recording order, into `out`; returns the number
/// copied. Records still being written by another thread are skipped.
std::size_t copy_violations(Violation* out, std::size_t max) noexcept;

/// Clears all counters and records. Call it only while no real-time thread is reporting.
void reset() noexcept;

void mark_layer_active(std::uint32_t layers) noexcept;
void mark_layer_inactive(std::uint32_t layers) noexcept;
[[nodiscard]] std::uint32_t active_layers() noexcept;

// ---- checked primitives -------------------------------------------------------------------------

/// A std::mutex that reports a Lock violation for every lock attempt from a real-time thread.
/// Meets the Lockable requirements, so it works with std::lock_guard and std::unique_lock.
class checked_mutex {
public:
    checked_mutex() = default;
    checked_mutex(const checked_mutex&) = delete;
    checked_mutex& operator=(const checked_mutex&) = delete;
    checked_mutex(checked_mutex&&) = delete;
    checked_mutex& operator=(checked_mutex&&) = delete;
    ~checked_mutex() = default;

    void lock() {
        (void)report(Kind::Lock, "hp::rtcheck::checked_mutex::lock");
        mutex_.lock();
    }
    [[nodiscard]] bool try_lock() {
        (void)report(Kind::Lock, "hp::rtcheck::checked_mutex::try_lock");
        return mutex_.try_lock();
    }
    void unlock() { mutex_.unlock(); }

private:
    std::mutex mutex_;
};

} // namespace hp::rtcheck
