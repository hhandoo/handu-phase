// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: CPU helpers shared by the real-time containers.
// Core header: C++20 standard library and compiler intrinsics only (no operating-system headers).

#pragma once

#include <bit>
#include <cstddef>
#include <limits>
#include <stdexcept>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define HP_RT_ARCH_X86 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#define HP_RT_ARCH_ARM64 1
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif
#endif

// MSVC reports C4324 ("structure was padded due to alignment specifier") for every type that uses
// alignas to keep hot fields on separate cache lines. The padding is the point, so the warning is
// silenced around those definitions only.
#if defined(_MSC_VER) && !defined(__clang__)
#define HP_RT_PADDING_WARNING_PUSH __pragma(warning(push)) __pragma(warning(disable : 4324))
#define HP_RT_PADDING_WARNING_POP __pragma(warning(pop))
#else
#define HP_RT_PADDING_WARNING_PUSH
#define HP_RT_PADDING_WARNING_POP
#endif

namespace hp::rt {

/// Size used to keep data written by different threads on different cache lines. 64 bytes fits
/// current x86-64 and most ARM64 parts. A fixed value keeps object layout identical across
/// compilers (std::hardware_destructive_interference_size may differ between them).
inline constexpr std::size_t kCacheLine = 64;

/// Tells the CPU that the caller is in a spin-wait loop. Never blocks and never enters the kernel.
inline void cpu_relax() noexcept {
#if defined(HP_RT_ARCH_X86)
    _mm_pause();
#elif defined(HP_RT_ARCH_ARM64) && (defined(__GNUC__) || defined(__clang__))
    __asm__ __volatile__("yield");
#elif defined(HP_RT_ARCH_ARM64) && defined(_MSC_VER)
    __yield();
#endif
}

/// Smallest power of two that is >= value, with a minimum of 2. Throws std::length_error if the
/// result does not fit in std::size_t. Used by container constructors, which run off the
/// real-time thread.
[[nodiscard]] inline std::size_t checked_capacity_pow2(std::size_t value) {
    constexpr std::size_t kLargest = std::size_t{1} << (std::numeric_limits<std::size_t>::digits - 1);
    if (value > kLargest) {
        throw std::length_error("hp::rt: requested capacity is too large");
    }
    return value < 2 ? std::size_t{2} : std::bit_ceil(value);
}

} // namespace hp::rt
