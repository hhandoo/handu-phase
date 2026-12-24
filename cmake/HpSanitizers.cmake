# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Sanitizer selection. HP_SANITIZERS is a list drawn from: address, undefined, thread.
# Sanitizer flags are applied to the whole build so that all linked objects agree.

include_guard(GLOBAL)

function(hp_apply_sanitizers)
    if(NOT HP_SANITIZERS)
        return()
    endif()

    set(_known address undefined thread)
    foreach(_san IN LISTS HP_SANITIZERS)
        if(NOT _san IN_LIST _known)
            message(FATAL_ERROR "HP_SANITIZERS: unknown sanitizer '${_san}' (known: ${_known})")
        endif()
    endforeach()

    if("thread" IN_LIST HP_SANITIZERS AND "address" IN_LIST HP_SANITIZERS)
        message(FATAL_ERROR "HP_SANITIZERS: 'thread' cannot be combined with 'address'")
    endif()

    if(MSVC)
        # MSVC and clang-cl: AddressSanitizer is the supported option on Windows.
        foreach(_san IN LISTS HP_SANITIZERS)
            if(NOT _san STREQUAL "address")
                message(FATAL_ERROR "HP_SANITIZERS: '${_san}' is not supported with MSVC-style compilers")
            endif()
        endforeach()
        add_compile_options(/fsanitize=address)
        # Run-time checks and incremental linking are incompatible with AddressSanitizer.
        string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}" PARENT_SCOPE)
        add_link_options(/INCREMENTAL:NO)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            add_link_options(/fsanitize=address)
        endif()
    else()
        list(JOIN HP_SANITIZERS "," _list)
        add_compile_options(-fsanitize=${_list} -fno-omit-frame-pointer -fno-sanitize-recover=all)
        add_link_options(-fsanitize=${_list})
    endif()

    message(STATUS "handuPHASE: sanitizers enabled: ${HP_SANITIZERS}")
endfunction()
