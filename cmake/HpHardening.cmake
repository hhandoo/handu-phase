# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Compiler and linker hardening. Applied to the whole build (handuPHASE and third-party code)
# when HP_HARDENING is ON.
#
# Windows (MSVC and clang-cl):
#   /guard:cf        Control Flow Guard (compile and link)
#   /sdl             additional security checks (MSVC only; clang-cl does not implement it)
#   /DYNAMICBASE     address space layout randomisation
#   /HIGHENTROPYVA   64-bit ASLR
#   /NXCOMPAT        data execution prevention
#   /CETCOMPAT       hardware-enforced shadow stack compatibility
#   /DEPENDENTLOADFLAG:<value>
#                    restricts the directories searched for load-time imports
#                    (HP_WIN_DEPENDENT_LOAD_FLAG, see below)
#
# Linux (GCC and Clang):
#   -fstack-protector-strong, -fstack-clash-protection, -fcf-protection (x86-64),
#   -D_FORTIFY_SOURCE=3 (optimised builds without sanitizers), -D_GLIBCXX_ASSERTIONS,
#   position-independent executables, full RELRO (-z relro -z now), non-executable stack.

include_guard(GLOBAL)

# Default load-time import search for every PE file we link:
#   0x200 LOAD_LIBRARY_SEARCH_APPLICATION_DIR | 0x800 LOAD_LIBRARY_SEARCH_SYSTEM32
# This keeps the current directory and PATH out of the search. The scanner's planted-DLL tests
# (tests/platform/test_scanner_win.cpp) start hp-scanner.exe, which is linked with this flag, from
# folders that hold a planted copy of a plugin dependency. Plugins themselves are loaded with
# LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32 at run time. Set to an empty
# string to omit the flag.
#
# A target can opt out with the property HP_NO_DEPENDENT_LOAD_FLAG. Only the test plugins do:
# they stand in for third-party plugins, which do not carry the flag, so that the tests exercise
# the run-time search the way a real plugin would.
set(HP_WIN_DEPENDENT_LOAD_FLAG "0xA00" CACHE STRING
    "Value for /DEPENDENTLOADFLAG on Windows (empty to omit)")

function(hp_apply_hardening)
    if(NOT HP_HARDENING)
        message(STATUS "handuPHASE: hardening flags disabled (HP_HARDENING=OFF)")
        return()
    endif()

    if(MSVC)
        add_compile_options(/guard:cf)
        if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            add_compile_options(/sdl)
        endif()
        add_link_options(/guard:cf /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT)
        # Control Flow Guard disables incremental linking; say so explicitly to avoid a warning.
        add_link_options(/INCREMENTAL:NO)

        # Sanitizer run-time DLLs are found through PATH, which a restricted search would exclude.
        if(HP_WIN_DEPENDENT_LOAD_FLAG AND NOT HP_SANITIZERS)
            if(NOT HP_WIN_DEPENDENT_LOAD_FLAG MATCHES "^0x[0-9A-Fa-f]+$")
                message(FATAL_ERROR "HP_WIN_DEPENDENT_LOAD_FLAG must be a hexadecimal value such as 0xA00")
            endif()
            set(_hp_is_pe "$<OR:$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>,$<STREQUAL:$<TARGET_PROPERTY:TYPE>,SHARED_LIBRARY>,$<STREQUAL:$<TARGET_PROPERTY:TYPE>,MODULE_LIBRARY>>")
            set(_hp_opted_out "$<BOOL:$<TARGET_PROPERTY:HP_NO_DEPENDENT_LOAD_FLAG>>")
            add_link_options(
                "$<$<AND:${_hp_is_pe},$<NOT:${_hp_opted_out}>>:/DEPENDENTLOADFLAG:${HP_WIN_DEPENDENT_LOAD_FLAG}>")
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(-fstack-protector-strong -fstack-clash-protection)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
            add_compile_options(-fcf-protection=full)
        endif()
        add_compile_definitions(_GLIBCXX_ASSERTIONS)
        if(NOT HP_SANITIZERS)
            # Fortification needs optimisation; distributions may predefine another level.
            add_compile_options(
                "$<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE>"
                "$<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=3>")
        endif()

        include(CheckPIESupported)
        check_pie_supported(OUTPUT_VARIABLE _pie_output LANGUAGES CXX)
        if(NOT CMAKE_CXX_LINK_PIE_SUPPORTED)
            message(WARNING "handuPHASE: PIE is not supported by this toolchain: ${_pie_output}")
        endif()

        if(NOT APPLE)
            add_link_options(-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
        endif()
    else()
        message(WARNING "handuPHASE: no hardening flags are defined for ${CMAKE_CXX_COMPILER_ID}")
    endif()
endfunction()
