// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: bounded lock-free queues for several producers.
//
//   MpscQueue<T>  any number of producers, exactly one consumer.
//   MpmcQueue<T>  any number of producers and consumers (the engine's ready queue).
//
// Both are an array of cells, each carrying a sequence number that says whose turn it is to use
// the cell. Producers claim a position with a compare-and-swap; the single consumer of an
// MpscQueue claims positions with a plain store. Storage is allocated once by the constructor;
// try_push() and try_pop() never allocate, lock or throw.
//
// Progress: the queues are lock-free, not wait-free. A producer that is pre-empted after claiming
// a cell but before publishing it makes try_pop() report "empty" for that cell until it resumes;
// no other cell is affected and no thread ever blocks.

#pragma once

#include "hp/rt/cpu.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace hp::rt {

HP_RT_PADDING_WARNING_PUSH

template <class T, bool MultiConsumer>
class BoundedQueue {
    static_assert(std::is_default_constructible_v<T>, "BoundedQueue<T>: T must be default constructible");
    static_assert(std::is_nothrow_move_assignable_v<T>, "BoundedQueue<T>: T must be nothrow move assignable");

    struct Cell {
        std::atomic<std::size_t> sequence{0};
        T value{};
    };

public:
    /// Allocates room for at least `min_capacity` elements (rounded up to a power of two).
    /// Not real-time safe: call it during set-up.
    explicit BoundedQueue(std::size_t min_capacity)
        : mask_(checked_capacity_pow2(min_capacity) - 1), cells_(std::make_unique<Cell[]>(mask_ + 1)) {
        for (std::size_t i = 0; i <= mask_; ++i) {
            cells_[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    BoundedQueue(const BoundedQueue&) = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;
    BoundedQueue(BoundedQueue&&) = delete;
    BoundedQueue& operator=(BoundedQueue&&) = delete;
    ~BoundedQueue() = default;

    [[nodiscard]] std::size_t capacity() const noexcept { return mask_ + 1; }

    /// Any producer thread. Returns false if the queue is full.
    bool try_push(const T& value) noexcept
        requires std::is_nothrow_copy_assignable_v<T>
    {
        return push_with([&](T& slot) noexcept { slot = value; });
    }

    /// Any producer thread. Returns false (and leaves `value` untouched) if the queue is full.
    bool try_push(T&& value) noexcept {
        return push_with([&](T& slot) noexcept { slot = std::move(value); });
    }

    /// Consumer thread(s). Returns false if no published element is available.
    bool try_pop(T& out) noexcept {
        Cell* cell = nullptr;
        std::size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            cell = &cells_[pos & mask_];
            const std::size_t seq = cell->sequence.load(std::memory_order_acquire);
            const auto diff = static_cast<std::ptrdiff_t>(seq - (pos + 1));
            if (diff == 0) {
                if constexpr (MultiConsumer) {
                    if (dequeue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                        break;
                    }
                } else {
                    dequeue_pos_.store(pos + 1, std::memory_order_relaxed);
                    break;
                }
            } else if (diff < 0) {
                return false;
            } else {
                pos = dequeue_pos_.load(std::memory_order_relaxed);
            }
        }
        out = std::move(cell->value);
        cell->sequence.store(pos + mask_ + 1, std::memory_order_release);
        return true;
    }

    /// Snapshot of the number of claimed elements; may be out of date when it returns.
    [[nodiscard]] std::size_t size_approx() const noexcept {
        const std::size_t dequeued = dequeue_pos_.load(std::memory_order_acquire);
        const std::size_t enqueued = enqueue_pos_.load(std::memory_order_acquire);
        return enqueued >= dequeued ? enqueued - dequeued : 0;
    }

private:
    template <class Assign>
    bool push_with(Assign&& assign) noexcept {
        Cell* cell = nullptr;
        std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
        for (;;) {
            cell = &cells_[pos & mask_];
            const std::size_t seq = cell->sequence.load(std::memory_order_acquire);
            const auto diff = static_cast<std::ptrdiff_t>(seq - pos);
            if (diff == 0) {
                if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
                    break;
                }
            } else if (diff < 0) {
                return false;
            } else {
                pos = enqueue_pos_.load(std::memory_order_relaxed);
            }
        }
        assign(cell->value);
        cell->sequence.store(pos + 1, std::memory_order_release);
        return true;
    }

    const std::size_t mask_;
    const std::unique_ptr<Cell[]> cells_;
    alignas(kCacheLine) std::atomic<std::size_t> enqueue_pos_{0};
    alignas(kCacheLine) std::atomic<std::size_t> dequeue_pos_{0};
};

HP_RT_PADDING_WARNING_POP

template <class T>
using MpscQueue = BoundedQueue<T, false>;

template <class T>
using MpmcQueue = BoundedQueue<T, true>;

} // namespace hp::rt
