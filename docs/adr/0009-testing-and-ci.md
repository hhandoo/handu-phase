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
11. **Reference machine:** timing, device and UI frame-time tests run on the project owner's
    development desktop, prepared for measurement to the written checklist in
    [measurements/rig.md](../measurements/rig.md). The same machine is the reference for audio
    timing and devices (RIG-A) and for UI frame times (RIG-B). A result counts as reference
    evidence only when the run's preparation record (`rig.txt`) shows the checklist was met. The
    machine runs only trusted branches, never pull requests from forks, never builds release
    artefacts and shares no caches with pull-request jobs. Its known limits are accepted: no
    integrated GPU, no mixed-DPI monitors (one 3840x2160 monitor at 175 %; other scales come from
    `QT_SCALE_FACTOR` on top of it), no onboard audio device, no loopback cable and no MIDI test
    devices, and a Windows build outside the planned 24H2/25H2 window.

## Consequences

- Tiered references avoid false failures across compilers, but there is no bit-identity guarantee
  across platforms.
- Timing, device and UI frame-time criteria are gated on runs made on the prepared development
  desktop. Because it is also a development machine, every run records its preparation state, and
  a run made while the machine was not prepared does not count.
- Criteria that need hardware the machine lacks stay BLOCKED: loopback latency (no loopback
  cable), MIDI timing (no MIDI test devices), integrated-GPU and mixed-DPI frame times, and
  behaviour on an onboard audio device. Results on Windows 24H2/25H2 need another machine.
- Exclusive-mode and elevated (performance trace) sessions are run by the project owner, who
  sets `HP_ALLOW_EXCLUSIVE_TEST=1` and elevates the prompt themselves; no tool does either.
- Linux legs run from the start; macOS legs are added with the macOS port.
- Revisit if a sanitizer proves unusable, if screenshot tests are not deterministic across
  renderers, if the prepared development desktop cannot give stable results, or if a dedicated
  reference machine becomes available.

## Revision

- 2026-12-30: item 11 names the project owner's prepared development desktop as the reference
  machine for timing, device and UI frame-time tests (RIG-A and RIG-B), with its accepted limits
  and the criteria they leave BLOCKED; the consequences were updated to match. The machine and
  its preparation checklist are described in [measurements/rig.md](../measurements/rig.md).
