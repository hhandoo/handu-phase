// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: epoch-based deferred reclamation for objects published by atomic pointer swap.
//
// Readers (real-time threads) never block and never free anything: a read-side section is two
// atomic stores and one atomic load. Writers (non-real-time threads) publish a replacement with an
// atomic exchange and hand the old object to retire(). reclaim(), called later on a
// non-real-time thread, frees every retired object that no reader can still be using.
//
// Protocol. All operations on the global epoch, the reader slots and published pointers are
// sequentially consistent, so they share one total order.
//   reader   e = global; slot = e; p = published; ... use p ...; slot = idle
//   writer   old = published.exchange(new); retire(old) records r = global, then global = r + 1
//   reclaim  an object retired with stamp r is freed once every non-idle slot holds a value > r
// A reader whose slot holds a value > r read the global epoch after the exchange, so it can only
// see `new`. A reader that read the epoch before the exchange but whose slot store came after the
// reclaim scan also comes after the exchange in the total order, so its pointer load returns
// `new` too.
//
// Limits: each reader thread owns one slot (at most kMaxReaders at a time) and read-side sections
// on one slot must not nest.

#pragma once

#include "hp/rt/cpu.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace hp::rt {

HP_RT_PADDING_WARNING_PUSH

class EpochDomain {
public:
    static constexpr std::size_t kMaxReaders = 64;
    using Deleter = void (*)(void*) noexcept;

    /// Reader slot handle. Obtain with register_reader(); valid() is false if no slot was free.
    class ReaderSlot {
    public:
        constexpr ReaderSlot() noexcept = default;
        [[nodiscard]] constexpr bool valid() const noexcept { return index_ < kMaxReaders; }
        [[nodiscard]] constexpr std::size_t index() const noexcept { return index_; }

    private:
        friend class EpochDomain;
        constexpr explicit ReaderSlot(std::size_t index) noexcept : index_(index) {}
        std::size_t index_ = kMaxReaders;
    };

    /// `retire_reserve` preallocates the retired list so typical use does not allocate in retire().
    explicit EpochDomain(std::size_t retire_reserve = 64);
    /// Frees every object still retired. The caller guarantees that no reader is active.
    ~EpochDomain();
    EpochDomain(const EpochDomain&) = delete;
    EpochDomain& operator=(const EpochDomain&) = delete;
    EpochDomain(EpochDomain&&) = delete;
    EpochDomain& operator=(EpochDomain&&) = delete;

    /// Non-real-time. Claims a free reader slot; the result is invalid if all are taken.
    [[nodiscard]] ReaderSlot register_reader() noexcept;
    /// Non-real-time. Releases a slot. The slot must not be inside a read-side section.
    void unregister_reader(ReaderSlot slot) noexcept;

    /// Real-time safe. Starts a read-side section on `slot` (must be valid).
    void enter(ReaderSlot slot) noexcept {
        const std::uint64_t epoch = global_.load(std::memory_order_seq_cst);
        slots_[slot.index_].epoch.store(epoch, std::memory_order_seq_cst);
    }
    /// Real-time safe. Ends the read-side section on `slot`.
    void exit(ReaderSlot slot) noexcept { slots_[slot.index_].epoch.store(kIdle, std::memory_order_release); }

    /// Non-real-time, any thread (serialised internally). Hands an object that is no longer
    /// reachable through any published pointer to the domain; `deleter` frees it later. A null
    /// pointer is ignored. May allocate if more objects are pending than were reserved.
    void retire(void* object, Deleter deleter);

    template <class T>
    void retire(T* object) {
        retire(static_cast<void*>(object), [](void* p) noexcept { delete static_cast<T*>(p); });
    }

    /// Non-real-time, any thread. Frees every retired object no reader can still hold and returns
    /// how many were freed.
    std::size_t reclaim();

    /// Number of retired objects not yet freed.
    [[nodiscard]] std::size_t pending() const;

    [[nodiscard]] std::uint64_t current_epoch() const noexcept { return global_.load(std::memory_order_relaxed); }

private:
    static constexpr std::uint64_t kIdle = 0;

    struct alignas(kCacheLine) Slot {
        std::atomic<std::uint64_t> epoch{kIdle};
        std::atomic<bool> in_use{false};
    };
    struct Retired {
        void* object;
        Deleter deleter;
        std::uint64_t stamp;
    };

    alignas(kCacheLine) std::atomic<std::uint64_t> global_{1};
    std::array<Slot, kMaxReaders> slots_{};
    mutable std::mutex mutex_;
    std::vector<Retired> retired_;
};

/// RAII read-side section.
class EpochGuard {
public:
    EpochGuard(EpochDomain& domain, EpochDomain::ReaderSlot slot) noexcept : domain_(domain), slot_(slot) {
        domain_.enter(slot_);
    }
    ~EpochGuard() { domain_.exit(slot_); }
    EpochGuard(const EpochGuard&) = delete;
    EpochGuard& operator=(const EpochGuard&) = delete;
    EpochGuard(EpochGuard&&) = delete;
    EpochGuard& operator=(EpochGuard&&) = delete;

private:
    EpochDomain& domain_;
    EpochDomain::ReaderSlot slot_;
};

HP_RT_PADDING_WARNING_POP

/// One published object of type T. Readers load it inside an EpochGuard; writers replace it and
/// the previous object is retired to the domain. Owns the current object.
template <class T>
class RcuPtr {
public:
    explicit RcuPtr(EpochDomain& domain) noexcept : domain_(domain) {}
    /// Deletes the current object. The caller guarantees that no reader is active.
    ~RcuPtr() { delete current_.exchange(nullptr, std::memory_order_seq_cst); }
    RcuPtr(const RcuPtr&) = delete;
    RcuPtr& operator=(const RcuPtr&) = delete;
    RcuPtr(RcuPtr&&) = delete;
    RcuPtr& operator=(RcuPtr&&) = delete;

    /// Real-time safe. Only valid inside an EpochGuard of the calling thread; the object stays
    /// alive until that guard ends.
    [[nodiscard]] T* load() const noexcept { return current_.load(std::memory_order_seq_cst); }

    /// Non-real-time. Publishes `next` (may be null) and retires the previous object.
    void publish(std::unique_ptr<T> next) {
        T* previous = current_.exchange(next.release(), std::memory_order_seq_cst);
        domain_.retire(previous);
    }

private:
    EpochDomain& domain_;
    std::atomic<T*> current_{nullptr};
};

} // namespace hp::rt
