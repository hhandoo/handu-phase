// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/platform/win/win.hpp"

#include <windows.h>

#include <avrt.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <thread>
#include <vector>

namespace hp::platform::win {

// ---- clock --------------------------------------------------------------------------------------

std::uint64_t qpc_now() noexcept {
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value); // cannot fail on Windows XP and later
    return static_cast<std::uint64_t>(value.QuadPart);
}

std::uint64_t qpc_frequency() noexcept {
    static const std::uint64_t frequency = [] {
        LARGE_INTEGER value;
        QueryPerformanceFrequency(&value);
        return static_cast<std::uint64_t>(value.QuadPart);
    }();
    return frequency;
}

namespace {

std::uint64_t qpc_now_for_clock(void*) noexcept {
    return qpc_now();
}

} // namespace

timing::ClockSource qpc_clock_source() noexcept {
    return timing::ClockSource{&qpc_now_for_clock, nullptr, qpc_frequency()};
}

// ---- MMCSS --------------------------------------------------------------------------------------

MmcssScope::MmcssScope(const wchar_t* task, bool raise_priority) noexcept {
    DWORD index = 0;
    HANDLE handle = AvSetMmThreadCharacteristicsW(task, &index);
    if (handle == nullptr) {
        error_ = GetLastError();
        return;
    }
    handle_ = handle;
    task_index_ = index;
    if (raise_priority) {
        (void)AvSetMmThreadPriority(handle, AVRT_PRIORITY_HIGH);
    }
}

MmcssScope::~MmcssScope() {
    if (handle_ != nullptr) {
        (void)AvRevertMmThreadCharacteristics(static_cast<HANDLE>(handle_));
    }
}

void set_thread_name(const wchar_t* name) noexcept {
    (void)SetThreadDescription(GetCurrentThread(), name);
}

// ---- processor topology -------------------------------------------------------------------------

ProcessorTopology processor_topology() {
    ProcessorTopology topology;
    DWORD length = 0;
    if (GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &length) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || length == 0) {
        return topology;
    }
    std::vector<std::byte> buffer(length);
    auto* first = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, first, &length)) {
        return topology;
    }
    struct Core {
        BYTE efficiency_class;
        unsigned logical;
    };
    std::vector<Core> cores;
    for (DWORD offset = 0; offset + sizeof(DWORD) * 2 <= length;) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        if (info->Size == 0 || offset + info->Size > length) {
            break;
        }
        if (info->Relationship == RelationProcessorCore) {
            const PROCESSOR_RELATIONSHIP& core = info->Processor;
            unsigned logical = 0;
            for (WORD g = 0; g < core.GroupCount; ++g) {
                logical += static_cast<unsigned>(std::popcount(static_cast<std::uint64_t>(core.GroupMask[g].Mask)));
            }
            cores.push_back(Core{core.EfficiencyClass, logical});
        }
        offset += info->Size;
    }
    if (cores.empty()) {
        return topology;
    }
    BYTE highest = 0;
    std::array<bool, 256> seen{};
    for (const Core& core : cores) {
        highest = core.efficiency_class > highest ? core.efficiency_class : highest;
        if (!seen[core.efficiency_class]) {
            seen[core.efficiency_class] = true;
            ++topology.classes;
        }
    }
    for (const Core& core : cores) {
        ++topology.cores;
        topology.logical += core.logical;
        if (core.efficiency_class == highest) {
            ++topology.performance_cores;
            topology.performance_logical += core.logical;
        }
    }
    return topology;
}

unsigned performance_logical_processors() {
    const ProcessorTopology topology = processor_topology();
    if (topology.performance_logical != 0) {
        return topology.performance_logical;
    }
    const unsigned hw = std::thread::hardware_concurrency();
    return hw != 0 ? hw : 1;
}

unsigned default_worker_count(const ProcessorTopology& topology, unsigned hardware_threads) noexcept {
    unsigned logical = topology.performance_logical;
    unsigned cores = topology.performance_cores;
    if (logical == 0) {
        // Unknown topology: assume simultaneous multithreading rather than one helper per
        // hardware thread, which is what caused the misses of M2.1.
        logical = hardware_threads;
        cores = hardware_threads / 2;
    }
    const unsigned threads = logical < cores ? logical : cores;
    const unsigned helpers = threads > 1 ? threads - 1 : 0;
    return helpers < kMaxDefaultWorkers ? helpers : kMaxDefaultWorkers;
}

unsigned default_worker_count() {
    return default_worker_count(processor_topology(), std::thread::hardware_concurrency());
}

// ---- worker pool --------------------------------------------------------------------------------

namespace {

thread_local HANDLE t_mmcss_handle = nullptr;

/// Writes "hp-worker-<index>" into `out` without any formatting library.
void worker_name(unsigned index, std::array<wchar_t, 32>& out) noexcept {
    constexpr wchar_t kPrefix[] = L"hp-worker-";
    std::size_t length = 0;
    for (const wchar_t ch : kPrefix) {
        if (ch == L'\0') {
            break;
        }
        out[length++] = ch;
    }
    std::array<wchar_t, 12> digits{};
    std::size_t count = 0;
    do {
        digits[count++] = static_cast<wchar_t>(L'0' + static_cast<wchar_t>(index % 10));
        index /= 10;
    } while (index != 0 && count < digits.size());
    while (count != 0 && length + 1 < out.size()) {
        out[length++] = digits[--count];
    }
    out[length] = L'\0';
}

} // namespace

struct WinWorkerPool::Impl {
    WorkerPoolOptions options;
    std::atomic<unsigned> started{0};
    std::atomic<unsigned> registered{0};
    std::atomic<unsigned> failed{0};
    std::atomic<unsigned long> last_error{0};
    std::unique_ptr<engine::PortableWorkerPool> pool;

    static void on_start(unsigned index, void* user) noexcept {
        auto* self = static_cast<Impl*>(user);
        std::array<wchar_t, 32> name{};
        worker_name(index, name);
        set_thread_name(name.data());
        if (self->options.mmcss) {
            DWORD task_index = 0;
            HANDLE handle = AvSetMmThreadCharacteristicsW(self->options.mmcss_task, &task_index);
            if (handle != nullptr) {
                (void)AvSetMmThreadPriority(handle, AVRT_PRIORITY_HIGH);
                t_mmcss_handle = handle;
                self->registered.fetch_add(1, std::memory_order_relaxed);
            } else {
                self->last_error.store(GetLastError(), std::memory_order_relaxed);
                self->failed.fetch_add(1, std::memory_order_relaxed);
            }
        }
        self->started.fetch_add(1, std::memory_order_release);
        self->started.notify_all();
    }

    static void on_stop(unsigned, void*) noexcept {
        if (t_mmcss_handle != nullptr) {
            (void)AvRevertMmThreadCharacteristics(t_mmcss_handle);
            t_mmcss_handle = nullptr;
        }
    }
};

WinWorkerPool::WinWorkerPool(unsigned workers, const WorkerPoolOptions& options) : impl_(std::make_unique<Impl>()) {
    impl_->options = options;
    engine::WorkerHooks hooks;
    hooks.on_start = &Impl::on_start;
    hooks.on_stop = &Impl::on_stop;
    hooks.user = impl_.get();
    impl_->pool = std::make_unique<engine::PortableWorkerPool>(workers, hooks, options.spin_iterations);
    for (unsigned seen = impl_->started.load(std::memory_order_acquire); seen < workers;
         seen = impl_->started.load(std::memory_order_acquire)) {
        impl_->started.wait(seen, std::memory_order_acquire);
    }
}

WinWorkerPool::~WinWorkerPool() = default;

unsigned WinWorkerPool::worker_count() const noexcept {
    return impl_->pool->worker_count();
}

void WinWorkerPool::run(engine::IWorkerJob& job, unsigned max_helpers) noexcept {
    impl_->pool->run(job, max_helpers);
}

const engine::PortableWorkerPool& WinWorkerPool::portable() const noexcept {
    return *impl_->pool;
}

bool WinWorkerPool::helpers_idle() const noexcept {
    return impl_->pool->helpers_idle();
}

unsigned WinWorkerPool::mmcss_registered() const noexcept {
    return impl_->registered.load(std::memory_order_relaxed);
}

unsigned WinWorkerPool::mmcss_failed() const noexcept {
    return impl_->failed.load(std::memory_order_relaxed);
}

unsigned long WinWorkerPool::last_mmcss_error() const noexcept {
    return impl_->last_error.load(std::memory_order_relaxed);
}

} // namespace hp::platform::win
