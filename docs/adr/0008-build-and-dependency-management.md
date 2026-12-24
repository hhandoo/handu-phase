# ADR 0008: Build system and dependency management

## Status

Accepted as working decision 2026-12-24.

## Context

The code base is C++, built with MSVC on Windows first, with Linux builds in CI from the first
commit and macOS later. Qt is used in the UI only. Plugin SDK sources must be pinned exactly.
Every dependency's licence must be recorded so that notices and a software bill of materials can
be generated and checked.

## Decision

1. **CMake** with a committed `CMakePresets.json` that holds the Windows (MSVC, clang-cl) and Linux
   (GCC, Clang with sanitizers) configurations and workflow presets. Personal settings go into
   `CMakeUserPresets.json`, which is never committed. See [building.md](../building.md).
2. **Language:** C++20. Newer language features only once every compiler in CI supports them.
3. **Targets** follow the layers in [architecture.md](../architecture.md): OS-free core libraries
   (checked for forbidden includes and imports), one platform library per operating system, the
   Qt application, and the scanner, plugin host and command-line renderer without Qt.
4. **Source dependencies** are fetched at configure time with FetchContent from their upstream
   repositories, pinned to a full 40-character commit hash, and never copied into this
   repository. Local checkouts can replace the download for offline builds; the configure step
   verifies that they are at the pinned commit.
5. **Compiled dependencies** (when the first one is needed) come from a manifest-mode package
   manager with a committed baseline and a CI binary cache. Qt comes as prebuilt binaries of a
   pinned version.
6. **Licences:** every dependency is listed with its SPDX expression in
   [third-party.md](../third-party.md). Only licences compatible with GPL-3.0-or-later are
   accepted.
7. **Compilers:** MSVC builds releases; clang-cl and the Linux compilers run in CI for warnings and
   sanitizers. A different release compiler would need measured benefit.
8. **Warnings and hardening:** warnings are errors in project targets. Compiler and linker
   hardening flags are on by default for the whole build; a release check verifies them in every
   shipped binary (ADR 0013).
9. **Evidence:** each build and test step keeps its exit code, and only that code counts as the
   result; a log that happens to show no errors proves nothing.

## Consequences

- One build description serves local development, CI and releases on every platform.
- Exact commit pins make builds reproducible, at the cost of updating pins by hand.
- Two dependency mechanisms (FetchContent and a package manager) may coexist, each for what it
  handles well.
- Revisit if a key library cannot be consumed this way, or if the minimum CMake version blocks
  Linux distribution builds.
