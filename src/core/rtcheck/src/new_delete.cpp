// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rtcheck_newdelete: replaces every replaceable global operator new and operator delete.
//
// Link this file into an executable (the CMake object library hp_rtcheck_newdelete does that) to
// enable the operator-new interception layer. Each call reports an Alloc or Free event when made
// on a real-time thread, then forwards to std::malloc / std::free with further reports suppressed,
// so a lower interception layer does not count the same event twice.
//
// Over-aligned requests are served from std::malloc with room to align the block; the original
// pointer is stored just before the aligned block, so only the C standard library is needed.

#include "hp/rtcheck/rtcheck.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {

struct LayerAnnouncement {
    LayerAnnouncement() noexcept { hp::rtcheck::mark_layer_active(hp::rtcheck::kLayerOperatorNew); }
};
const LayerAnnouncement g_announce;

void* allocate_plain(std::size_t size) noexcept {
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Alloc, "operator new");
    const hp::rtcheck::ScopedReportSuppress suppress;
    return std::malloc(size == 0 ? 1 : size);
}

void free_plain(void* p) noexcept {
    if (p == nullptr) {
        return;
    }
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Free, "operator delete");
    const hp::rtcheck::ScopedReportSuppress suppress;
    std::free(p);
}

void* allocate_aligned(std::size_t size, std::size_t alignment) noexcept {
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Alloc, "operator new (aligned)");
    const hp::rtcheck::ScopedReportSuppress suppress;
    if (alignment < alignof(void*)) {
        alignment = alignof(void*);
    }
    // alignment is a power of two (guaranteed for std::align_val_t arguments).
    const std::size_t extra = alignment - 1 + sizeof(void*);
    if (size > static_cast<std::size_t>(-1) - extra) {
        return nullptr;
    }
    void* raw = std::malloc(size + extra);
    if (raw == nullptr) {
        return nullptr;
    }
    const std::uintptr_t first = reinterpret_cast<std::uintptr_t>(raw) + sizeof(void*);
    const std::uintptr_t mask = alignment - 1;
    const std::uintptr_t aligned = (first + mask) & ~mask;
    void* result = reinterpret_cast<void*>(aligned);
    std::memcpy(static_cast<unsigned char*>(result) - sizeof(void*), &raw, sizeof(void*));
    return result;
}

void free_aligned(void* p) noexcept {
    if (p == nullptr) {
        return;
    }
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Free, "operator delete (aligned)");
    const hp::rtcheck::ScopedReportSuppress suppress;
    void* raw = nullptr;
    std::memcpy(&raw, static_cast<unsigned char*>(p) - sizeof(void*), sizeof(void*));
    std::free(raw);
}

[[noreturn]] void throw_bad_alloc() {
    throw std::bad_alloc();
}

} // namespace

void* operator new(std::size_t size) {
    void* p = allocate_plain(size);
    if (p == nullptr) {
        throw_bad_alloc();
    }
    return p;
}

void* operator new[](std::size_t size) {
    void* p = allocate_plain(size);
    if (p == nullptr) {
        throw_bad_alloc();
    }
    return p;
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return allocate_plain(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return allocate_plain(size);
}

void* operator new(std::size_t size, std::align_val_t alignment) {
    void* p = allocate_aligned(size, static_cast<std::size_t>(alignment));
    if (p == nullptr) {
        throw_bad_alloc();
    }
    return p;
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
    void* p = allocate_aligned(size, static_cast<std::size_t>(alignment));
    if (p == nullptr) {
        throw_bad_alloc();
    }
    return p;
}

void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return allocate_aligned(size, static_cast<std::size_t>(alignment));
}

void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return allocate_aligned(size, static_cast<std::size_t>(alignment));
}

void operator delete(void* p) noexcept {
    free_plain(p);
}

void operator delete[](void* p) noexcept {
    free_plain(p);
}

void operator delete(void* p, std::size_t) noexcept {
    free_plain(p);
}

void operator delete[](void* p, std::size_t) noexcept {
    free_plain(p);
}

void operator delete(void* p, const std::nothrow_t&) noexcept {
    free_plain(p);
}

void operator delete[](void* p, const std::nothrow_t&) noexcept {
    free_plain(p);
}

void operator delete(void* p, std::align_val_t) noexcept {
    free_aligned(p);
}

void operator delete[](void* p, std::align_val_t) noexcept {
    free_aligned(p);
}

void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
    free_aligned(p);
}

void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
    free_aligned(p);
}

void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept {
    free_aligned(p);
}

void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept {
    free_aligned(p);
}
