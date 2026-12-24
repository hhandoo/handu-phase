# ADR 0002: Audio engine and back-end abstraction

## Status

Accepted as working decision 2026-12-24.

## Context

The engine has to be real-time safe in a way that can be checked automatically, deterministic
offline, multicore, editable while it plays, and usable without any operating system or UI code
(for tests and headless rendering). Existing engines and I/O libraries that were considered put
their own threading, locking or conversion layers between the engine and the device, or do not
cover hot-plug and device-invalidation recovery.

## Decision

1. **Own engine** in `hp_engine`: C++20, no operating-system or UI-toolkit headers, enforced by an
   include and import check in CI. The C and C++ runtime libraries are the only allowed imports.
2. **Own back-end interface** in the platform layer:
   - enumeration with stable device IDs (kept in user settings, not in projects), channel names
     and supported rates and periods;
   - opening a stream with a processing callback that receives input and output channels, the
     frame count, the device sample time, the host clock time and over/underrun flags;
   - device events (added, removed, default changed, invalidated, rate changed) delivered to a
     non-real-time device-manager thread, never to the callback;
   - hooks that let engine worker threads join the operating system's pro-audio scheduling class.
3. **Block model:** the block size is a per-call parameter up to a configured maximum. An adapter
   FIFO absorbs drivers that deliver varying frame counts. Events and automation are looked up by
   absolute sample time.
4. **Recovery:** on a back-end error the callback outputs silence and sets a flag. The device
   manager reopens the device (the same device, then the default device, then asks the user). The
   engine keeps its graph and transport; a sample-rate change reconfigures plugins off the
   real-time thread; a recording in progress is closed with a marker.
5. **Latency:** latency figures reported by a device are treated as hints. Recording alignment
   uses a per-open loopback calibration where a loopback path exists; otherwise the reported
   value is used and shown to the user as uncalibrated.
6. **Over/underrun accounting:** the engine counts buffer overruns, late callback starts and
   stream discontinuities itself instead of relying only on driver flags.
7. Third-party audio I/O libraries may be used as references, not as the abstraction.

## Consequences

- The project owns the difficult parts (device invalidation, period negotiation, scheduling
  priority, duplex clocking) and must write and maintain one back end per operating system.
- The same interface carries the Windows back ends first and Linux and macOS back ends later.
- Render determinism and the no-OS rule can be tested on every CI platform.
- Revisit if the scheduler cannot keep its real-time budget at small buffer sizes, or if a
  permissively licensed I/O library gains hot-plug and recovery with acceptable threading (then as
  one back end, not as the abstraction).
