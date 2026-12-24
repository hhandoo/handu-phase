# ADR 0011: Windows platform baseline

## Status

Accepted as working decision 2026-12-24. The exact minimum Windows 11 build is not fixed yet.

## Context

Windows 10 has reached the end of mainstream support, Qt's support for it ends with a specific
release line, and the newer Windows MIDI stack targets Windows 11. Every shipped component must
keep receiving security fixes for the versions the project supports.

## Decision

- **Supported:** Windows 11, x64. The minimum build is fixed once MIDI testing on older Windows 11
  builds is done.
- **Windows 10 (22H2):** best effort only, on the last Qt release line that supports it, and only
  while open-source patch releases for that line are published. MIDI there uses the WinMM path
  only; features that need the newer MIDI stack (virtual ports, MIDI 2.0) are not promised.
- The reference machine for performance testing runs Windows 11.
- Windows on ARM is not planned yet.

## Consequences

- The project relies only on components that still receive security fixes, uses one modern MIDI
  stack where it is available and keeps the test matrix small.
- Users who stay on Windows 10 get no guaranteed support.
- Revisit if Qt publishes a longer open-source patch window for its Windows 10 release line, if
  user feedback shows a large Windows 10 share, or if the newer MIDI stack becomes available on
  Windows 10.
