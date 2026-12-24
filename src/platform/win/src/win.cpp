// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/platform/win/win.hpp"

#include <windows.h>

#include <avrt.h>

#include <array>
#include <atomic>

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

void WinWorkerPool::run(engine::IWorkerJob& job) noexcept {
    impl_->pool->run(job);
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
