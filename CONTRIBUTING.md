# Contributing to handuPHASE

Thank you for your interest. handuPHASE is pre-alpha: the foundations are still being laid, so
please open an issue to discuss a change before starting larger work.

## Developer Certificate of Origin (DCO)

Every commit must be signed off. By signing off you certify the Developer Certificate of Origin,
version 1.1 (<https://developercertificate.org/>): in short, that you wrote the contribution or
otherwise have the right to submit it under the project's licence, and that you understand the
contribution and your sign-off are public and kept permanently.

Sign off by adding `-s` when you commit:

```
git commit -s -m "Describe the change"
```

This appends a line with the name and email from your git configuration:

```
Signed-off-by: Your Name <your email address>
```

Use a name and email you are comfortable having published. To sign off a commit you already
made, use `git commit --amend -s`; for several commits, `git rebase --signoff <base>`. Pull
requests with commits that are not signed off cannot be merged.

All contributions are accepted under the GNU General Public License, version 3 or (at your
option) any later version (`GPL-3.0-or-later`).

## Clean-room rule

handuPHASE is built from its own specification and its contributors' own work.

- Contributions must come from the project's own specification and your own work.
- Do not copy code, designs, text, graphics, sounds or other assets from other products, whether
  commercial or not, open or closed. This includes copying the look, layout or distinctive design
  of another product's user interface.
- Do not contribute anything you obtained by decompiling, disassembling or otherwise
  reverse-engineering other software.
- Do not contribute anything covered by an employer's or client's rights unless you have their
  permission.
- Do not name commercial products, or their vendors, in code, comments, documentation, commit
  messages or test data. Describe behaviour in neutral, generic terms instead.
- Third-party open-source libraries are used only as declared dependencies (see
  [docs/third-party.md](docs/third-party.md)), never pasted into the source tree.

If you are unsure whether something is acceptable, ask in an issue before submitting it.

## Format-wording rule

Names of plugin formats, audio driver models and similar technologies may be trademarks of their
owners. Do not use such marks in product names, component or target names, file or directory
names, logos or icons. Where a technology must be referred to in code or documentation, use the
plain descriptive name of the interface and do not suggest endorsement or certification.

## Coding standards (summary)

- **Language:** C++20. Build with the presets in `CMakePresets.json`.
- **Warnings:** our targets build with `/W4 /permissive-` (MSVC) and `-Wall -Wextra -Wpedantic`
  plus further checks (GCC and Clang). Warnings are errors. Do not silence a warning without a
  comment explaining why.
- **Licence headers:** every source file starts with

  ```
  // SPDX-License-Identifier: GPL-3.0-or-later
  // SPDX-FileCopyrightText: 2026 The handuPHASE contributors
  ```

  (using the comment syntax of the file type). Files that cannot carry a header are covered by
  `REUSE.toml`.
- **Core layering:** code under `src/core` uses only the C++ standard library and compiler
  intrinsics: no operating-system headers and no UI toolkit. Platform code lives outside the
  core.
- **Real-time code:** functions that run on real-time audio threads must not allocate or free
  memory, take locks, wait, perform I/O or make system calls that can block. Exceptions must not
  cross real-time paths; mark such functions `noexcept`. Use the lock-free and pre-allocated
  facilities of `hp_rt`.
- **Untrusted input:** project files, presets, media, MIDI, archives, plugin output and data
  from other processes are untrusted. Decode them with bounded, total decoders: check sizes
  before reading, apply a memory budget, validate types and ranges, use overflow-checked
  arithmetic, and avoid throwing accessors and unchecked casts.
- **Banned functions:** `atoi`, `atof`, `sscanf`, `strcpy`, the `sprintf` family, `system`, and
  narrow (ANSI code page) path APIs on Windows. Paths are UTF-16 at the Win32 boundary and UTF-8
  elsewhere; no fixed-size path buffers and no silent truncation.
- **Windows libraries:** load DLLs only by absolute path with a restricted search order; never
  rely on the current directory or `PATH`.
- **Dependencies:** every dependency is pinned to a full commit hash and listed with its SPDX
  licence expression. Adding one needs discussion in an issue first.
- **Tests:** new code comes with Catch2 tests under `tests/`. Report test results exactly as they
  ran.
- **Privacy:** never commit logs, crash dumps, traces, build output, personal paths or account
  names. Redact your home directory and user name from anything you attach to an issue.

## Pull requests

1. Fork the repository and create a branch for your change.
2. Build and run the tests with at least one preset (`cmake --workflow --preset win-msvc-ci` or
   a Linux workflow preset).
3. Keep each pull request focused on one change and describe what it does and how you tested it.
4. Make sure every commit is signed off.
