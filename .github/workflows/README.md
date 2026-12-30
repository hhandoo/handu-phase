# CI workflows

`ci.yml` runs on pushes to `main`, on pull requests, on manual dispatch and weekly (for the
longer fuzz runs):

- **checks** (ubuntu-24.04 and windows-2025): names and personal paths, SPDX headers, banned
  functions, action pins, core includes, and the tests of the checks themselves.
- **dependencies** (ubuntu-24.04): configures with `HP_FETCH_ALL_DEPENDENCIES=ON`, which fetches
  every dependency declared in `cmake/Dependencies.cmake` from upstream (this job needs network
  access) and stops if any clone is not at its pinned commit or its tree is not clean.
- **windows** (windows-2025): MSVC debug, MSVC release, MSVC AddressSanitizer and clang-cl
  release builds with tests (including the scanner process tests and the planted-library matrix),
  followed by the import check (core test binary and `hp-render` against the run-time allow-list,
  the platform and project file-system test binaries against the platform allow-list) and the
  hardening check on the test binaries, `hp-render`, `hp-timing-harness`, `hp-scanner.exe` and the
  plugin and scanner test binaries. AddressSanitizer builds do not set `/DEPENDENTLOADFLAG`, so the
  hardening check skips only that flag for them.
- **windows-ui** (windows-2025): installs Qt 6.12.1 for MSVC (only the `qtbase` and `qtdeclarative`
  archives and the licence texts of their source tarballs (plus the qtsvg source tarball, whose LICENSES folder holds texts that the qtbase licence data cites), with `tools/ci/fetch_qt.py` from the
  files pinned by SHA-256 in `tools/ci/qt-6.12.1-msvc2022_64.json`), builds `handuphase.exe` and
  `hp_ui_tests.exe` with `HP_BUILD_UI=ON` (MSVC release), runs the UI tests (ctest label `ui`) on
  the offscreen platform, checks the imports of both executables against the UI allow-list
  (`check_osfree.py --ui-binary`: run-time and platform libraries plus the allowed Qt modules) and
  checks their hardening flags.
- **fuzz-scan** (windows-2025): a clang-cl build with `HP_BUILD_FUZZERS=ON` and two minutes of
  libFuzzer on each of the scanner-protocol and scan-cache decoders, starting from their seeds.
- **linux** (ubuntu-24.04): GCC release, Clang with AddressSanitizer and
  UndefinedBehaviorSanitizer, and Clang with ThreadSanitizer, through the CMake workflow presets,
  followed by the import check on the core test binary and `hp-render`.
- **kill test**: the MSVC release and GCC release legs also run `tests/kill/kill_test.py` with
  1000 kills of a process that saves a project in a loop; every kill must leave the old or the
  new document, never a damaged one. ctest runs the same test with fewer kills.
- **fuzz** (ubuntu-24.04): each project-format fuzz target built with clang, libFuzzer,
  AddressSanitizer and UndefinedBehaviorSanitizer (`-DHP_FUZZ=ON`), seeded from
  `tests/fuzz/corpus`, for 120 seconds per target (1800 seconds on the weekly schedule). A failing
  input is printed in base64.

Rules for every workflow. `tools/ci/check_action_pins.py` enforces the commit pins,
`persist-credentials: false` on every `actions/checkout` step, the presence of a top-level
`permissions:` block (and that `write-all` is never used), the absence of `pull_request_target`
and of `secrets.` references, and the `run:` expression rule; the rest is checked in review:

- Every `uses:` reference is pinned to a full 40-character commit hash, with the release tag as a
  comment. Only `actions/checkout` is used; other tools come from the runner image or apt, and
  the UI job downloads Qt with `tools/ci/fetch_qt.py` (files pinned by SHA-256, HTTPS only).
- Top-level `permissions: contents: read`, widened per job only where needed.
- No `pull_request_target`, no secrets, and `persist-credentials: false` on every checkout.
- No `${{ }}` expressions inside `run:` scripts: values reach scripts through `env:`, so that
  text such as a branch name can never become shell code.
- A concurrency group cancels superseded runs of the same branch or pull request.
- Every build, test and check step prints its exit code.

`HP_NAME_DENYLIST` is not set in CI: the deny-list is private, so `check_names.py` skips that part
and still checks for personal paths.

To update a pin, resolve the tag read-only, for example
`gh api repos/actions/checkout/git/ref/tags/<tag>`; if the result is an annotated tag
(`"type": "tag"`), dereference it with `gh api repos/actions/checkout/git/tags/<sha>`.
