# Reference machine (RIG-A and RIG-B)

Decided by the project owner on 2026-12-30 (ADR 0009 item 11): the owner's development desktop is
the reference machine for audio timing and device tests (RIG-A) and for UI frame times (RIG-B),
**once it is prepared to the checklist below**. A run counts as reference evidence only when the
preparation record written at the start of that run shows every check met. Runs recorded before
this decision in [m2.1-timing.md](m2.1-timing.md) and [m2.5-ui.md](m2.5-ui.md) were made on the
same machine without that record; they stay labelled as substitute runs and are not gate
evidence.

## The machine

| Part | Value |
|---|---|
| Operating system | Windows 11 Pro, build 26300 |
| Processor | i7-12700K, hybrid: 8 performance cores with two hardware threads each and 4 efficiency cores (20 logical processors) |
| Memory | 64 GB |
| Graphics | one discrete GPU; no integrated GPU |
| Display | one 3840x2160 monitor at 175 % system scale |
| Audio | a USB audio interface; WASAPI shared mode gives a 480-frame (10 ms) period at 48 kHz |

## Preparation checklist

Each check is made before a measurement session, and its state is written down with the
results. `tools/sessions/rig-check.ps1` records the state: it needs no administrator rights,
changes no setting, prints what it found and writes the same record as `rig.txt` in the
session's output folder. A check it cannot read is reported as unknown, not as met, and makes
the record say `prepared: no`, unless the owner confirms that check's state by hand when the
script asks; the record then says so. The session scripts in `tools/sessions` run rig-check
first and also record the power plan in effect during their runs; a session counts as prepared
only when `rig.txt` says `prepared: yes` and High performance was active during the runs.

| Check | Required state | What is recorded and how |
|---|---|---|
| Power plan | High performance | the active power scheme (name and GUID), read from the power configuration. The session scripts switch to High performance for their runs and restore exactly the plan that was active (they change nothing when High performance is already active), and record the plan at the start and the end of the runs |
| Power source | on AC | whether the machine runs on AC power, read from the system power status |
| Quiet machine | no builds, no other heavy applications | the processes using the most processor time and memory at the start, the processor load over a short sample, and a free-text note from the owner of anything else running |
| Wi-Fi and Bluetooth | off | the radio state as Windows reports it, and the wireless and Bluetooth adapters; the owner turns them off by hand, the script only reads the state, and asks the owner to confirm it by hand when the radio state cannot be read |
| Antivirus real-time protection | recorded (either state) | whether real-time protection is on or off, as far as it can be read without elevation; otherwise unknown with a note from the owner |
| Device rate | 48 kHz | the rate and period of the shared-mode stream that `hp-timing-harness` opens on the output device in a 2 s probe (digital silence); the timing session probes the device it measures. UI sessions, which use no audio device, record "not probed" |
| Performance trace | available when the session is elevated | whether the prompt is elevated and the Windows performance recorder (`wpr`) is present; only an elevated session can record an ETW trace, so an unelevated run records "no trace" |
| Trusted branch | trusted branches only | the commit, the branch and whether the working tree is clean; pull requests from forks are never built or run on the machine |
| Machine identity | for comparison between sessions | Windows build, processor, logical processor count, memory, display resolution and scale, and the time of the record |

The record contains no account names or home folders, and names no product: the processor by
its model number, the audio device by its rate and period, antivirus products and Bluetooth
adapters by number. It does list process names as Windows reports them. The programs' own logs
(`*.log`) next to it can contain the audio device's name and the output folder's path; they are
kept with the results but are not published.

## Sessions

The project owner runs all of these sessions with one command, from the repository folder:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sessions\run-all.ps1
```

It asks every question at the start (the trusted branch, the checks rig-check cannot read,
whether to go on if the rig is not prepared, whether exclusive-mode tests are allowed, which
hands-on parts to do now), then runs the rig check, cold start, device recovery and the screen
readers, says when the owner can walk away, and runs the UI frame-time and timing sessions.
It writes `RESULTS.md` with every stage's result and the next action, and the same command
resumes what is left, for example the cold-start runs after each reboot. Each session still
writes its own `rig.txt` at its start, so every result keeps the record of its own session;
the up-front answers never make a rig prepared that fails a check rig-check can read. No tool
elevates a prompt: for traces, the owner starts run-all from an elevated prompt.
`HP_ALLOW_EXCLUSIVE_TEST=1` is set only by run-all, only after the owner types `YES`, and only
for the exclusive-mode child processes; the single scripts never set it. The device receives
digital silence only. See [tools/sessions](../../tools/sessions/README.md#run-allps1).

The sessions, each a guided script in [tools/sessions](../../tools/sessions/README.md) that
run-all runs and that can also be run alone:

- **Live-edit timing, shared mode** (`timing-session.ps1`): the runs of
  [m2.1-timing.md](m2.1-timing.md) at the device's 480-frame shared-mode period.
- **Live-edit timing, exclusive mode, 256 frames** (`timing-session.ps1` with
  `HP_ALLOW_EXCLUSIVE_TEST=1`, which run-all sets after the owner's `YES`): after the shared-mode runs,
  `hp-timing-harness --mode exclusive --period 256`. Exclusive mode stops all other audio on the
  device while it runs.
- **Elevated trace session** (run-all or `timing-session.ps1` started from an elevated prompt): the same
  runs with a WPR trace recorded per run and `--events FILE`, so that every late start or
  deadline miss can be matched with the trace.
- **UI frame times** (`ui-frame-session.ps1`): the runs of [m2.5-ui.md](m2.5-ui.md), repeated on
  the prepared machine. Scales other than 175 % come from `QT_SCALE_FACTOR` for that run only.
- **Cold start** (`cold-start-session.ps1`, once after each of three reboots; run-all runs it
  first in a boot in which the application has not started): with the High
  performance plan, the application's first frame must come less than 1.5 s after process
  creation in every run.
- **Device recovery, guided** (`device-recovery-session.ps1`): recovery of the device manager
  when another application takes the device in exclusive mode, when the USB audio interface is
  unplugged and plugged back in, when the default device changes and when the device rate
  changes.
- **Screen readers, guided** (`screen-reader-session.ps1`): Narrator and NVDA announce the track
  names, the arm, mute and solo states and the fader values.

## Known limits

The owner accepted these limits. The criteria they affect stay **BLOCKED** for lack of hardware
and are not met by any run on this machine.

| Limit | Criteria left BLOCKED |
|---|---|
| No loopback cable | round-trip (loopback) latency and latency calibration against a measured loop |
| No MIDI test devices | MIDI input timing and jitter |
| No integrated GPU | frame times on an integrated GPU, and on a switch between GPUs |
| No mixed-DPI monitors | frame times and layout when a window moves between monitors of different scales; other uniform scales are covered by `QT_SCALE_FACTOR` on top of 175 % |
| No onboard audio device | timing and recovery on an onboard audio device; only the USB audio interface is measured |
| Windows build 26300, outside the planned 24H2/25H2 window | results on Windows 11 24H2 or 25H2; results from this machine are labelled with its build |
