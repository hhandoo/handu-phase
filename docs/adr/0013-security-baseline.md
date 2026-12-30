# ADR 0013: Security baseline

## Status

Accepted as working decision 2026-12-24. The rules apply to all code from the first commit.

## Context

The application runs native code written by other people (plugins), reads project folders that
travel between users, exchanges data with its own helper processes through shared memory, and its
release binaries come from CI. Hostile project content and DLLs placed where they get loaded by
accident are the threats we expect first. These rules are fixed now so that they
do not have to be retrofitted.

## Decision

1. **Library and plugin loading.** The first call in every executable restricts the DLL search
   path to the system defaults; if that fails, the program stops. Plugins and their dependencies
   load only by absolute path, searching only the plugin's own folder and the system folders.
   Helper processes start with an explicit, safe current directory. The load-time search flag
   of each binary is chosen from a planted-library test matrix. Releases install into a protected
   folder. Qt's configuration and plugin paths are fixed and not read from environment variables.
2. **Untrusted input uses total, bounded decoders.** This covers projects, presets, media, MIDI,
   archives, scanner output, shared-memory sections and the update response. A decoder looks at a
   length before it reads the data behind it, stays inside a fixed memory allowance, verifies
   every type and value range, and never relies on accessors that throw or on unchecked casts.
   Its running time grows linearly with the input and its arithmetic cannot overflow. A fuzz
   target, run with the same limits as production, lands in the same commit as the decoder.
3. **One project file-system layer** (ADR 0006): relative to the project folder, no links out of
   it, no writes through hard links, exclusive creation under random names, atomic replacement,
   and recovery that only moves files aside. External media paths are local by default; network
   and device paths need the user's confirmation.
4. **Paths** are UTF-16 at the Windows API and UTF-8 elsewhere. No narrow code-page paths, no
   fixed-size path buffers, no silent truncation; every API that returns a required size goes
   through a checked wrapper.
5. **Inter-process communication.** Objects are unnamed and passed by handle with least access.
   The peer process is treated as an attacker: any offset or count it supplies is range-checked
   before use, and strings it supplies are limited to a fixed length and copied out exactly once. Non-finite audio from a
   plugin is replaced by silence and counted.
6. **Processes.** Command lines are built by one quoting helper. Every security-relevant system
   call result is checked. Job objects always kill on close and set limits. Isolation is described
   as crash isolation, never as a sandbox.
7. **Plugin trust.** The user documentation states clearly that a plugin is software from a
   third party: it has the same rights as the user, handuPHASE does not vet it, and it can open
   network connections of its own.
8. **Local data.** Crash reports stay on the machine as plain text, with the account name and home
   folder stripped out;
   memory dumps only on request; nothing is sent by the application. Logs are capped and rotated.
   Projects store no absolute paths of the user's machine unless needed for external media, and an
   export option strips metadata. Issue templates ask for redacted reports.
9. **Toolchain.** Warnings as errors, compiler and linker hardening flags on every platform and
   sanitizers in CI. A CI check bans unsafe C functions (for example `atoi`, `sscanf`, `strcpy`,
   the `sprintf` family and `system`) and narrow-character path APIs. A release check verifies the
   hardening flags of every shipped binary.
10. **Supply chain and release.** Dependencies are pinned by full commit hash. Each release has a
    software bill of materials checked against the dependency list, and a written patch policy.
    CI actions are pinned to full commit hashes with read-only default permissions. Releases are
    built only in CI, never on a workstation or on the reference machine (ADR 0009 item 11), and
    are published with checksums and provenance attestation. Two-factor authentication, branch and tag
    protection and private vulnerability reporting are in place before contributions are
    accepted.
11. **Code signing.** Releases ship unsigned, with SHA-256 checksums, until a signing service is
    chosen (D-65); every unsigned release says that it is unsigned. No signature or hash check may
    prevent a user from replacing a Qt library (ADR 0001); the signed-swap test
    ([release.md](../release.md#signed-swap-test)) checks this with a local, throwaway,
    self-signed test certificate in the current user's store, which the test creates and deletes
    and which is never used for a release or published.
12. **Update check** as described in ADR 0012.
13. **Local control interfaces** (remote control, scripting, network sync) are off by default
    and, if offered, use owner-only local channels rather than open network ports.

## Consequences

- The first milestones carry extra work (a file-system layer, bounded decoders, CI checks) in
  exchange for not retrofitting defences against the most likely attacks.
- Rules 1 and 9 get Linux and macOS equivalents when those ports start.
- Revisit if a test shows that a rule is not sufficient, if a portable (unpacked) distribution
  format is wanted, or when a signing service is chosen.

## Revision

- 2026-12-30: item 11 records decision D-65: releases are unsigned with SHA-256 checksums until a
  signing service is chosen, and a throwaway self-signed test certificate is approved only for
  the signed-swap test.
