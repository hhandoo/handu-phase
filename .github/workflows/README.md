# CI workflows

`ci.yml` runs on pushes to `main`, on pull requests, on manual dispatch and weekly (for the
longer fuzz runs):

- **checks** (ubuntu-24.04 and windows-2025): names and personal paths, SPDX headers, banned
  functions, action pins, core includes, and the tests of the checks themselves.
- **windows** (windows-2025): MSVC debug, MSVC release and clang-cl release builds with tests,
  followed by the import check and the hardening check on the core test binary.
- **linux** (ubuntu-24.04): GCC release, Clang with AddressSanitizer and
  UndefinedBehaviorSanitizer, and Clang with ThreadSanitizer, through the CMake workflow presets,
  followed by the import check on the core test binary.
- **kill test**: the MSVC release and GCC release legs also run `tests/kill/kill_test.py` with
  1000 kills of a process that saves a project in a loop; every kill must leave the old or the
  new document, never a damaged one. ctest runs the same test with fewer kills.
- **fuzz** (ubuntu-24.04): each fuzz target built with clang, libFuzzer, AddressSanitizer and
  UndefinedBehaviorSanitizer (`-DHP_FUZZ=ON`), seeded from `tests/fuzz/corpus`, for 120 seconds
  per target (1800 seconds on the weekly schedule). A failing input is printed in base64.

Rules for every workflow. `tools/ci/check_action_pins.py` enforces the commit pins, the presence
of a top-level `permissions:` block (and that `write-all` is never used), the absence of
`pull_request_target` and of `secrets.` references, and the `run:` expression rule; the rest is
checked in review:

- Every `uses:` reference is pinned to a full 40-character commit hash, with the release tag as a
  comment. Only `actions/checkout` is used; tools come from the runner image or apt.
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
