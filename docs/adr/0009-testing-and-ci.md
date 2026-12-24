# ADR 0009: Testing and CI

## Status

Accepted as working decision 2026-12-24.

## Context

Many of the project's goals can only be checked by automation: bit-exact renders, zero real-time
violations, saves that survive random process kills, parser fuzzing, frame times and performance
on reference hardware. Hosted CI machines have no audio devices and are too noisy for timing
tests.

## Decision

1. **Unit-test framework:** Catch2 v3.
2. **Render tests** through a command-line renderer. **Tier 1:** bit-exact on the same build and
   platform (two runs, and the UI path against the command-line path). **Tier 2:** within a small
   tolerance across compilers and platforms. Reference files are hashed and stored outside the
   main repository history.
3. **Fixture projects** for every schema version, with script-generated media only.
4. **Real-time checker** (ADR 0007) active across the whole debug test suite. Sanitizer legs:
   AddressSanitizer and UndefinedBehaviorSanitizer, ThreadSanitizer, and a real-time sanitizer
   where available on Linux; MSVC debug, release and AddressSanitizer, and clang-cl on Windows.
5. **Stress and property tests:** live graph edits against a simulated device clock; random process
   kills during save on every operating system; save-load-save byte identity over the fixture
   corpus and over generated valid documents.
6. **Fuzzing:** a fuzz target for every importer and every decoder of untrusted data from its first
   commit, time-boxed per pull request and longer nightly.
7. **Plugin tests:** a conformance suite for built-in plugins, an external CLAP validator and a
   collection of intentionally faulty plugins (ones that crash while loading, while processing or
   when their editor opens, and ones that hang) to exercise the scanner and process isolation.
8. **UI tests:** headless tests of the command interface; screenshot tests at several display
   scales with Qt's offscreen platform; accessibility-tree tests on a Windows client machine.
9. **Network test:** a scripted session on a clean installation, with traffic monitoring, checks
   the offline promise (see [privacy.md](../privacy.md)).
10. **CI hygiene:** pinned runner images; actions pinned to full commit hashes with a check that
    rejects tag references; read-only token permissions by default; no privileged workflows on
    untrusted pull-request code; licence and notice checks that fail on gaps; a name and
    personal-path check; banned-function and hardening checks (ADR 0013).
11. **Reference machine:** timing and device tests run on a self-hosted Windows machine prepared
    for measurement. It runs only trusted branches, never pull requests from forks, never builds
    release artefacts and shares no caches with pull-request jobs.

## Consequences

- Tiered references avoid false failures across compilers, but there is no bit-identity guarantee
  across platforms.
- Timing and device criteria can only be gated once the reference machine exists.
- Linux legs run from the start; macOS legs are added with the macOS port.
- Revisit if a sanitizer proves unusable, if screenshot tests are not deterministic across
  renderers, or if a self-hosted reference machine cannot be provided.
