# ADR 0005: Plugin process isolation

## Status

Proposed. The scanner isolation part is accepted as working decision 2026-12-24; the default
policy for running plugins (item 3) is still open and will be settled with measurements on
reference hardware.

## Context

Plugins are native code that runs with the user's full rights. A crash or a hang in a plugin
should not end the session. Running every plugin in its own process contains faults but costs
latency, CPU time and memory, and makes editor windows harder to integrate. The choice of default
should be based on measured cost.

## Decision

1. **Scanning is isolated now.** The scanner process (ADR 0004) has crash attribution,
   heartbeats, kill on timeout and runs in an OS job object. Its process-spawning, watchdog and
   messaging code is written so that plugin host processes can reuse it.
2. **A plugin host process is designed in now and shipped later.**
   - One shared-memory section per host process, with fixed-layout, pointer-free blocks per plugin
     instance for audio buffers and input and output event queues, allocated when the plugin is
     activated.
   - Two modes: **synchronous** (no added latency, a deadline inside the audio period, silence on
     a miss, and the miss is counted) and **pipelined** (one block of added latency, reported to
     delay compensation, for paths that are not monitored live).
   - The host's real-time thread joins the pro-audio scheduling class itself.
   - The host runs in a job object that is killed when the application closes. If it dies, the
     node becomes a placeholder with the last good state and the user can restart it.
   - Grouping options: one plugin per host, one track chain per host, or in-process for trusted
     plugins.
3. **Proposed default:** plugins run **in-process by default**, with **isolation per plugin on
   demand**, offered automatically after that plugin crashes or hangs, in pipelined mode where the
   path is not live.
4. **Editor windows of isolated plugins** are unowned top-level windows created by the host
   process, positioned and stacked to follow their placeholder. A watchdog detaches or kills a hung
   editor host. Embedding a window from another process into the main window is not offered in
   release builds.
5. **In-process faults** are caught only to save the project and offer a restart.
6. **Isolation is crash isolation, not a security sandbox**, and the user documentation says so.
   Shared-memory and event objects are unnamed and passed by handle with the least access needed;
   every value a host process writes is bounds-checked and copied once (ADR 0013). Restricted
   tokens and app containers stay opt-in until they have been tested with a wide range of
   third-party plugins.

## Consequences

- The process and IPC code is written once for the scanner and reused for hosts.
- With in-process as the default, the common case pays no isolation cost; users who need
  containment for a particular plugin get it without a global setting.
- Isolated editors are floating windows rather than embedded ones.
- Linux and macOS hosts will use their own shared-memory, wake-up and process-handle primitives;
  on those systems isolated editors are also floating windows.
- Revisit when the measurements on reference hardware are available, if unowned editor windows
  prove unacceptable to users, or if restricted tokens prove compatible with most plugins.
