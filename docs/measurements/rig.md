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
session's output folder. A check it cannot read is reported as unknown, not as met.

| Check | Required state | What is recorded and how |
|---|---|---|
| Power plan | High performance | the active power scheme (name and GUID), read from the power configuration; the owner switches the plan and restores it afterwards |
| Power source | on AC | whether the machine runs on AC power, read from the system power status |
| Quiet machine | no builds, no other heavy applications | the processes using the most processor time and memory at the start, the processor load over a short sample, and a free-text note from the owner of anything else running |
| Wi-Fi and Bluetooth | off | the state of the wireless and Bluetooth adapters as Windows reports them; the owner turns them off by hand, the script only reads the state |
| Antivirus real-time protection | recorded (either state) | whether real-time protection is on or off, as far as it can be read without elevation; otherwise unknown with a note from the owner |
| Device rate | 48 kHz | the shared-mode format of the USB audio interface (rate, channels, period), read from the device's properties |
| Performance trace | available when the session is elevated | whether the prompt is elevated and the Windows performance recorder (`wpr`) is present; only an elevated session can record an ETW trace, so an unelevated run records "no trace" |
| Trusted branch | trusted branches only | the commit, the branch and whether the working tree is clean; pull requests from forks are never built or run on the machine |
| Machine identity | for comparison between sessions | Windows build, processor, logical processor count, memory, display resolution and scale, and the time of the record |

The record contains no account names or home folders.

## Sessions

The project owner runs these sessions on the prepared machine. Tools never set
`HP_ALLOW_EXCLUSIVE_TEST` or elevate a prompt themselves; the owner does both before starting
the session that needs them. The device receives digital silence only.

- **Live-edit timing, shared mode:** the runs of [m2.1-timing.md](m2.1-timing.md) at the device's
  480-frame shared-mode period.
- **Live-edit timing, exclusive mode, 256 frames:** the owner sets `HP_ALLOW_EXCLUSIVE_TEST=1`
  and runs `hp-timing-harness --mode exclusive --period 256`. Exclusive mode stops all other audio
  on the device while it runs.
- **Elevated trace session:** the same runs from an elevated prompt with a WPR trace recorded,
  with `--events FILE`, so that every late start or deadline miss can be matched with the trace.
- **UI frame times:** the runs of [m2.5-ui.md](m2.5-ui.md), repeated on the prepared machine.
  Scales other than 175 % come from `QT_SCALE_FACTOR` for that run only.
- **Cold start:** after a reboot, with the High performance plan, the application's first frame
  must come less than 1.5 s after process creation; three runs.
- **Device recovery (guided):** recovery of the device manager when another application takes
  the device in exclusive mode, when the USB audio interface is unplugged and plugged back in,
  when the default device changes and when the device rate changes.
- **Screen readers (guided):** Narrator and NVDA announce the track names, the arm, mute and
  solo states and the fader values.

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
