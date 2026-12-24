// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp_rtcheck. The operator-new layer is linked into this test program unless the build
// uses sanitizers; tests that need it are skipped when it is not active.

#include "hp/rtcheck/rtcheck.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace rtc = hp::rtcheck;

namespace {

bool operator_new_layer_active() {
    return (rtc::active_layers() & rtc::kLayerOperatorNew) != 0;
}

// A volatile global keeps the compiler from removing the new/delete pair below.
int* volatile g_sink = nullptr;

void allocate_and_free() {
    g_sink = new int(42);
    delete g_sink;
    g_sink = nullptr;
}

} // namespace

TEST_CASE("kind names are stable", "[rtcheck]") {
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::Alloc), "alloc") == 0);
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::Free), "free") == 0);
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::Lock), "lock") == 0);
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::Wait), "wait") == 0);
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::Sleep), "sleep") == 0);
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::Io), "io") == 0);
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::ThreadCreate), "thread-create") == 0);
    CHECK(std::strcmp(rtc::kind_name(rtc::Kind::Other), "other") == 0);
}

TEST_CASE("real-time scopes nest and restore the previous state", "[rtcheck]") {
    REQUIRE_FALSE(rtc::is_thread_realtime());
    {
        const rtc::ScopedRealtime outer;
        CHECK(rtc::is_thread_realtime());
        {
            const rtc::ScopedRealtime inner;
            CHECK(rtc::is_thread_realtime());
        }
        CHECK(rtc::is_thread_realtime());
        CHECK(rtc::should_report());
        {
            const rtc::ScopedAllowNonRealtime allow;
            CHECK_FALSE(rtc::should_report());
            {
                const rtc::ScopedAllowNonRealtime nested;
                CHECK_FALSE(rtc::should_report());
            }
            CHECK_FALSE(rtc::should_report());
        }
        CHECK(rtc::should_report());
        {
            const rtc::ScopedReportSuppress suppress;
            CHECK_FALSE(rtc::should_report());
        }
    }
    CHECK_FALSE(rtc::is_thread_realtime());
    CHECK_FALSE(rtc::should_report());
}

TEST_CASE("report records only on real-time threads outside allow regions", "[rtcheck]") {
    rtc::reset();
    CHECK_FALSE(rtc::report(rtc::Kind::Other, "outside"));
    bool recorded = false;
    bool allowed = true;
    {
        const rtc::ScopedRealtime realtime;
        recorded = rtc::report(rtc::Kind::Io, "file write");
        const rtc::ScopedAllowNonRealtime allow;
        allowed = rtc::report(rtc::Kind::Io, "allowed write");
    }
    CHECK(recorded);
    CHECK_FALSE(allowed);
    CHECK(rtc::violation_count() == 1);
    CHECK(rtc::violation_count(rtc::Kind::Io) == 1);
    CHECK(rtc::violation_count(rtc::Kind::Alloc) == 0);

    std::array<rtc::Violation, 4> records{};
    REQUIRE(rtc::copy_violations(records.data(), records.size()) == 1);
    CHECK(records[0].kind == rtc::Kind::Io);
    CHECK(std::strcmp(records[0].what, "file write") == 0);
    CHECK(records[0].sequence == 0);
    CHECK(records[0].thread_tag != 0);
    CHECK(rtc::copy_violations(nullptr, 4) == 0);

    rtc::reset();
    CHECK(rtc::violation_count() == 0);
    CHECK(rtc::copy_violations(records.data(), records.size()) == 0);
}

TEST_CASE("violation records are bounded but counters keep counting", "[rtcheck]") {
    rtc::reset();
    constexpr std::size_t kReports = rtc::kRecordCapacity + 5;
    {
        const rtc::ScopedRealtime realtime;
        for (std::size_t i = 0; i < kReports; ++i) {
            (void)rtc::report(rtc::Kind::Wait, "wait");
        }
    }
    CHECK(rtc::violation_count() == kReports);
    std::vector<rtc::Violation> records(kReports);
    CHECK(rtc::copy_violations(records.data(), records.size()) == rtc::kRecordCapacity);
    CHECK(records[rtc::kRecordCapacity - 1].sequence == rtc::kRecordCapacity - 1);
    rtc::reset();
}

TEST_CASE("different threads get different tags", "[rtcheck][threads]") {
    rtc::reset();
    auto report_once = [] {
        const rtc::ScopedRealtime realtime;
        (void)rtc::report(rtc::Kind::Sleep, "sleep");
    };
    std::thread a(report_once);
    a.join();
    std::thread b(report_once);
    b.join();
    std::array<rtc::Violation, 2> records{};
    REQUIRE(rtc::copy_violations(records.data(), records.size()) == 2);
    CHECK(records[0].thread_tag != records[1].thread_tag);
    rtc::reset();
}

TEST_CASE("checked_mutex reports locks on real-time threads only", "[rtcheck]") {
    rtc::reset();
    rtc::checked_mutex mutex;
    {
        const std::lock_guard<rtc::checked_mutex> lock(mutex); // not real-time: not reported
    }
    bool locked = false;
    {
        const rtc::ScopedRealtime realtime;
        {
            const std::lock_guard<rtc::checked_mutex> lock(mutex);
        }
        locked = mutex.try_lock();
        if (locked) {
            mutex.unlock();
        }
    }
    CHECK(locked);
    CHECK(rtc::violation_count(rtc::Kind::Lock) == 2);
    rtc::reset();
}

TEST_CASE("operator new and delete on a real-time thread are reported", "[rtcheck][newdelete]") {
    if (!operator_new_layer_active()) {
        SKIP("the operator-new interception layer is not linked into this build");
    }
    rtc::reset();
    allocate_and_free(); // not real-time: not reported
    CHECK(rtc::violation_count() == 0);
    {
        const rtc::ScopedRealtime realtime;
        allocate_and_free();
    }
    CHECK(rtc::violation_count(rtc::Kind::Alloc) == 1);
    CHECK(rtc::violation_count(rtc::Kind::Free) == 1);
    {
        const rtc::ScopedRealtime realtime;
        const rtc::ScopedAllowNonRealtime allow;
        allocate_and_free();
    }
    CHECK(rtc::violation_count() == 2);
    rtc::reset();
}

TEST_CASE("over-aligned allocations go through the checker and stay aligned", "[rtcheck][newdelete]") {
    if (!operator_new_layer_active()) {
        SKIP("the operator-new interception layer is not linked into this build");
    }
    struct alignas(128) Wide {
        unsigned char bytes[128];
    };
    rtc::reset();
    std::uintptr_t address = 0;
    {
        const rtc::ScopedRealtime realtime;
        Wide* wide = new Wide();
        address = reinterpret_cast<std::uintptr_t>(wide);
        std::memset(wide->bytes, 0xA5, sizeof(wide->bytes));
        delete wide;
    }
    CHECK(address % 128 == 0);
    CHECK(rtc::violation_count(rtc::Kind::Alloc) == 1);
    CHECK(rtc::violation_count(rtc::Kind::Free) == 1);
    rtc::reset();
}

TEST_CASE("std::vector growth on a real-time thread is caught", "[rtcheck][newdelete]") {
    if (!operator_new_layer_active()) {
        SKIP("the operator-new interception layer is not linked into this build");
    }
    rtc::reset();
    std::vector<int> values;
    {
        const rtc::ScopedRealtime realtime;
        values.push_back(1);
    }
    CHECK(rtc::violation_count(rtc::Kind::Alloc) >= 1);
    rtc::reset();
}
