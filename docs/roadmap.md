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

### M2.2 status

The engine additions, the WASAPI back end, the device manager, `hp-render` and the tests are in
place. The render hashes are checked by the unit tests and by `hp-render --expect-hash` in CI;
the device manager's recovery paths are tested against a scripted back end. Not yet done: the
timing goal for live graph edits needs the reference machine. `hp-timing-harness` is written
for it but **has not yet been run there**, and results from any other machine (including its
`--simulate` mode) are not evidence. The guided recovery session with real devices is also
still open. The helper wake-up fix (a block wakes only the helpers its plan can use, chains
render without the pool, and the default helper count is sized to the performance cores,
leaving out efficiency cores and second hardware threads; helpers are not pinned to cores)
came from the M2.1 timing run, which traced missed deadlines to pre-empted helpers when every
helper was woken for every block. The fix lowers the
chance of a stall but does not remove it: a pre-empted helper holding a node still holds up the
block, and a plan as wide as the helper count still wakes every helper. Each chosen helper that
has parked costs the audio thread one wake-up call, so when the helpers' spin window is shorter
than the callback period a block makes up to one call per chosen helper. A 10-minute device run
with that fix still failed (2 late starts, 5 deadline misses; about nine in ten woken helpers
arrived after the block was done, because the test graph's blocks cost well under 0.5 ms of
their 10 ms). Parallel rendering is therefore now gated on measured block cost: a block below
the larger of 25 % of its budget and 0.5 ms renders on the audio thread without waking any
helper, and an expensive block asks for helpers in proportion to its cost (ADR 0007).
A block whose own cost reaches its budget makes the next block a one-off parallel probe, so a
step above the budget costs one late block instead of two. `hp-timing-harness` prints the gate
counters; `--node-cost-us N` makes the test graph heavier so that the parallel path is
exercised on the device, and `--insert-cost-us N` makes only the edited insert node heavier, so
that the cost changes with every edit. Short device runs (60 s each, on a development machine,
not the reference machine, so not evidence) with the gate: the plain graph ran every block on
the audio thread with no xruns; a 32 x 400 us graph (about 12.8 ms of node work per 10 ms
block, which one thread cannot finish in time) rendered every block in parallel with no
deadline misses in two runs, one of which had 4 late starts while the helpers kept the machine
busy; and a 3 ms insert node switched the gate 20 times over 20 edits with no xruns. Ten-minute
device runs with the gate then passed with no xruns, with the default and with 19 helpers on the
plain graph and with a heavier graph rendered in parallel; before the fixes the same run had
19 to 35 deadline misses. These runs are recorded in
[measurements/m2.1-timing.md](measurements/m2.1-timing.md) as a RIG-A substitute at a 480-frame
period; they are not evidence, and the gate stays open until the runs are made on the reference
machine at 256 frames.

### M2.5 status

**DONE:** the shell (`handuphase`, built with `HP_BUILD_UI=ON`) with docks for the transport,
track list and mixer around the timeline, which fills the rest of the window; it opens a project
folder read-only and runs the engine without an audio device. The dense view (timeline peaks from
the peak cache, and level meters fed through lock-free rings) is drawn on the Qt Quick scene
graph. Accessibility names, roles and values, layout persistence and the measure mode are in
place and tested on the offscreen platform. Frame-time runs at three display scales and three
cold starts are recorded in [measurements/m2.5-ui.md](measurements/m2.5-ui.md) as a RIG-A
substitute for RIG-B (one 3840x2160 monitor at 175 %, discrete GPU); they meet the goal there.

**BLOCKED:**

- The frame-time gate itself, until the same runs are made on RIG-B (the reference machine is
  not available).
- Screen-reader sessions with Narrator and NVDA, for the project owner; the accessibility tree is
  checked by the UI tests only.

The CI job `windows-ui` passes on GitHub. It installs Qt with
`tools/ci/fetch_qt.py`, which downloads only the archives pinned by SHA-256 in
`tools/ci/qt-6.12.1-msvc2022_64.json` and checks every digest before extracting anything; no
package index is involved.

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
- The result "no connections with the update check off" comes from sampling the socket tables
  while the application runs on the offscreen platform with the software Qt Quick back end. That
  sampling cannot see sockets that open and close between two samples, or name lookups that the
  system resolver makes on the application's behalf, so the gate "with the update check off, no
  connections are made" stays open until the packet capture (BLOCKED, below) is done.
- CI: the job `release-dry-run` runs the dry run without the UI on every push, and `windows-ui`
  runs it with the UI; both pass on GitHub.

**BLOCKED:**

- Packet capture of a clean installation, and the capture of the real request to
  `api.github.com`: they need administrator rights and a network-connected test machine.
- The signed-swap test: it needs a test signing certificate, and who signs releases is not
  decided (D-65).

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
