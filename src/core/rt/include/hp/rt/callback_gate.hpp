// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: a gate for callbacks that arrive on threads the owner does not control (operating-system
// notifications, for example) and use the owner while it may be shutting down.
//
// A callback calls enter() and uses the owner only if it returns true, then calls leave(). The
// owner calls close() before it is destroyed: once close() returns, no callback is using the
// owner and every later enter() returns false. enter() and leave() never block, allocate or
// enter the kernel; close() waits (yielding) for the callbacks that are inside.
//
// Core header: C++20 standard library only (no operating-system headers).

#pragma once

#include <atomic>
#include <cstdint>
#include <thread>

namespace hp::rt {

class CallbackGate {
public:
    CallbackGate() = default;
    CallbackGate(const CallbackGate&) = delete;
    CallbackGate& operator=(const CallbackGate&) = delete;
    CallbackGate(CallbackGate&&) = delete;
    CallbackGate& operator=(CallbackGate&&) = delete;

    /// Any thread, real-time safe. True if the caller may use the owner until it calls leave();
    /// false once the gate is closed (then leave() must not be called).
    [[nodiscard]] bool enter() noexcept {
        // Announce the caller before looking at the flag. Both sides use sequentially consistent
        // operations, so either this load sees the closed flag or close() sees the caller.
        inside_.fetch_add(1, std::memory_order_seq_cst);
        if (closed_.load(std::memory_order_seq_cst)) {
            inside_.fetch_sub(1, std::memory_order_release);
            return false;
        }
        return true;
    }

    /// Any thread, real-time safe. Ends a use that enter() allowed.
    void leave() noexcept { inside_.fetch_sub(1, std::memory_order_release); }

    /// Not real-time. Closes the gate and waits until no caller is inside. May be called more than
    /// once; must not be called from inside the gate.
    void close() noexcept {
        closed_.store(true, std::memory_order_seq_cst);
        while (inside_.load(std::memory_order_seq_cst) != 0) {
            std::this_thread::yield();
        }
    }

    [[nodiscard]] bool closed() const noexcept { return closed_.load(std::memory_order_acquire); }

private:
    std::atomic<std::uint32_t> inside_{0};
    std::atomic<bool> closed_{false};
};

} // namespace hp::rt
