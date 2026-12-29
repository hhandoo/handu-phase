// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_platform_win: Windows services for the engine.
//
//   QueryPerformanceCounter clock   a ClockSource for hp::timing and xrun detection
//   MmcssScope                      registers a thread with the Multimedia Class Scheduler
//                                   Service (MMCSS) so that it gets audio scheduling priority
//   WinWorkerPool                   an hp::engine::IWorkerPool whose helper threads are named and
//                                   registered with MMCSS
//
// This header includes no Windows headers, so portable code may include it.

#pragma once

#include "hp/engine/worker_pool.hpp"
#include "hp/timing/timing.hpp"

#include <cstdint>
#include <memory>

namespace hp::platform::win {

// ---- clock --------------------------------------------------------------------------------------

/// Current performance-counter value. Real-time safe.
[[nodiscard]] std::uint64_t qpc_now() noexcept;
/// Performance-counter ticks per second (fixed at boot).
[[nodiscard]] std::uint64_t qpc_frequency() noexcept;
/// ClockSource whose ticks are performance-counter ticks.
[[nodiscard]] timing::ClockSource qpc_clock_source() noexcept;

// ---- MMCSS --------------------------------------------------------------------------------------

/// Registers the calling thread with an MMCSS task for the lifetime of the object and reverts the
/// registration on destruction. Must be destroyed on the thread that created it. Registration
/// needs no elevation; when it fails, ok() is false and error() holds the Windows error code.
class MmcssScope {
public:
    explicit MmcssScope(const wchar_t* task = L"Pro Audio", bool raise_priority = true) noexcept;
    ~MmcssScope();
    MmcssScope(const MmcssScope&) = delete;
    MmcssScope& operator=(const MmcssScope&) = delete;
    MmcssScope(MmcssScope&&) = delete;
    MmcssScope& operator=(MmcssScope&&) = delete;

    [[nodiscard]] bool ok() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] unsigned long task_index() const noexcept { return task_index_; }
    [[nodiscard]] unsigned long error() const noexcept { return error_; }

private:
    void* handle_ = nullptr;
    unsigned long task_index_ = 0;
    unsigned long error_ = 0;
};

/// Sets the calling thread's description (shown by debuggers and profilers). Best effort.
void set_thread_name(const wchar_t* name) noexcept;

// ---- worker pool --------------------------------------------------------------------------------

struct WorkerPoolOptions {
    bool mmcss = true;                       ///< register every helper thread with MMCSS
    const wchar_t* mmcss_task = L"Pro Audio"; ///< must point to static storage
    unsigned spin_iterations = 20000;        ///< see hp::engine::PortableWorkerPool
};

/// Worker pool for the render-plan scheduler. The synchronisation is that of
/// hp::engine::PortableWorkerPool; this class adds thread names ("hp-worker-<n>") and MMCSS
/// registration on each helper thread.
class WinWorkerPool final : public engine::IWorkerPool {
public:
    /// Not real-time. Starts `workers` helper threads and returns once every one of them has
    /// finished its start-up (so the MMCSS counters below are final).
    explicit WinWorkerPool(unsigned workers, const WorkerPoolOptions& options = {});
    ~WinWorkerPool() override;
    WinWorkerPool(const WinWorkerPool&) = delete;
    WinWorkerPool& operator=(const WinWorkerPool&) = delete;
    WinWorkerPool(WinWorkerPool&&) = delete;
    WinWorkerPool& operator=(WinWorkerPool&&) = delete;

    [[nodiscard]] unsigned worker_count() const noexcept override;
    void run(engine::IWorkerJob& job) noexcept override;
    [[nodiscard]] bool helpers_idle() const noexcept override;

    /// Helpers whose MMCSS registration succeeded or failed.
    [[nodiscard]] unsigned mmcss_registered() const noexcept;
    [[nodiscard]] unsigned mmcss_failed() const noexcept;
    /// Windows error code of the latest failed registration (0 if none failed).
    [[nodiscard]] unsigned long last_mmcss_error() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace hp::platform::win
