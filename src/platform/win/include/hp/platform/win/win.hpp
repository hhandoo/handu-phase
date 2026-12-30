// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_platform_win: Windows services for the engine.
//
//   QueryPerformanceCounter clock   a ClockSource for hp::timing and xrun detection
//   MmcssScope                      registers a thread with the Multimedia Class Scheduler
//                                   Service (MMCSS) so that it gets audio scheduling priority
//   WinWorkerPool                   an hp::engine::IWorkerPool whose helper threads are named and
//                                   registered with MMCSS
//   processor_topology()            logical processors and cores per efficiency class, and the
//                                   default helper count derived from it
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

// ---- processor topology -------------------------------------------------------------------------

/// Processor counts from GetLogicalProcessorInformationEx(RelationProcessorCore), over all
/// processor groups. On a hybrid processor the cores have different efficiency classes (a higher
/// class is faster and less efficient); on other processors every core is in class 0, so the
/// "performance" counts equal the totals.
struct ProcessorTopology {
    unsigned logical = 0;             ///< all logical processors
    unsigned cores = 0;               ///< all physical cores
    unsigned performance_logical = 0; ///< logical processors of the cores in the highest class
    unsigned performance_cores = 0;   ///< physical cores in the highest class
    unsigned classes = 0;             ///< number of distinct efficiency classes (1: not hybrid)
};

/// Not real-time (allocates). All counts are zero if Windows cannot report the topology.
[[nodiscard]] ProcessorTopology processor_topology();

/// Not real-time. The number of logical processors in the highest-performance efficiency class
/// (all of them on a processor that is not hybrid); std::thread::hardware_concurrency() if the
/// topology is unavailable, and at least 1.
[[nodiscard]] unsigned performance_logical_processors();

/// Upper bound of default_worker_count(), whatever the processor.
inline constexpr unsigned kMaxDefaultWorkers = 15;

/// Not real-time. Default number of render helper threads: one per logical processor of the
/// highest-performance class except the one the audio thread runs on, capped at one per physical
/// core of that class except the audio thread's (so performance_cores - 1 on a processor with
/// simultaneous multithreading), and at kMaxDefaultWorkers. The count is sized to the performance
/// cores only; the helpers are not pinned to them, so Windows may still schedule a helper on an
/// efficiency core or on a sibling of a busy core. Sizing alone keeps the number of real-time
/// threads at most the number of cores that can run them at full speed: a node on an efficiency
/// core runs several times slower than on the audio thread and holds up the block, and a second
/// helper per core adds little throughput for DSP but doubles the chance that a helper holding a
/// node is pre-empted at real-time priority. The 10-minute timing runs of M2.1 on an 8+4-core
/// hybrid processor (20 logical processors) showed 35 deadline misses with 19 helpers and none
/// with 3.
[[nodiscard]] unsigned default_worker_count();

/// Real-time safe. The formula of default_worker_count() for a given topology. If the topology is
/// unavailable (performance_logical == 0), `hardware_threads` (std::thread::hardware_concurrency())
/// is assumed to be two hardware threads per core, so the result is hardware_threads / 2 - 1.
[[nodiscard]] unsigned default_worker_count(const ProcessorTopology& topology, unsigned hardware_threads) noexcept;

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
    using engine::IWorkerPool::run;
    void run(engine::IWorkerJob& job, unsigned max_helpers) noexcept override;
    [[nodiscard]] bool helpers_idle() const noexcept override;

    /// The portable pool underneath, for its statistics (runs, joins, wake-up calls).
    [[nodiscard]] const engine::PortableWorkerPool& portable() const noexcept;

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
