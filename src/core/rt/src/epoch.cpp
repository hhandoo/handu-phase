// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/rt/epoch.hpp"

#include <limits>

namespace hp::rt {

EpochDomain::EpochDomain(std::size_t retire_reserve) {
    retired_.reserve(retire_reserve);
}

EpochDomain::~EpochDomain() {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (const Retired& r : retired_) {
        r.deleter(r.object);
    }
    retired_.clear();
}

EpochDomain::ReaderSlot EpochDomain::register_reader() noexcept {
    for (std::size_t i = 0; i < kMaxReaders; ++i) {
        bool expected = false;
        if (slots_[i].in_use.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            slots_[i].epoch.store(kIdle, std::memory_order_seq_cst);
            return ReaderSlot{i};
        }
    }
    return ReaderSlot{};
}

void EpochDomain::unregister_reader(ReaderSlot slot) noexcept {
    if (!slot.valid()) {
        return;
    }
    slots_[slot.index_].epoch.store(kIdle, std::memory_order_seq_cst);
    slots_[slot.index_].in_use.store(false, std::memory_order_release);
}

void EpochDomain::retire(void* object, Deleter deleter) {
    if (object == nullptr) {
        return;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    // Make room first: if this throws, the object is leaked rather than freed while a reader may
    // still hold it.
    if (retired_.size() == retired_.capacity()) {
        retired_.reserve(retired_.capacity() < 16 ? 16 : retired_.capacity() * 2);
    }
    // The object was unpublished before this call, so any reader that can still hold it entered
    // with an epoch <= stamp.
    const std::uint64_t stamp = global_.fetch_add(1, std::memory_order_seq_cst);
    retired_.push_back(Retired{object, deleter, stamp});
}

std::size_t EpochDomain::reclaim() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (retired_.empty()) {
        return 0;
    }
    std::uint64_t oldest_active = std::numeric_limits<std::uint64_t>::max();
    for (const Slot& slot : slots_) {
        const std::uint64_t epoch = slot.epoch.load(std::memory_order_seq_cst);
        if (epoch != kIdle && epoch < oldest_active) {
            oldest_active = epoch;
        }
    }
    std::size_t freed = 0;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < retired_.size(); ++i) {
        const Retired r = retired_[i];
        if (r.stamp < oldest_active) {
            r.deleter(r.object);
            ++freed;
        } else {
            retired_[kept++] = r;
        }
    }
    retired_.resize(kept);
    return freed;
}

std::size_t EpochDomain::pending() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return retired_.size();
}

} // namespace hp::rt
