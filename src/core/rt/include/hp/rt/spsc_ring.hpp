// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: bounded single-producer, single-consumer ring buffer.
//
// One thread may push and one (other) thread may pop at the same time. Both sides are wait-free:
// each operation finishes in a bounded number of steps whatever the other side is doing. Storage
// is allocated once by the constructor; try_push() and try_pop() never allocate, lock or throw.
// A full ring makes try_push() return false, so the caller can count the overflow instead of
// waiting.

#pragma once

#include "hp/rt/cpu.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace hp::rt {

HP_RT_PADDING_WARNING_PUSH

template <class T>
class SpscRing {
    static_assert(std::is_default_constructible_v<T>, "SpscRing<T>: T must be default constructible");
    static_assert(std::is_nothrow_move_assignable_v<T>, "SpscRing<T>: T must be nothrow move assignable");

public:
    /// Allocates room for at least `min_capacity` elements (rounded up to a power of two).
    /// Not real-time safe: call it during set-up.
    explicit SpscRing(std::size_t min_capacity)
        : mask_(checked_capacity_pow2(min_capacity) - 1), slots_(std::make_unique<T[]>(mask_ + 1)) {}

    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;
    SpscRing(SpscRing&&) = delete;
    SpscRing& operator=(SpscRing&&) = delete;
    ~SpscRing() = default;

    [[nodiscard]] std::size_t capacity() const noexcept { return mask_ + 1; }

    /// Producer only. Returns false if the ring is full.
    bool try_push(const T& value) noexcept
        requires std::is_nothrow_copy_assignable_v<T>
    {
        return emplace_with([&](T& slot) noexcept { slot = value; });
    }

    /// Producer only. Returns false (and leaves `value` untouched) if the ring is full.
    bool try_push(T&& value) noexcept {
        return emplace_with([&](T& slot) noexcept { slot = std::move(value); });
    }

    /// Consumer only. Returns false if the ring is empty.
    bool try_pop(T& out) noexcept {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_cache_) {
            head_cache_ = head_.load(std::memory_order_acquire);
            if (tail == head_cache_) {
                return false;
            }
        }
        out = std::move(slots_[tail & mask_]);
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    /// Number of queued elements. Exact when called by either side while the other side is idle;
    /// otherwise a snapshot that may already be out of date.
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t head = head_.load(std::memory_order_acquire);
        return head - tail;
    }

    [[nodiscard]] bool empty_approx() const noexcept { return size_approx() == 0; }

private:
    template <class Assign>
    bool emplace_with(Assign&& assign) noexcept {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_cache_ > mask_) {
            tail_cache_ = tail_.load(std::memory_order_acquire);
            if (head - tail_cache_ > mask_) {
                return false;
            }
        }
        assign(slots_[head & mask_]);
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    // Written by the producer. tail_cache_ is the producer's last view of tail_.
    alignas(kCacheLine) std::atomic<std::size_t> head_{0};
    std::size_t tail_cache_ = 0;
    // Written by the consumer. head_cache_ is the consumer's last view of head_.
    alignas(kCacheLine) std::atomic<std::size_t> tail_{0};
    std::size_t head_cache_ = 0;
    // Read-only after construction.
    alignas(kCacheLine) const std::size_t mask_;
    const std::unique_ptr<T[]> slots_;
};

HP_RT_PADDING_WARNING_POP

} // namespace hp::rt
