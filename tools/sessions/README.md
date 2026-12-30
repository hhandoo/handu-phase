# Guided measurement sessions

Windows PowerShell 5.1 scripts for the sessions that the project owner runs on the prepared
reference machine ([docs/measurements/rig.md](../../docs/measurements/rig.md)). Each script
prints what it is about to do and asks before each step (`y` yes, `s` skip, `q` quit), writes
everything to the folder given by `-Out` (by default a new timestamped folder under the current
directory) and needs no administrator rights unless stated.

Safety rules shared by every script:

- The audio device receives **digital silence only**.
- The only system setting a script changes is the **power plan**: it switches to High
  performance for the runs and restores exactly the plan that was active, in a `finally` block,
  before anything else, also when the session fails or is stopped with Ctrl+C. If High
  performance is already active, or the active plan cannot be read, the script changes nothing.
  Wi-Fi, Bluetooth, the device format and the default device are changed by you, by hand, when a
  step asks for it.
- No script sets `HP_ALLOW_EXCLUSIVE_TEST`. Exclusive-mode steps run only if you set it to `1`
  yourself before starting the script, and are skipped otherwise.
- No script elevates itself or registers anything to run at sign-in. Traces are recorded only
  when you start the session from an elevated prompt.
- Summaries and `rig.txt` name no home folder and no product: programs are named relative to the
  repository (or by file name only), the audio device by its rate and period, antivirus products
  and Bluetooth adapters by number. `rig.txt` does list process names as Windows reports them.
  The `*.log` files hold the programs' own output, which can include the audio device's name and
  the output folder's path; publish the summaries, not the logs.

Run a script with, for example:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sessions\rig-check.ps1 -Harness build\...\hp-timing-harness.exe
```

`HpSession.psm1` holds the helpers the scripts share. Programs are started through
`System.Diagnostics.Process`, so that a program writing to standard error does not stop a
script running with `$ErrorActionPreference = 'Stop'`, and so that `QT_SCALE_FACTOR` reaches the
application's process only. The `-Yes` switch (where present) answers every question with
"yes"; it is for dry runs of the scripts, not for real sessions.

## rig-check.ps1

Records the machine conditions in `rig.txt`: OS build, processor, memory, commit, branch and
whether the working tree is clean (and asks whether the branch is trusted), power plan, AC or
battery, the Wi-Fi and Bluetooth radio state (read only, from the radio API, the network
adapters and the Plug and Play devices), antivirus real-time state, heavy processes (compilers
and build tools, browsers, and names given with `-HeavyProcess`, for example game launchers),
the CPU load over 10 s with the processes that used more than 1 % of the machine, the largest
processes by memory, displays, whether a WPR trace can be recorded, a free-text note, and, with
`-Harness`, the default render device with the rate and period of its shared-mode stream (a 2 s
probe that plays digital silence).

Exit code 0 when prepared (`prepared: yes`, every check met), 1 with the list of what is not
prepared. A check that cannot be read is "unknown" and makes the rig not prepared, unless you
confirm its state by hand when the script asks (Wi-Fi or Bluetooth radio, power source,
antivirus state); `rig.txt` then says "confirmed by hand" or "recorded by hand". With `-Yes`
nothing is confirmed by hand, so a dry run with `-Yes` is never "prepared". `-Device ID` probes
that device instead of the default one; `-NoDeviceProbe` is for sessions that use no audio
device. `-PlanSetLater` is used by the session scripts, which switch the plan themselves and
check it during their runs.

The timing, UI frame-time, cold-start and device-recovery scripts run rig-check first, writing
it to `rig\rig.txt` in their own output folder (`bootN\rig\rig.txt` for cold start), and ask
whether to go on if the rig is not prepared (the results are then not evidence). The timing, UI
and cold-start sessions also record the power plan in effect during their runs, and count as
prepared only when rig-check was met **and** High performance was active during the runs. The
screen-reader session does not run rig-check: it measures no timing.

## timing-session.ps1

```powershell
timing-session.ps1 -Harness PATH\hp-timing-harness.exe [-Runs 3] [-Minutes 10] [-Edits 100] [-NoTrace]
```

Rig check, High performance, then shared mode: `-Runs` runs of `-Minutes` minutes each with
`--period 480 --edits 100 --events FILE`, one harness invocation per run. Then, only if
`HP_ALLOW_EXCLUSIVE_TEST` is `1`, exclusive mode: `--mode exclusive --period 256 --events FILE`,
`-Runs` times. When the prompt is elevated, each run is wrapped in
`wpr -start CPU -start Audio -filemode` and `wpr -stop FILE.etl`, if the output drive has 30 GB
free (`-NoTrace` skips the traces). The plan is restored at the end. Per run: `MODE-runN.log`,
`MODE-runN-events.csv` and its `.summary.csv` sidecar, and the trace if any; `summary.txt` has the
power plan during the runs, whether the session counts as prepared, and one line per run with
PASS or FAIL and the harness counters. `-Device ID` passes `--device` to every run and to the
rig-check probe. `-Simulate` passes `--simulate` (no
device, never evidence; the exclusive step is skipped) to test the script itself.

## ui-frame-session.ps1

```powershell
ui-frame-session.ps1 -App PATH\handuphase.exe
```

Rig check, High performance, then the six runs of
[m2.5-ui.md](../../docs/measurements/m2.5-ui.md): `QT_SCALE_FACTOR` 1.0, 1.5 and 2.0, each with
`--window 1920x1080` and `--fullscreen`, `--measure 20 --tracks 64`. Writes the JSON reports,
`summary.md` (the table of m2.5-ui.md, with the power plan during the runs and whether the
session counts as prepared) and `summary.csv`. Hands off the mouse and keyboard during a run.

## cold-start-session.ps1

```powershell
cold-start-session.ps1 -App PATH\handuphase.exe -Out D:\hp-cold-start
```

One run per boot, three boots. Run it as the first thing after signing in; it checks that this
boot has no run yet and asks whether the application has been started since the boot, then
measures `handuphase --measure 2 --out FILE.json --tracks 64 --window 1920x1080` with the High
performance plan and appends `cold_start.process_to_first_frame_ms` to
`cold-start-results.csv`, with the power plan during the run. The goal is under 1.5 s
(`-GoalMs`). Just before it starts the application it writes `bootN.started` with the boot
time, so a boot whose attempt failed cannot be used again for a warm second start. It says how
many runs remain; reboot by hand and run it again with the same `-Out` (the default is the
fixed folder `.\cold-start-session`, so that the runs accumulate).

## screen-reader-session.ps1

```powershell
screen-reader-session.ps1 -App PATH\handuphase.exe
```

Starts the application on the demonstration session with three tracks (Kick, Snare, Hats) and a
fresh settings folder inside `-Out` with the update check off, then walks you through Narrator
(Win+Ctrl+Enter) and NVDA (if installed): the transport buttons and state, the three track
names, the arm, mute and solo toggles of one channel and their states, the fader's value before
and after moving it with the keyboard, and the timeline with its meters. For each check it asks
what the screen reader said and whether that was correct, and writes
`screen-reader-results.csv` after every answer.

## device-recovery-session.ps1

```powershell
device-recovery-session.ps1 -Harness PATH\hp-timing-harness.exe [-Unplugs 10] [-DefaultChanges 10] [-RateChanges 2] [-Takeovers 3]
```

Drives the device-session mode of the harness:

```
hp-timing-harness --device-session --out FILE.csv
```

It plays digital silence through the device manager and writes a new CSV file with one row per
device-manager event (`utc_iso8601`, `qpc_ticks`, `kind`, `detail`, `stream_state`, the stream's
`rate` and `period` and the running `recoveries`, `losses` and `underruns`; see
[docs/building.md](../../docs/building.md)) until it reads the line `quit` on its standard
input; a line `mark TEXT` writes a marker row. The script marks the start and end of
every step (`mark unplug 3 start`, `mark unplug 3 end`) and asks you to make the change in
between: a takeover by an exclusive-mode stream (a second harness in exclusive mode for 10 s if
`HP_ALLOW_EXCLUSIVE_TEST` is `1`, otherwise any application that takes exclusive mode),
unplugging and replugging the USB audio interface, changing the default output device
(alternately away and back; needs a second output device) and changing the device format
(alternately 44100 Hz and back to 48000 Hz). At the end it sends `quit` and writes
`summary.txt`: per step, the losses, the recoveries and the steps after which the stream was not
running again. It also flags, and fails on, a takeover that did not happen (the second,
exclusive-mode harness could not open the device, for example because "Give exclusive mode
applications priority" is off in the interface's Advanced properties; both that box and "Allow
applications to take exclusive control of this device" must be on) and any takeover or unplug
step with no loss ("no disturbance seen"). `-Summarize FILE.csv` only prints that summary for an
existing file.
