// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: floating-point control state (flush-to-zero and denormals-are-zero).
//
// Audio code turns denormal numbers off because arithmetic on them can be many times slower than
// on normal numbers. The engine sets flush-to-zero (FTZ) and denormals-are-zero (DAZ) for every
// processing job and restores the caller's state afterwards.
//
//   x86 / x86-64  MXCSR: FTZ is bit 15, DAZ is bit 6 (SSE arithmetic; x87 code is unaffected).
//   ARM64 (GCC/Clang)  FPCR.FZ (bit 24) gives both behaviours; there is no separate DAZ bit.
//   Other targets  fp_flush_supported is false and the functions are no-ops.
//
// Compiler intrinsics only; no operating-system headers.

#pragma once

#include "hp/rt/cpu.hpp"

#include <cstdint>

namespace hp::rt {

/// Raw value of the floating-point control register (MXCSR or FPCR).
struct FpState {
    std::uint32_t bits = 0;
    friend constexpr bool operator==(FpState, FpState) noexcept = default;
};

#if defined(HP_RT_ARCH_X86)
inline constexpr bool fp_flush_supported = true;
inline constexpr std::uint32_t kFpFlushToZero = 0x8000u;
inline constexpr std::uint32_t kFpDenormalsAreZero = 0x0040u;
// The low six MXCSR bits are sticky exception status flags that ordinary arithmetic sets (an
// inexact result sets the precision flag). They are status, not configuration, so comparisons of
// the control state ignore them.
inline constexpr std::uint32_t kFpControlMask = 0xFFC0u;

inline FpState fp_state_get() noexcept { return FpState{_mm_getcsr()}; }
inline void fp_state_set(FpState state) noexcept { _mm_setcsr(state.bits); }

#elif defined(HP_RT_ARCH_ARM64) && (defined(__GNUC__) || defined(__clang__))
inline constexpr bool fp_flush_supported = true;
inline constexpr std::uint32_t kFpFlushToZero = 1u << 24;
inline constexpr std::uint32_t kFpDenormalsAreZero = 0u;
// FPCR holds control bits only (status flags live in FPSR).
inline constexpr std::uint32_t kFpControlMask = 0xFFFF'FFFFu;

inline FpState fp_state_get() noexcept {
    std::uint64_t value = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(value));
    return FpState{static_cast<std::uint32_t>(value)};
}
inline void fp_state_set(FpState state) noexcept {
    const std::uint64_t value = state.bits;
    __asm__ __volatile__("msr fpcr, %0" : : "r"(value));
}

#else
inline constexpr bool fp_flush_supported = false;
inline constexpr std::uint32_t kFpFlushToZero = 0u;
inline constexpr std::uint32_t kFpDenormalsAreZero = 0u;
inline constexpr std::uint32_t kFpControlMask = 0xFFFF'FFFFu;

inline FpState fp_state_get() noexcept { return FpState{}; }
inline void fp_state_set(FpState) noexcept {}
#endif

/// Bits that ScopedFlushDenormals sets.
inline constexpr std::uint32_t kFpFlushMask = kFpFlushToZero | kFpDenormalsAreZero;

/// True if `a` and `b` have the same control bits (status flags are ignored).
[[nodiscard]] constexpr bool fp_control_equal(FpState a, FpState b) noexcept {
    return ((a.bits ^ b.bits) & kFpControlMask) == 0;
}
[[nodiscard]] constexpr FpState fp_with_flush(FpState state) noexcept { return FpState{state.bits | kFpFlushMask}; }
[[nodiscard]] constexpr FpState fp_without_flush(FpState state) noexcept {
    return FpState{state.bits & ~kFpFlushMask};
}
/// True if FTZ (and DAZ where it exists) are both on for the calling thread.
[[nodiscard]] inline bool fp_flush_active() noexcept {
    return fp_flush_supported && (fp_state_get().bits & kFpFlushMask) == kFpFlushMask;
}

/// Turns FTZ/DAZ on for the calling thread for the lifetime of the object, then restores the
/// complete previous control register value (not only the two bits), so any other change made
/// inside the scope is undone as well.
class ScopedFlushDenormals {
public:
    ScopedFlushDenormals() noexcept : saved_(fp_state_get()) { fp_state_set(fp_with_flush(saved_)); }
    ~ScopedFlushDenormals() { fp_state_set(saved_); }
    ScopedFlushDenormals(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals& operator=(const ScopedFlushDenormals&) = delete;
    ScopedFlushDenormals(ScopedFlushDenormals&&) = delete;
    ScopedFlushDenormals& operator=(ScopedFlushDenormals&&) = delete;

    /// Control state that will be restored.
    [[nodiscard]] FpState saved() const noexcept { return saved_; }

private:
    FpState saved_;
};

/// Guards a call into code that may change the control state (for example a plugin): records the
/// state on construction and restores it on restore() or destruction if the control bits differ.
class FpGuard {
public:
    FpGuard() noexcept : saved_(fp_state_get()) {}
    ~FpGuard() { (void)restore(); }
    FpGuard(const FpGuard&) = delete;
    FpGuard& operator=(const FpGuard&) = delete;
    FpGuard(FpGuard&&) = delete;
    FpGuard& operator=(FpGuard&&) = delete;

    /// Restores the saved state if the control bits changed. Returns true if a restore was needed
    /// (now or by an earlier call).
    bool restore() noexcept {
        if (!fp_control_equal(fp_state_get(), saved_)) {
            fp_state_set(saved_);
            changed_ = true;
        }
        return changed_;
    }
    [[nodiscard]] bool changed() const noexcept { return changed_; }
    [[nodiscard]] FpState saved() const noexcept { return saved_; }

private:
    FpState saved_;
    bool changed_ = false;
};

} // namespace hp::rt
