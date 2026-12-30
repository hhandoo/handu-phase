# Roadmap

This page describes the order of work at a high level. It promises no dates. Plans change as the
work shows what is hard; changes to decisions are recorded in the [decision records](adr/README.md).

handuPHASE is in **milestone 2 (M2)**, which builds the foundations of the application on Windows,
with the core libraries also built and tested on Linux. Nothing in M2 is a release.

## M2 milestones

| Milestone | Content | Done when |
|---|---|---|
| **M2.0 Foundations** | Build system and presets for Windows and Linux; core library skeletons with checks that keep them free of OS and UI code; unit tests; CI on hosted runners with sanitizer legs; repository checks (pinned actions, banned functions, hardening flags, licence notices, names and personal paths); project documentation | CI is green on Windows and Linux, and each repository check is shown to fail on a deliberate violation |
| **M2.1 Measurement round** | Timing, device and latency measurements on a prepared reference machine with real audio and MIDI hardware, using tools that can attribute every missed deadline | Each measured goal has a recorded result, and the decision records are updated where results require it |
| **M2.2 Engine and Windows audio** | Render plan, scheduler, over/underrun accounting and latency calibration; WASAPI shared and exclusive back ends; device manager and recovery; command-line renderer; bit-exact render tests | Live graph edits run without dropouts on the reference machine; render hashes are checked in CI; recovery from device changes works in a guided session |
| **M2.3 Project format** | Canonical JSON document, migration framework, project file-system layer, atomic save and recovery, parser limits, fuzz targets | Random-kill tests leave no corrupt or missing documents; fuzz targets run in CI without open crashes; link and path-escape tests pass |
| **M2.4 CLAP hosting and scanner** | Plugin interface, CLAP adapter, placeholder node, scanner process with background start, bounded protocol and fingerprint cache, safe library loading | Crashes and hangs of test plugins are attributed correctly; the planted-library tests pass; unchanged plugin folders are not rescanned |
| **M2.5 UI shell** | Widgets shell with docking, one dense view (timeline peaks and meters) on the Qt Quick scene graph, accessibility tree for transport, track list and mixer, layout persistence | Frame-time goals are met on the reference machine at several display scales, or the fallback drawing path is started with recorded evidence |
| **M2.6 Release mechanics (dry run)** | Curated deployment, notices generated from the dependency list, source bundle, licence page and About box, the update check behind its off default, a network test of a clean installation | All release checks pass on a local dry run; with the update check off, no connections are made; nothing is published |

### Reference machine and owner's sessions

On 2026-12-30 the project owner decided that their development desktop is the reference machine
for audio timing and devices (RIG-A) and for UI frame times (RIG-B), once it is prepared to the
written checklist in [measurements/rig.md](measurements/rig.md) (ADR 0009 item 11). A run counts
as gate evidence only when its preparation record (`rig.txt`, written by
`tools/sessions/rig-check.ps1`) says `prepared: yes` and the High performance plan was active
during the runs. **No run has been made on the prepared machine yet**, so no gate below passes.
The machine's accepted limits (no loopback cable, no MIDI test devices, no integrated GPU, no
mixed-DPI monitors, no onboard audio device, Windows build 26300 outside the planned 24H2/25H2
window) leave the criteria that need that hardware BLOCKED.

The owner runs every session below with one command, `tools\sessions\run-all.ps1`
([tools/sessions](../tools/sessions/README.md#run-allps1)): it asks every question at the start,
runs the sessions in order, writes `RESULTS.md` with the next action, and resumes on the next
run (the cold start needs three boots). Exclusive mode runs only after the owner types `YES`;
traces need an elevated prompt, which no tool opens. The device receives digital silence only.

### M2.1 status

**DONE:**

- The reference machine is named and its preparation checklist is written
  ([measurements/rig.md](measurements/rig.md)); `rig-check.ps1` records the checklist (read
  only) and reports a check it cannot read as not met unless the owner confirms it by hand.
- The tools: `hp-timing-harness` with live-edit timing runs, `--events FILE` (every late start
  and deadline miss with its time, for matching with a trace) and the `--device-session` mode for
  the recovery session; the guided session scripts for every session below, and `run-all.ps1`,
  which runs them all with one command (tested end to end with `-Simulate`).
- Substitute runs on the same machine before it was prepared, at 480 frames in shared mode,
  recorded in [measurements/m2.1-timing.md](measurements/m2.1-timing.md). They led to the engine
  changes described under M2.2 and are **not** evidence.

**WAITS FOR THE OWNER'S SESSION** (all of it: `run-all.ps1`):

- Live-edit timing in shared mode at the device's 480-frame period, and in exclusive mode at
  256 frames (after the owner's `YES`), with a WPR trace per run when run elevated.
- Device recovery (takeover by an exclusive-mode stream, unplug and replug, default-device
  change, rate change).
- Cold start, UI frame times and screen readers: see M2.5.
- Updating the decision records where these results require it.

**BLOCKED:**

- Round-trip (loopback) latency, and latency calibration against a measured loop: no loopback
  cable.
- MIDI input timing and jitter: no MIDI test devices.
- Timing and recovery on an onboard audio device: the machine has none; only the USB audio
  interface is measured.
- Results on Windows 11 24H2 or 25H2: the machine runs build 26300; its results are labelled
  with that build.

### M2.2 status

**DONE (code):** the engine additions, the WASAPI back end, the device manager, `hp-render` and
the tests. The render hashes are checked by the unit tests and by `hp-render --expect-hash` in
CI; the device manager's recovery paths are tested against a scripted back end.

Two engine changes came from the substitute timing runs, which traced missed deadlines to
pre-empted helpers when every helper was woken for every block:

- Helper wake-ups: a block wakes only the helpers its plan can use, chains render without the
  pool, and the default helper count is sized to the performance cores, leaving out efficiency
  cores and second hardware threads; helpers are not pinned to cores. This lowers the chance of a
  stall but does not remove it: a pre-empted helper holding a node still holds up the block, a
  plan as wide as the helper count still wakes every helper, and each chosen helper that has
  parked costs the audio thread one wake-up call. A 10-minute device run with that fix alone
  still failed (2 late starts, 5 deadline misses; about nine in ten woken helpers arrived after
  the block was done, because the test graph's blocks cost well under 0.5 ms of their 10 ms).
- A cost gate (ADR 0007): a block below the larger of 25 % of its budget and 0.5 ms renders on
  the audio thread without waking any helper, and an expensive block asks for helpers in
  proportion to its cost. A block whose own cost reaches its budget makes the next block a
  one-off parallel probe, so a step above the budget costs one late block instead of two.
  `hp-timing-harness` prints the gate counters; `--node-cost-us N` makes the test graph heavier
  so that the parallel path is exercised on the device, and `--insert-cost-us N` makes only the
  edited insert node heavier, so that the cost changes with every edit.

With both changes, the substitute runs at 480 frames (in
[measurements/m2.1-timing.md](measurements/m2.1-timing.md)) passed: short runs had no xruns on
the plain graph, no deadline misses on a 32 x 400 us graph that one thread cannot finish in time
(one of two runs had 4 late starts), and no xruns while a 3 ms insert node switched the gate
20 times; ten-minute runs passed with no xruns with the default and with 19 helpers on the plain
graph and with a heavier graph rendered in parallel, where the same run had 19 to 35 deadline
misses before the fixes. These runs were not made on the prepared machine and are **not**
evidence.

**WAITS FOR THE OWNER'S SESSION** (`run-all.ps1`):

- The gate "live graph edits run without dropouts on the reference machine": the shared-mode
  480-frame and exclusive-mode 256-frame timing runs on the prepared machine, run elevated so
  that WPR traces attribute any remaining event.
- The gate "recovery from device changes works in a guided session": the device-recovery stage
  with the USB audio interface (takeover, unplug and replug, default-device change, rate
  change). The default-device step needs a second output device.

**BLOCKED:**

- Latency calibration against a measured loop: no loopback cable.
- Recovery on an onboard audio device: the machine has none.

### M2.5 status

**DONE:** the shell (`handuphase`, built with `HP_BUILD_UI=ON`) with docks for the transport,
track list and mixer around the timeline, which fills the rest of the window; it opens a project
folder read-only and runs the engine without an audio device. The dense view (timeline peaks from
the peak cache, and level meters fed through lock-free rings) is drawn on the Qt Quick scene
graph. Accessibility names, roles and values, layout persistence and the measure mode are in
place and tested on the offscreen platform. Frame-time runs at three display scales and three
starts are recorded in [measurements/m2.5-ui.md](measurements/m2.5-ui.md); they were made on the
same machine (one 3840x2160 monitor at 175 %, discrete GPU) before it was prepared to the
checklist, so they are a substitute and not gate evidence, although they meet the goal there.

The CI job `windows-ui` passes on GitHub. It installs Qt with
`tools/ci/fetch_qt.py`, which downloads only the archives pinned by SHA-256 in
`tools/ci/qt-6.12.1-msvc2022_64.json` and checks every digest before extracting anything; no
package index is involved.

**WAITS FOR THE OWNER'S SESSION** (`run-all.ps1`):

- The frame-time gate: the six runs of m2.5-ui.md (`QT_SCALE_FACTOR` 1.0, 1.5 and 2.0, window
  and full screen) on the prepared machine.
- Cold start: the first frame under 1.5 s after process creation, after a reboot, with the High
  performance plan, in each of three runs: the same command after each of three reboots.
- Narrator and NVDA announce the track names, the arm, mute and solo states and the fader
  values. Until then the accessibility tree is checked by the UI tests only.

**BLOCKED:**

- Frame times on an integrated GPU or on a switch between GPUs: no integrated GPU.
- Frame times and layout when a window moves between monitors of different scales: no
  mixed-DPI monitors. Other uniform scales are covered by `QT_SCALE_FACTOR` on top of 175 %.

### M2.6 status

**DONE (as a dry run, nothing published):**

- The update check (ADR 0012): version and response handling, policy and stored state
  (`src/core/update`); the Windows request through WinHTTP (`src/platform/win`), which only the
  application links; and in the UI the first-start question with two equal choices and nothing
  pre-selected, the settings switch (File > Settings) with "Check now" and "Open releases page",
  and a notice-only result whose "View release" button opens an address assembled from the fixed
  repository address and the validated tag. The check runs on a background thread after
  start-up. A loopback test records the exact request; UI tests cover the question, the switch and
  the notice with a fake probe.
- The curated deployment with its allow-list, now including `handuphase.exe` and its Qt
  libraries; the SBOM and notices; the About box and the licence page, which show the package's
  generated `NOTICES.txt` (checked byte for byte by the dry run); the socket check of every
  shipped program, including the real application on the offscreen platform with the update
  check off (first start unanswered, and "Leave off" stored); the reproducible source bundle
  (`tools/release`, [release.md](release.md)). The application loads Qt plug-ins only from its
  own folder; the plug-in path variables and `-platformpluginpath` are ignored, which the dry run
  checks.
- Signing (D-65, 2026-12-30): releases ship unsigned, with SHA-256 checksums, until a signing
  service is chosen. The signed-swap test (`tools/release/signed_swap.ps1`) ran on a UI package
  from the dry run and passed: with every program and DLL signed by a throwaway self-signed test
  certificate and `Qt6Core.dll` replaced by an unsigned copy, every program still starts
  ([measurements/m2.6-signed-swap.md](measurements/m2.6-signed-swap.md)). The certificate is
  created and deleted by the test, never used for a release and never published. The dry run
  lists the test as "run separately".
- The result "no connections with the update check off" comes from sampling the socket tables
  while the application runs on the offscreen platform with the software Qt Quick back end. That
  sampling cannot see sockets that open and close between two samples, or name lookups that the
  system resolver makes on the application's behalf, so the gate "with the update check off, no
  connections are made" stays open until the packet capture (BLOCKED, below) is done.
- CI: the job `release-dry-run` runs the dry run without the UI on every push, and `windows-ui`
  runs it with the UI; both pass on GitHub.

**BLOCKED:**

- Packet capture of a clean installation, and the capture of the real request to
  `api.github.com`: they need an isolated clean test machine or Windows Sandbox, with
  administrator rights on it. None has been approved, and the reference machine is not used for
  it. Until then the gate "with the update check off, no connections are made" stays open.

## Not in M2

- Plugin formats other than CLAP.
- Plugin host processes beyond what is needed to measure their cost (see ADR 0005).
- Linux and macOS audio back ends and releases (the Linux core is built and tested in CI).
- Any public release or signed binary.
- Any network feature other than the optional update check.

## After M2

In broad terms: a first usable Windows release (recording, editing, mixing, CLAP plugins), then
more plugin formats, isolated plugin hosting, and the Linux and macOS ports. Each step gets its own
plan when M2 is done.
