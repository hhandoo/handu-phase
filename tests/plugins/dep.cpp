// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// A dependency DLL for the planted-library tests. It is built twice under the same file name:
// the genuine copy answers "genuine", the planted copy answers "planted". A test that sees
// "planted" has proved that the loader took the DLL from a place it must not search.

#ifndef HP_TEST_DEP_MARKER
#error "HP_TEST_DEP_MARKER must be defined"
#endif

extern "C" __declspec(dllexport) const char* hp_test_dep_marker(void) {
    return HP_TEST_DEP_MARKER;
}
