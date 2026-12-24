# ADR 0003: Windows audio and MIDI back ends

## Status

Accepted as working decision 2026-12-24.

## Context

Windows is the first platform. Low latency and robust handling of devices that appear, disappear
or change are core requirements. Windows offers several audio and MIDI interfaces with different
latency, multi-client behaviour and version coverage. Some driver interfaces used for low-latency
audio come with their own licence terms, which need separate review before any code for them is
written.

## Decision

1. **Default audio back end:** WASAPI shared mode with the low-latency client interface and an
   event-driven callback. If the system has locked the engine period, the back end uses the locked
   period and tells the user.
2. **Low-latency audio back end:** WASAPI exclusive mode, event-driven, with an aligned-period
   negotiation and a visible fallback to shared mode.
3. **Duplex:** input and output on the same device are driven from one event where possible;
   otherwise an adaptive drift compensator bridges the two clock domains.
4. **MIDI:** WinMM first, because it is available on every supported Windows version. A Windows
   MIDI Services back end is added and preferred where the service is present, for multi-client
   access, virtual ports and better timestamps.
5. **Not planned:** kernel-streaming, DirectSound and WinMM audio back ends.
6. **Other driver interfaces** that carry their own licence terms are not part of any build. Adding
   one needs its own decision record after licence review; it would be a separately built,
   optional module that is off by default.

## Consequences

- Owning the WASAPI back end gives full control of device invalidation and period policy, at the
  cost of development time.
- The smallest buffer sizes may not be reachable through WASAPI exclusive mode on every device;
  the achievable latency is measured per device rather than assumed.
- The same back-end interface (ADR 0002) is shared with the later Linux and macOS back ends;
  Windows MIDI Services stays a Windows-only module.
- Revisit if exclusive mode proves unable to meet the latency goals on reference hardware, or if
  Windows MIDI Services availability or redistribution terms change.
