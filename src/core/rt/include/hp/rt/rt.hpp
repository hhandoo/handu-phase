// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_rt: real-time building blocks.
//
//   spsc_ring.hpp   bounded single-producer/single-consumer ring (wait-free)
//   mpsc_queue.hpp  bounded multi-producer queues, single or multiple consumers (lock-free)
//   epoch.hpp       epoch-based deferred reclamation and an atomically published pointer
//   fixed_pool.hpp  fixed-capacity object pool (lock-free)
//   fpenv.hpp       flush-to-zero / denormals-are-zero scope guard
//   callback_gate.hpp  lets foreign-thread callbacks use an owner until it shuts down
//   cpu.hpp         cache-line size, spin-wait hint
//
// Core library: C++20 standard library and compiler intrinsics only, no operating-system or UI
// headers. Every operation documented as real-time safe neither allocates, locks nor throws.

#pragma once

#include "hp/rt/callback_gate.hpp"
#include "hp/rt/cpu.hpp"
#include "hp/rt/epoch.hpp"
#include "hp/rt/fixed_pool.hpp"
#include "hp/rt/fpenv.hpp"
#include "hp/rt/mpsc_queue.hpp"
#include "hp/rt/spsc_ring.hpp"

#include <string_view>

namespace hp::rt {

/// Name of this library as used in build checks and diagnostics.
[[nodiscard]] std::string_view library_name() noexcept;

} // namespace hp::rt
