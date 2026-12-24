// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: fixed-capacity object pool.
//
// All storage is allocated by the constructor. allocate()/deallocate() and create()/destroy()
// never allocate, never lock and may be called from any thread at the same time. The free list is
// a lock-free stack of slot indices; its head carries a 32-bit change counter next to the index
// so that a slot that is taken and returned while another thread is mid-operation is detected
// (the ABA problem).

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace hp::rt {

template <class T>
class FixedPool {
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
                  "FixedPool needs lock-free 64-bit atomics");

public:
    /// Allocates `capacity` slots. Not real-time safe: call it during set-up.
    explicit FixedPool(std::uint32_t capacity)
        : capacity_(checked(capacity)),
          storage_(static_cast<Storage*>(
              ::operator new(sizeof(Storage) * std::size_t{capacity_ == 0 ? 1u : capacity_},
                             std::align_val_t{alignof(Storage)}))),
          base_(storage_.get()),
          next_(std::make_unique<std::atomic<std::uint32_t>[]>(std::size_t{capacity_ == 0 ? 1u : capacity_})) {
        for (std::uint32_t i = 0; i < capacity_; ++i) {
            next_[i].store(i + 1 < capacity_ ? i + 1 : kNone, std::memory_order_relaxed);
        }
        head_.store(pack(capacity_ == 0 ? kNone : 0u, 0u), std::memory_order_relaxed);
    }

    /// Releases the storage. Objects still alive are not destroyed: destroy them first.
    ~FixedPool() = default;

    FixedPool(const FixedPool&) = delete;
    FixedPool& operator=(const FixedPool&) = delete;
    FixedPool(FixedPool&&) = delete;
    FixedPool& operator=(FixedPool&&) = delete;

    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }

    /// Number of slots currently handed out (a snapshot when other threads are active).
    [[nodiscard]] std::uint32_t in_use() const noexcept { return in_use_.load(std::memory_order_relaxed); }

    /// Takes one uninitialised slot, suitably sized and aligned for T, or nullptr if none is left.
    [[nodiscard]] void* allocate() noexcept {
        std::uint64_t head = head_.load(std::memory_order_acquire);
        for (;;) {
            const std::uint32_t index = index_of(head);
            if (index == kNone) {
                return nullptr;
            }
            const std::uint32_t next = next_[index].load(std::memory_order_relaxed);
            if (head_.compare_exchange_weak(head, pack(next, tag_of(head) + 1u), std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
                in_use_.fetch_add(1, std::memory_order_relaxed);
                return &base_[index];
            }
        }
    }

    /// Returns a slot obtained from allocate(). Pointers this pool does not own are ignored.
    void deallocate(void* slot) noexcept {
        if (!owns(slot)) {
            return;
        }
        const auto index = static_cast<std::uint32_t>(static_cast<Storage*>(slot) - base_);
        std::uint64_t head = head_.load(std::memory_order_relaxed);
        for (;;) {
            next_[index].store(index_of(head), std::memory_order_relaxed);
            if (head_.compare_exchange_weak(head, pack(index, tag_of(head) + 1u), std::memory_order_release,
                                            std::memory_order_relaxed)) {
                break;
            }
        }
        in_use_.fetch_sub(1, std::memory_order_relaxed);
    }

    /// Constructs a T in a free slot. Returns nullptr if the pool is exhausted.
    template <class... Args>
    [[nodiscard]] T* create(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
        void* slot = allocate();
        if (slot == nullptr) {
            return nullptr;
        }
        if constexpr (std::is_nothrow_constructible_v<T, Args...>) {
            return ::new (slot) T(std::forward<Args>(args)...);
        } else {
            try {
                return ::new (slot) T(std::forward<Args>(args)...);
            } catch (...) {
                deallocate(slot);
                throw;
            }
        }
    }

    /// Destroys an object made by create() and returns its slot. Null is ignored.
    void destroy(T* object) noexcept {
        if (object == nullptr || !owns(object)) {
            return;
        }
        object->~T();
        deallocate(object);
    }

    /// True if `p` points at the start of one of this pool's slots.
    [[nodiscard]] bool owns(const void* p) const noexcept {
        const auto address = reinterpret_cast<std::uintptr_t>(p);
        const auto begin = reinterpret_cast<std::uintptr_t>(base_);
        const std::uintptr_t size = sizeof(Storage) * std::uintptr_t{capacity_};
        return address >= begin && address - begin < size && (address - begin) % sizeof(Storage) == 0;
    }

private:
    struct alignas(T) Storage {
        unsigned char bytes[sizeof(T)];
    };

    struct StorageDelete {
        void operator()(Storage* p) const noexcept { ::operator delete(p, std::align_val_t{alignof(Storage)}); }
    };

    static constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

    static std::uint32_t checked(std::uint32_t capacity) {
        if (capacity == kNone) {
            throw std::length_error("hp::rt::FixedPool: capacity is too large");
        }
        return capacity;
    }
    static constexpr std::uint64_t pack(std::uint32_t index, std::uint32_t tag) noexcept {
        return (std::uint64_t{tag} << 32) | index;
    }
    static constexpr std::uint32_t index_of(std::uint64_t head) noexcept {
        return static_cast<std::uint32_t>(head & 0xFFFF'FFFFu);
    }
    static constexpr std::uint32_t tag_of(std::uint64_t head) noexcept { return static_cast<std::uint32_t>(head >> 32); }

    const std::uint32_t capacity_;
    const std::unique_ptr<Storage, StorageDelete> storage_;
    Storage* const base_;
    const std::unique_ptr<std::atomic<std::uint32_t>[]> next_;
    std::atomic<std::uint64_t> head_{0};
    std::atomic<std::uint32_t> in_use_{0};
};

} // namespace hp::rt
