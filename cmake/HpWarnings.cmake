# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
#
# Per-target defaults for handuPHASE code: language level, conformance and warning flags.
# Third-party code is not built with these flags.

include_guard(GLOBAL)

# hp_target_defaults(<target>)
#   Applies the project's C++ standard, conformance options and warning flags to <target>.
#   Warnings are errors when HP_WARNINGS_AS_ERRORS is ON.
function(hp_target_defaults target)
    target_compile_features(${target} PUBLIC cxx_std_20)
    set_target_properties(${target} PROPERTIES
        CXX_EXTENSIONS OFF
        COMPILE_WARNING_AS_ERROR ${HP_WARNINGS_AS_ERRORS})

    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4
            /permissive-
            /utf-8
            /Zc:__cplusplus
            /Zc:inline
            /EHsc)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            # clang-cl: /W4 maps to -Wall -Wextra; add the GCC-style set used on Linux.
            # -ffp-contract=off (passed through /clang:): no fused multiply-add contraction, so
            # rendering is deterministic across compilers.
            target_compile_options(${target} PRIVATE
                /clang:-ffp-contract=off
                -Wpedantic
                -Wshadow
                -Wconversion
                -Wsign-conversion
                -Wold-style-cast
                -Wnon-virtual-dtor
                -Woverloaded-virtual
                -Wimplicit-fallthrough)
        else()
            # cl only: clang-cl already behaves this way and rejects these as unused arguments.
            target_compile_options(${target} PRIVATE
                /Zc:preprocessor
                /Zc:throwingNew
                /volatile:iso)
            target_compile_options(${target} PRIVATE
                /w14242 # conversion, possible loss of data
                /w14254 # larger bit field to smaller bit field
                /w14263 # member function does not override a base-class virtual
                /w14265 # class has virtual functions but a non-virtual destructor
                /w14287 # unsigned/negative constant mismatch
                /w14296 # expression is always false
                /w14311 # pointer truncation
                /w14545 /w14546 /w14547 /w14549 /w14555 # suspicious comma/expression forms
                /w14619 # unknown warning number in pragma
                /w14640 # thread-unsafe static member initialisation
                /w14826 # sign-extending conversion
                /w14905 /w14906 # wide/narrow string literal cast
                /w14928) # illegal copy-initialisation
        endif()
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE
            # Deterministic rendering: never fuse a multiply and an add into one rounding step
            # (GCC's default outside strict ISO modes), so results match across compilers.
            -ffp-contract=off
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
            -Wsign-conversion
            -Wold-style-cast
            -Wnon-virtual-dtor
            -Woverloaded-virtual
            -Wcast-align
            -Wnull-dereference
            -Wdouble-promotion
            -Wformat=2
            -Wimplicit-fallthrough)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(${target} PRIVATE
                -Wduplicated-cond
                -Wduplicated-branches
                -Wlogical-op
                -Wuseless-cast)
        endif()
    endif()
endfunction()
