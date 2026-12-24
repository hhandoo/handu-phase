// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Build-wiring checks for the core library skeletons: every library links and reports its name.

#include "hp/engine/engine.hpp"
#include "hp/rt/rt.hpp"
#include "hp/rtcheck/rtcheck.hpp"
#include "hp/timing/timing.hpp"

#include <catch2/catch_test_macros.hpp>

TEST_CASE("core libraries link and report their names", "[core][skeleton]") {
    CHECK(hp::rt::library_name() == "hp_rt");
    CHECK(hp::rtcheck::library_name() == "hp_rtcheck");
    CHECK(hp::timing::library_name() == "hp_timing");
    CHECK(hp::engine::library_name() == "hp_engine");
}
