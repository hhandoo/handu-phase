// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/rtcheck/rtcheck.hpp"

#include <atomic>
#include <cstdlib>

namespace hp::rtcheck {
namespace {

// Thread-local plain values with constant initialisation: reading them needs no dynamic TLS
// initialisation, so it is safe from inside operator new and during thread start-up and exit.
thread_local bool t_realtime = false;
thread_local int t_allow_depth = 0;
thread_local int t_suppress_depth = 0;
thread_local std::uint32_t t_tag = 0;

struct Record {
    std::atomic<bool> ready{false};
    Violation value{};
};

std::atomic<std::uint32_t> g_next_tag{1};
std::atomic<std::uint64_t> g_total{0};
std::array<std::atomic<std::uint64_t>, kKindCount> g_by_kind{};
std::atomic<std::uint64_t> g_next_record{0};
std::array<Record, kRecordCapacity> g_records{};
std::atomic<Mode> g_mode{Mode::Count};
std::atomic<std::uint32_t> g_layers{0};

static_assert(static_cast<std::size_t>(Kind::Other) + 1 == kKindCount, "kKindCount must match Kind");

} // namespace

std::string_view library_name() noexcept {
    return "hp_rtcheck";
}

const char* kind_name(Kind kind) noexcept {
    switch (kind) {
    case Kind::Alloc:
        return "alloc";
    case Kind::Free:
        return "free";
    case Kind::Lock:
        return "lock";
    case Kind::Wait:
        return "wait";
    case Kind::Sleep:
        return "sleep";
    case Kind::Io:
        return "io";
    case Kind::ThreadCreate:
        return "thread-create";
    case Kind::Other:
        return "other";
    }
    return "unknown";
}

void set_thread_realtime(bool realtime) noexcept {
    t_realtime = realtime;
}

bool is_thread_realtime() noexcept {
    return t_realtime;
}

ScopedRealtime::ScopedRealtime() noexcept : previous_(t_realtime) {
    t_realtime = true;
}

ScopedRealtime::~ScopedRealtime() {
    t_realtime = previous_;
}

ScopedAllowNonRealtime::ScopedAllowNonRealtime() noexcept {
    ++t_allow_depth;
}

ScopedAllowNonRealtime::~ScopedAllowNonRealtime() {
    --t_allow_depth;
}

ScopedReportSuppress::ScopedReportSuppress() noexcept {
    ++t_suppress_depth;
}

ScopedReportSuppress::~ScopedReportSuppress() {
    --t_suppress_depth;
}

bool should_report() noexcept {
    return t_realtime && t_allow_depth == 0 && t_suppress_depth == 0;
}

bool report(Kind kind, const char* what) noexcept {
    if (!should_report()) {
        return false;
    }
    // Nothing below may report again on this thread, including the abort path.
    const ScopedReportSuppress suppress;
    if (t_tag == 0) {
        t_tag = g_next_tag.fetch_add(1, std::memory_order_relaxed);
    }
    const auto kind_index = static_cast<std::size_t>(kind);
    const std::uint64_t sequence = g_total.fetch_add(1, std::memory_order_relaxed);
    if (kind_index < kKindCount) {
        g_by_kind[kind_index].fetch_add(1, std::memory_order_relaxed);
    }
    const std::uint64_t slot = g_next_record.fetch_add(1, std::memory_order_relaxed);
    if (slot < kRecordCapacity) {
        Record& record = g_records[static_cast<std::size_t>(slot)];
        record.value = Violation{kind, what != nullptr ? what : "", sequence, t_tag};
        record.ready.store(true, std::memory_order_release);
    }
    if (g_mode.load(std::memory_order_relaxed) == Mode::Abort) {
        std::abort();
    }
    return true;
}

void set_mode(Mode new_mode) noexcept {
    g_mode.store(new_mode, std::memory_order_relaxed);
}

Mode mode() noexcept {
    return g_mode.load(std::memory_order_relaxed);
}

std::uint64_t violation_count() noexcept {
    return g_total.load(std::memory_order_relaxed);
}

std::uint64_t violation_count(Kind kind) noexcept {
    const auto kind_index = static_cast<std::size_t>(kind);
    return kind_index < kKindCount ? g_by_kind[kind_index].load(std::memory_order_relaxed) : 0;
}

std::size_t copy_violations(Violation* out, std::size_t max) noexcept {
    if (out == nullptr) {
        return 0;
    }
    std::uint64_t claimed = g_next_record.load(std::memory_order_acquire);
    if (claimed > kRecordCapacity) {
        claimed = kRecordCapacity;
    }
    std::size_t copied = 0;
    for (std::size_t i = 0; i < claimed && copied < max; ++i) {
        const Record& record = g_records[i];
        if (record.ready.load(std::memory_order_acquire)) {
            out[copied++] = record.value;
        }
    }
    return copied;
}

void reset() noexcept {
    for (Record& record : g_records) {
        record.ready.store(false, std::memory_order_relaxed);
    }
    for (auto& counter : g_by_kind) {
        counter.store(0, std::memory_order_relaxed);
    }
    g_total.store(0, std::memory_order_relaxed);
    g_next_record.store(0, std::memory_order_release);
}

void mark_layer_active(std::uint32_t layers) noexcept {
    g_layers.fetch_or(layers, std::memory_order_relaxed);
}

void mark_layer_inactive(std::uint32_t layers) noexcept {
    g_layers.fetch_and(~layers, std::memory_order_relaxed);
}

std::uint32_t active_layers() noexcept {
    return g_layers.load(std::memory_order_relaxed);
}

} // namespace hp::rtcheck
