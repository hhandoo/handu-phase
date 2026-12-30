// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Tests for hp_rt: SPSC ring, MPSC/MPMC queues, fixed pool, epoch reclamation, FTZ/DAZ guard,
// callback gate.

#include "hp/rt/rt.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#if defined(_MSC_VER)
#define HP_TEST_NOINLINE __declspec(noinline)
#else
#define HP_TEST_NOINLINE __attribute__((noinline))
#endif

using hp::rt::EpochDomain;
using hp::rt::EpochGuard;
using hp::rt::FixedPool;
using hp::rt::MpmcQueue;
using hp::rt::MpscQueue;
using hp::rt::RcuPtr;
using hp::rt::SpscRing;

// ---- capacity helper ----------------------------------------------------------------------------

TEST_CASE("checked_capacity_pow2 rounds up and rejects overflow", "[rt]") {
    CHECK(hp::rt::checked_capacity_pow2(0) == 2);
    CHECK(hp::rt::checked_capacity_pow2(1) == 2);
    CHECK(hp::rt::checked_capacity_pow2(2) == 2);
    CHECK(hp::rt::checked_capacity_pow2(3) == 4);
    CHECK(hp::rt::checked_capacity_pow2(1000) == 1024);
    constexpr std::size_t kTop = std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1);
    CHECK(hp::rt::checked_capacity_pow2(kTop) == kTop);
    CHECK_THROWS_AS(hp::rt::checked_capacity_pow2(kTop + 1), std::length_error);
}

// ---- SpscRing -----------------------------------------------------------------------------------

TEST_CASE("SpscRing is FIFO and reports full and empty", "[rt][spsc]") {
    SpscRing<int> ring(5);
    REQUIRE(ring.capacity() == 8);
    CHECK(ring.empty_approx());
    int out = -1;
    CHECK_FALSE(ring.try_pop(out));
    for (int i = 0; i < 8; ++i) {
        REQUIRE(ring.try_push(i));
    }
    CHECK_FALSE(ring.try_push(99));
    CHECK(ring.size_approx() == 8);
    for (int i = 0; i < 8; ++i) {
        REQUIRE(ring.try_pop(out));
        CHECK(out == i);
    }
    CHECK_FALSE(ring.try_pop(out));
    // Wrap around many times.
    for (int i = 0; i < 1000; ++i) {
        REQUIRE(ring.try_push(i));
        REQUIRE(ring.try_pop(out));
        REQUIRE(out == i);
    }
}

TEST_CASE("SpscRing moves values and leaves the source untouched when full", "[rt][spsc]") {
    SpscRing<std::unique_ptr<int>> ring(2);
    REQUIRE(ring.try_push(std::make_unique<int>(1)));
    REQUIRE(ring.try_push(std::make_unique<int>(2)));
    auto extra = std::make_unique<int>(3);
    CHECK_FALSE(ring.try_push(std::move(extra)));
    REQUIRE(extra != nullptr); // NOLINT(bugprone-use-after-move): the failed push must not move
    CHECK(*extra == 3);
    std::unique_ptr<int> out;
    REQUIRE(ring.try_pop(out));
    CHECK(*out == 1);
}

TEST_CASE("SpscRing transfers a long sequence between two threads in order", "[rt][spsc][threads]") {
    constexpr std::uint64_t kCount = 1'000'000;
    SpscRing<std::uint64_t> ring(256);
    std::thread producer([&] {
        for (std::uint64_t i = 1; i <= kCount;) {
            if (ring.try_push(i)) {
                ++i;
            } else {
                hp::rt::cpu_relax();
            }
        }
    });
    std::uint64_t expected = 1;
    bool in_order = true;
    while (expected <= kCount) {
        std::uint64_t value = 0;
        if (ring.try_pop(value)) {
            in_order = in_order && value == expected;
            ++expected;
        } else {
            hp::rt::cpu_relax();
        }
    }
    producer.join();
    CHECK(in_order);
    CHECK(ring.empty_approx());
}

// ---- MpscQueue / MpmcQueue ----------------------------------------------------------------------

TEST_CASE("MpscQueue single-threaded behaviour", "[rt][mpsc]") {
    MpscQueue<int> queue(3);
    REQUIRE(queue.capacity() == 4);
    int out = 0;
    CHECK_FALSE(queue.try_pop(out));
    for (int i = 0; i < 4; ++i) {
        REQUIRE(queue.try_push(i));
    }
    CHECK_FALSE(queue.try_push(4));
    CHECK(queue.size_approx() == 4);
    for (int i = 0; i < 4; ++i) {
        REQUIRE(queue.try_pop(out));
        CHECK(out == i);
    }
    CHECK_FALSE(queue.try_pop(out));
}

TEST_CASE("MpscQueue delivers every item once and keeps per-producer order", "[rt][mpsc][threads]") {
    constexpr unsigned kProducers = 4;
    constexpr std::uint32_t kPerProducer = 100'000;
    MpscQueue<std::uint64_t> queue(1024);
    std::atomic<bool> go{false};
    std::vector<std::thread> producers;
    for (unsigned p = 0; p < kProducers; ++p) {
        producers.emplace_back([&, p] {
            while (!go.load(std::memory_order_acquire)) {
                hp::rt::cpu_relax();
            }
            for (std::uint32_t i = 0; i < kPerProducer;) {
                if (queue.try_push((std::uint64_t{p} << 32) | i)) {
                    ++i;
                } else {
                    hp::rt::cpu_relax();
                }
            }
        });
    }
    go.store(true, std::memory_order_release);
    std::vector<std::uint32_t> next(kProducers, 0);
    bool ordered = true;
    std::uint64_t received = 0;
    while (received < std::uint64_t{kProducers} * kPerProducer) {
        std::uint64_t value = 0;
        if (queue.try_pop(value)) {
            const auto p = static_cast<unsigned>(value >> 32);
            const auto i = static_cast<std::uint32_t>(value & 0xFFFF'FFFFu);
            ordered = ordered && p < kProducers && i == next[p];
            if (p < kProducers) {
                next[p] = i + 1;
            }
            ++received;
        } else {
            hp::rt::cpu_relax();
        }
    }
    for (std::thread& t : producers) {
        t.join();
    }
    CHECK(ordered);
    for (unsigned p = 0; p < kProducers; ++p) {
        CHECK(next[p] == kPerProducer);
    }
}

TEST_CASE("MpmcQueue with several consumers loses and duplicates nothing", "[rt][mpmc][threads]") {
    constexpr unsigned kThreads = 3;
    constexpr std::uint64_t kPerProducer = 50'000;
    MpmcQueue<std::uint64_t> queue(64);
    std::atomic<std::uint64_t> sum{0};
    std::atomic<std::uint64_t> popped{0};
    const std::uint64_t total = kThreads * kPerProducer;
    std::vector<std::thread> threads;
    for (unsigned p = 0; p < kThreads; ++p) {
        threads.emplace_back([&, p] {
            for (std::uint64_t i = 0; i < kPerProducer;) {
                if (queue.try_push(p * kPerProducer + i + 1)) {
                    ++i;
                } else {
                    hp::rt::cpu_relax();
                }
            }
        });
        threads.emplace_back([&] {
            std::uint64_t value = 0;
            while (popped.load(std::memory_order_relaxed) < total) {
                if (queue.try_pop(value)) {
                    sum.fetch_add(value, std::memory_order_relaxed);
                    popped.fetch_add(1, std::memory_order_relaxed);
                } else {
                    hp::rt::cpu_relax();
                }
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    CHECK(popped.load() == total);
    CHECK(sum.load() == total * (total + 1) / 2);
}

// ---- FixedPool ----------------------------------------------------------------------------------

namespace {

struct Tracked {
    static inline std::atomic<int> alive{0};
    explicit Tracked(int v) noexcept : value(v) { alive.fetch_add(1); }
    ~Tracked() { alive.fetch_sub(1); }
    Tracked(const Tracked&) = delete;
    Tracked& operator=(const Tracked&) = delete;
    Tracked(Tracked&&) = delete;
    Tracked& operator=(Tracked&&) = delete;
    int value;
};

struct alignas(64) OverAligned {
    unsigned char bytes[64];
};

struct ThrowsOnConstruct {
    explicit ThrowsOnConstruct(bool do_throw) {
        if (do_throw) {
            throw std::runtime_error("construction failed");
        }
    }
};

} // namespace

TEST_CASE("FixedPool hands out exactly capacity slots", "[rt][pool]") {
    FixedPool<Tracked> pool(3);
    CHECK(pool.capacity() == 3);
    Tracked* a = pool.create(1);
    Tracked* b = pool.create(2);
    Tracked* c = pool.create(3);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(c != nullptr);
    CHECK(pool.create(4) == nullptr);
    CHECK(pool.in_use() == 3);
    CHECK(Tracked::alive.load() == 3);
    CHECK(pool.owns(b));
    int outside = 0;
    CHECK_FALSE(pool.owns(&outside));
    CHECK_FALSE(pool.owns(reinterpret_cast<unsigned char*>(b) + 1));
    pool.destroy(b);
    CHECK(Tracked::alive.load() == 2);
    Tracked* d = pool.create(5);
    CHECK(d == b); // the freed slot is reused
    CHECK(d->value == 5);
    pool.destroy(a);
    pool.destroy(c);
    pool.destroy(d);
    pool.destroy(nullptr);
    CHECK(pool.in_use() == 0);
    CHECK(Tracked::alive.load() == 0);
}

TEST_CASE("FixedPool respects alignment, zero capacity and throwing constructors", "[rt][pool]") {
    FixedPool<OverAligned> aligned(4);
    for (int i = 0; i < 4; ++i) {
        void* slot = aligned.allocate();
        REQUIRE(slot != nullptr);
        CHECK(reinterpret_cast<std::uintptr_t>(slot) % 64 == 0);
    }
    CHECK(aligned.allocate() == nullptr);

    FixedPool<int> empty(0);
    CHECK(empty.allocate() == nullptr);
    CHECK(empty.in_use() == 0);

    FixedPool<ThrowsOnConstruct> throwing(1);
    CHECK_THROWS_AS(throwing.create(true), std::runtime_error);
    CHECK(throwing.in_use() == 0); // the slot went back to the pool
    ThrowsOnConstruct* ok = throwing.create(false);
    CHECK(ok != nullptr);
    throwing.destroy(ok);
}

TEST_CASE("FixedPool survives concurrent allocate and deallocate", "[rt][pool][threads]") {
    constexpr std::uint32_t kCapacity = 64;
    constexpr unsigned kThreads = 4;
    constexpr int kRounds = 20'000;
    FixedPool<std::uint64_t> pool(kCapacity);
    std::atomic<bool> corrupted{false};
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            std::vector<std::uint64_t*> held;
            held.reserve(kCapacity);
            for (int round = 0; round < kRounds; ++round) {
                for (int k = 0; k < 8; ++k) {
                    if (std::uint64_t* p = pool.create(std::uint64_t{t} * 1'000'000u + std::uint64_t(round))) {
                        held.push_back(p);
                    }
                }
                for (std::uint64_t* p : held) {
                    if (*p / 1'000'000u != t) {
                        corrupted.store(true); // a slot was handed to two threads at once
                    }
                    pool.destroy(p);
                }
                held.clear();
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    CHECK_FALSE(corrupted.load());
    CHECK(pool.in_use() == 0);
    // Every slot is free again and distinct.
    std::set<void*> slots;
    for (std::uint32_t i = 0; i < kCapacity; ++i) {
        void* p = pool.allocate();
        REQUIRE(p != nullptr);
        slots.insert(p);
    }
    CHECK(slots.size() == kCapacity);
    CHECK(pool.allocate() == nullptr);
    for (void* p : slots) {
        pool.deallocate(p);
    }
}

// ---- EpochDomain / RcuPtr -----------------------------------------------------------------------

namespace {

struct Payload {
    static inline std::atomic<int> alive{0};
    static constexpr std::uint64_t kMagic = 0x5AFE'C0DE'5AFE'C0DEull;
    explicit Payload(std::uint64_t v) noexcept : value(v) { alive.fetch_add(1); }
    ~Payload() {
        magic = 0;
        alive.fetch_sub(1);
    }
    Payload(const Payload&) = delete;
    Payload& operator=(const Payload&) = delete;
    Payload(Payload&&) = delete;
    Payload& operator=(Payload&&) = delete;
    std::uint64_t magic = kMagic;
    std::uint64_t value;
};

} // namespace

TEST_CASE("EpochDomain keeps retired objects while a reader is inside", "[rt][epoch]") {
    EpochDomain domain;
    const auto reader = domain.register_reader();
    REQUIRE(reader.valid());
    {
        RcuPtr<Payload> ptr(domain);
        ptr.publish(std::make_unique<Payload>(1));
        CHECK(domain.pending() == 0); // publishing over null retires nothing

        domain.enter(reader);
        const Payload* seen = ptr.load();
        REQUIRE(seen != nullptr);
        ptr.publish(std::make_unique<Payload>(2));
        CHECK(domain.pending() == 1);
        CHECK(domain.reclaim() == 0); // the reader may still use `seen`
        CHECK(seen->magic == Payload::kMagic);
        CHECK(seen->value == 1);
        domain.exit(reader);

        CHECK(domain.reclaim() == 1);
        CHECK(domain.pending() == 0);
        CHECK(Payload::alive.load() == 1);

        // A reader that enters after the swap does not hold back reclamation of the old object.
        {
            const EpochGuard guard(domain, reader);
            ptr.publish(std::make_unique<Payload>(3));
            CHECK(domain.reclaim() == 0); // entered before this retire
        }
        {
            const EpochGuard guard(domain, reader);
            CHECK(domain.reclaim() == 1); // entered after the retire: cannot hold the old object
            CHECK(ptr.load()->value == 3);
        }
    }
    CHECK(Payload::alive.load() == 0);
    domain.unregister_reader(reader);
}

TEST_CASE("EpochDomain reader slots are limited and reusable", "[rt][epoch]") {
    EpochDomain domain;
    std::vector<EpochDomain::ReaderSlot> slots;
    for (std::size_t i = 0; i < EpochDomain::kMaxReaders; ++i) {
        slots.push_back(domain.register_reader());
        REQUIRE(slots.back().valid());
    }
    CHECK_FALSE(domain.register_reader().valid());
    domain.unregister_reader(slots[5]);
    const auto again = domain.register_reader();
    CHECK(again.valid());
    CHECK(again.index() == slots[5].index());
    domain.unregister_reader(EpochDomain::ReaderSlot{}); // invalid slot: ignored
}

TEST_CASE("EpochDomain frees pending objects on destruction", "[rt][epoch]") {
    {
        EpochDomain domain;
        const auto reader = domain.register_reader();
        domain.enter(reader);
        domain.retire(new Payload(7));
        domain.retire(static_cast<Payload*>(nullptr));
        CHECK(domain.pending() == 1);
        domain.exit(reader);
    }
    CHECK(Payload::alive.load() == 0);
}

TEST_CASE("RcuPtr readers never see a freed object under concurrent publishing", "[rt][epoch][threads]") {
    EpochDomain domain(8);
    constexpr unsigned kReaders = 3;
    constexpr std::uint64_t kPublishes = 20'000;
    {
        RcuPtr<Payload> ptr(domain);
        ptr.publish(std::make_unique<Payload>(0));
        std::atomic<bool> stop{false};
        std::atomic<bool> bad{false};
        std::atomic<std::uint64_t> reads{0};
        std::atomic<unsigned> running{0};
        std::vector<std::thread> readers;
        for (unsigned r = 0; r < kReaders; ++r) {
            readers.emplace_back([&] {
                const auto slot = domain.register_reader();
                if (!slot.valid()) {
                    bad.store(true);
                    return;
                }
                std::uint64_t last = 0;
                running.fetch_add(1);
                while (!stop.load(std::memory_order_acquire)) {
                    const EpochGuard guard(domain, slot);
                    const Payload* p = ptr.load();
                    // Values only grow; a freed object has its magic cleared.
                    if (p == nullptr || p->magic != Payload::kMagic || p->value < last) {
                        bad.store(true);
                    } else {
                        last = p->value;
                    }
                    reads.fetch_add(1, std::memory_order_relaxed);
                }
                domain.unregister_reader(slot);
            });
        }
        // Overlap is the point of the test: start publishing once every reader runs, and keep
        // going until the readers have made a fair number of reads.
        while (running.load() < kReaders && !bad.load()) {
            std::this_thread::yield();
        }
        for (std::uint64_t i = 1; i <= kPublishes || reads.load(std::memory_order_relaxed) < 100'000; ++i) {
            ptr.publish(std::make_unique<Payload>(i));
            if (i % 16 == 0) {
                (void)domain.reclaim();
            }
        }
        stop.store(true, std::memory_order_release);
        for (std::thread& t : readers) {
            t.join();
        }
        CHECK_FALSE(bad.load());
        CHECK(reads.load() >= 100'000);
        (void)domain.reclaim();
        CHECK(domain.pending() == 0);
        CHECK(Payload::alive.load() == 1);
    }
    CHECK(Payload::alive.load() == 0);
}

// ---- FTZ / DAZ ----------------------------------------------------------------------------------

namespace {

// Out-of-line arithmetic on volatile operands: the operations happen at run time, inside the
// floating-point state the caller set up.
HP_TEST_NOINLINE float multiply(float a, float b) {
    volatile float x = a;
    volatile float y = b;
    return x * y;
}

HP_TEST_NOINLINE float add(float a, float b) {
    volatile float x = a;
    volatile float y = b;
    return x + y;
}

#if defined(HP_RT_ARCH_X86)
constexpr std::uint32_t kRoundingBits = 0x6000u; // MXCSR RC field
#else
constexpr std::uint32_t kRoundingBits = 0x00C0'0000u; // FPCR RMode field
#endif

} // namespace

TEST_CASE("ScopedFlushDenormals flushes denormal results and inputs, then restores", "[rt][fpenv]") {
    if (!hp::rt::fp_flush_supported) {
        SKIP("flush-to-zero control is not available on this target");
    }
    const hp::rt::FpState before = hp::rt::fp_state_get();
    // Start from a state with flushing off so that the effect is observable.
    hp::rt::fp_state_set(hp::rt::fp_without_flush(before));

    const float smallest_normal = std::numeric_limits<float>::min();
    const float denormal = std::bit_cast<float>(std::uint32_t{1}); // smallest positive denormal

    CHECK_FALSE(hp::rt::fp_flush_active());
    CHECK(multiply(smallest_normal, 0.5f) != 0.0f); // gradual underflow
    CHECK(add(denormal, smallest_normal) != smallest_normal);
    {
        const hp::rt::ScopedFlushDenormals flush;
        CHECK(hp::rt::fp_flush_active());
        CHECK(multiply(smallest_normal, 0.5f) == 0.0f);    // FTZ: denormal result becomes zero
        CHECK(add(denormal, smallest_normal) == smallest_normal); // DAZ: denormal input reads as zero
    }
    CHECK_FALSE(hp::rt::fp_flush_active());
    CHECK(multiply(smallest_normal, 0.5f) != 0.0f);

    hp::rt::fp_state_set(before);
}

TEST_CASE("ScopedFlushDenormals restores the complete control register", "[rt][fpenv]") {
    if (!hp::rt::fp_flush_supported) {
        SKIP("flush-to-zero control is not available on this target");
    }
    const hp::rt::FpState before = hp::rt::fp_state_get();
    {
        const hp::rt::ScopedFlushDenormals flush;
        CHECK(hp::rt::fp_control_equal(flush.saved(), before));
        // Code inside the scope changes the rounding mode as well.
        hp::rt::fp_state_set(hp::rt::FpState{hp::rt::fp_state_get().bits | kRoundingBits});
        CHECK_FALSE(hp::rt::fp_control_equal(hp::rt::fp_state_get(), before));
    }
    CHECK(hp::rt::fp_control_equal(hp::rt::fp_state_get(), before));
}

TEST_CASE("FpGuard detects and repairs a changed control state", "[rt][fpenv]") {
    if (!hp::rt::fp_flush_supported) {
        SKIP("flush-to-zero control is not available on this target");
    }
    const hp::rt::FpState before = hp::rt::fp_state_get();
    {
        hp::rt::FpGuard guard;
        CHECK_FALSE(guard.restore());
        CHECK_FALSE(guard.changed());
        hp::rt::fp_state_set(hp::rt::FpState{before.bits ^ hp::rt::kFpFlushToZero});
        CHECK(guard.restore());
        CHECK(guard.changed());
        CHECK(hp::rt::fp_control_equal(hp::rt::fp_state_get(), before));
        hp::rt::fp_state_set(hp::rt::FpState{before.bits | kRoundingBits});
    }
    CHECK(hp::rt::fp_control_equal(hp::rt::fp_state_get(), before)); // destructor restored it
    CHECK(hp::rt::fp_control_equal(hp::rt::fp_with_flush(before), hp::rt::FpState{before.bits | hp::rt::kFpFlushMask}));
}

// ---- CallbackGate -------------------------------------------------------------------------------

TEST_CASE("CallbackGate refuses callers once closed", "[rt][gate]") {
    hp::rt::CallbackGate gate;
    CHECK_FALSE(gate.closed());
    REQUIRE(gate.enter());
    gate.leave();
    gate.close();
    CHECK(gate.closed());
    CHECK_FALSE(gate.enter());
    gate.close(); // a second close returns at once
}

TEST_CASE("CallbackGate close waits for a caller that is inside", "[rt][gate][threads]") {
    hp::rt::CallbackGate gate;
    std::atomic<bool> inside{false};
    std::atomic<bool> may_leave{false};
    std::atomic<bool> closed{false};
    std::atomic<bool> closed_while_inside{false};
    REQUIRE(gate.enter()); // held on behalf of the caller thread below
    std::thread caller([&] {
        inside.store(true, std::memory_order_release);
        while (!may_leave.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        // close() is running on the other thread but must not have returned yet.
        closed_while_inside.store(closed.load(std::memory_order_acquire), std::memory_order_relaxed);
        gate.leave();
    });
    while (!inside.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::thread closer([&] {
        gate.close();
        closed.store(true, std::memory_order_release);
    });
    while (!gate.closed()) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_FALSE(closed.load(std::memory_order_acquire));
    may_leave.store(true, std::memory_order_release);
    caller.join();
    closer.join();
    CHECK_FALSE(closed_while_inside.load());
    CHECK(closed.load());
    CHECK_FALSE(gate.enter());
}

TEST_CASE("CallbackGate: the owner can be destroyed as soon as close returns", "[rt][gate][threads]") {
    // Notifier threads use a heap object through the gate while the owner closes the gate and
    // frees the object. Under a sanitizer, any use after close() is reported.
    for (int round = 0; round < 50; ++round) {
        hp::rt::CallbackGate gate;
        auto* owner = new std::atomic<std::uint64_t>(0);
        std::atomic<bool> go{false};
        std::vector<std::thread> notifiers;
        for (int t = 0; t < 3; ++t) {
            notifiers.emplace_back([&gate, &go, owner] {
                while (!go.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (int i = 0; i < 2000; ++i) {
                    if (!gate.enter()) {
                        return;
                    }
                    owner->fetch_add(1, std::memory_order_relaxed);
                    gate.leave();
                }
            });
        }
        go.store(true, std::memory_order_release);
        std::this_thread::yield();
        gate.close();
        delete owner;
        for (std::thread& t : notifiers) {
            t.join();
        }
    }
    SUCCEED();
}
