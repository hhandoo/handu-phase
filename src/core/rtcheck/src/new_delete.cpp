// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rtcheck_newdelete: replaces every replaceable global operator new and operator delete.
//
// Link this file into an executable (the CMake object library hp_rtcheck_newdelete does that) to
// enable the operator-new interception layer. Each call reports an Alloc or Free event when made
// on a real-time thread, then forwards to std::malloc / std::free with further reports suppressed,
// so a lower interception layer does not count the same event twice.
//
// Failure handling follows the standard: when the allocation fails, the throwing forms call the
// installed std::new_handler and retry for as long as one is installed, then throw
// std::bad_alloc; the nothrow forms do the same and return null where the throwing form would
// throw (including when the handler itself throws std::bad_alloc).
//
// Over-aligned requests are served from std::malloc with room to align the block; the original
// pointer and a check word derived from it are stored just before the aligned block, so only the
// C standard library is needed.
//
// Module boundary (aligned forms). Such a block can only be released by the aligned operator
// delete defined here, and the aligned operator delete defined here can only release such a
// block. On ELF platforms the replacement in the executable interposes for every shared library
// of the process, so all modules agree. On Windows a replacement binds only inside the module it
// is linked into: an over-aligned object allocated by a DLL that does not link this layer (its
// C runtime uses _aligned_malloc) must be deleted inside that DLL, and the other way round. The
// plain forms use malloc/free, which match the C runtime's own forms as long as both modules use
// the same (dynamic) C runtime. free_aligned() checks the stored check word and calls std::abort
// on a mismatch, so a block from a foreign allocator is normally caught instead of corrupting the
// heap. The check is best effort: it reads the bytes before the block, which is only defined for
// blocks made here.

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

// Mixed with the original pointer to form the check word of an aligned block.
constexpr std::uintptr_t kAlignedCheck = static_cast<std::uintptr_t>(0x9E37'79B9'7F4A'7C15ull);

struct AlignedHeader {
    void* raw;
    std::uintptr_t check;
};

void* malloc_plain(std::size_t size) noexcept {
    const hp::rtcheck::ScopedReportSuppress suppress;
    return std::malloc(size == 0 ? 1 : size);
}

void* malloc_aligned(std::size_t size, std::size_t alignment) noexcept {
    const hp::rtcheck::ScopedReportSuppress suppress;
    if (alignment < alignof(AlignedHeader)) {
        alignment = alignof(AlignedHeader);
    }
    // alignment is a power of two (guaranteed for std::align_val_t arguments).
    const std::size_t extra = alignment - 1 + sizeof(AlignedHeader);
    if (size > static_cast<std::size_t>(-1) - extra) {
        return nullptr;
    }
    void* raw = std::malloc(size + extra);
    if (raw == nullptr) {
        return nullptr;
    }
    const std::uintptr_t first = reinterpret_cast<std::uintptr_t>(raw) + sizeof(AlignedHeader);
    const std::uintptr_t mask = alignment - 1;
    const std::uintptr_t aligned = (first + mask) & ~mask;
    void* result = reinterpret_cast<void*>(aligned);
    const AlignedHeader header{raw, reinterpret_cast<std::uintptr_t>(raw) ^ kAlignedCheck};
    std::memcpy(static_cast<unsigned char*>(result) - sizeof(AlignedHeader), &header, sizeof(AlignedHeader));
    return result;
}

// One allocation request: reports once, then tries until it succeeds, no new-handler is
// installed (throws std::bad_alloc) or the handler throws.
template <class Attempt>
void* allocate_or_throw(const char* what, Attempt attempt) {
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Alloc, what);
    for (;;) {
        void* p = attempt();
        if (p != nullptr) {
            return p;
        }
        const std::new_handler handler = std::get_new_handler();
        if (handler == nullptr) {
            throw std::bad_alloc();
        }
        handler();
    }
}

// The nothrow forms do not go through allocate_or_throw(): with no handler installed they return
// null directly, so a failed nothrow allocation never needs the exception machinery (which may
// itself have to allocate when memory has run out).
template <class Attempt>
void* allocate_or_null(const char* what, Attempt attempt) noexcept {
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Alloc, what);
    for (;;) {
        void* p = attempt();
        if (p != nullptr) {
            return p;
        }
        const std::new_handler handler = std::get_new_handler();
        if (handler == nullptr) {
            return nullptr;
        }
        try {
            handler();
        } catch (...) {
            // std::bad_alloc from the handler (a handler may throw nothing else).
            return nullptr;
        }
    }
}

void* new_plain(std::size_t size) {
    return allocate_or_throw("operator new", [size]() noexcept { return malloc_plain(size); });
}

void* new_plain_nothrow(std::size_t size) noexcept {
    return allocate_or_null("operator new", [size]() noexcept { return malloc_plain(size); });
}

void* new_aligned(std::size_t size, std::align_val_t alignment) {
    return allocate_or_throw("operator new (aligned)", [size, alignment]() noexcept {
        return malloc_aligned(size, static_cast<std::size_t>(alignment));
    });
}

void* new_aligned_nothrow(std::size_t size, std::align_val_t alignment) noexcept {
    return allocate_or_null("operator new (aligned)", [size, alignment]() noexcept {
        return malloc_aligned(size, static_cast<std::size_t>(alignment));
    });
}

void free_plain(void* p) noexcept {
    if (p == nullptr) {
        return;
    }
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Free, "operator delete");
    const hp::rtcheck::ScopedReportSuppress suppress;
    std::free(p);
}

void free_aligned(void* p) noexcept {
    if (p == nullptr) {
        return;
    }
    (void)hp::rtcheck::report(hp::rtcheck::Kind::Free, "operator delete (aligned)");
    const hp::rtcheck::ScopedReportSuppress suppress;
    AlignedHeader header{};
    std::memcpy(&header, static_cast<unsigned char*>(p) - sizeof(AlignedHeader), sizeof(AlignedHeader));
    if ((reinterpret_cast<std::uintptr_t>(header.raw) ^ kAlignedCheck) != header.check) {
        // Not a block from malloc_aligned(): freeing it would corrupt the heap.
        std::abort();
    }
    std::free(header.raw);
}

} // namespace

void* operator new(std::size_t size) {
    return new_plain(size);
}

void* operator new[](std::size_t size) {
    return new_plain(size);
}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return new_plain_nothrow(size);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return new_plain_nothrow(size);
}

void* operator new(std::size_t size, std::align_val_t alignment) {
    return new_aligned(size, alignment);
}

void* operator new[](std::size_t size, std::align_val_t alignment) {
    return new_aligned(size, alignment);
}

void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return new_aligned_nothrow(size, alignment);
}

void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    return new_aligned_nothrow(size, alignment);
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
