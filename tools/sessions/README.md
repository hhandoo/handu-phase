# Guided measurement sessions

Windows PowerShell 5.1 scripts for the sessions that the project owner runs on the prepared
reference machine ([docs/measurements/rig.md](../../docs/measurements/rig.md)).

**Run them all with one command**, from the repository folder:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sessions\run-all.ps1
```

[run-all.ps1](#run-allps1) asks every question once at the start, then runs every session in
the right order, says when you can walk away, and writes `RESULTS.md` with the next action.
Running the same command again resumes where it stopped. The single scripts below are its
building blocks; each can still be run on its own. Run alone, each script prints what it is
about to do and asks before each step (`y` yes, `s` skip, `q` quit), writes everything to the
folder given by `-Out` (by default a new timestamped folder under the current directory) and
needs no administrator rights unless stated.

Safety rules shared by every script:

- The audio device receives **digital silence only**.
- The only system setting a script changes is the **power plan**: it switches to High
  performance for the runs and restores exactly the plan that was active, in a `finally` block,
  before anything else, also when the session fails or is stopped with Ctrl+C. If High
  performance is already active, or the active plan cannot be read, the script changes nothing.
  Wi-Fi, Bluetooth, the device format and the default device are changed by you, by hand, when a
  step asks for it.
- Exclusive-mode steps run only with `HP_ALLOW_EXCLUSIVE_TEST=1`. The single scripts never set
  it: you set it yourself before starting one. `run-all.ps1` sets it only after you type `YES`
  to its exclusive-mode question, and only for the child processes of the exclusive timing
  stage and the device-recovery stage; for every other child it removes it.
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

When `HP_SESSION_ANSWERS` names a JSON file (`run-all.ps1` sets it for its child processes
only), the scripts take their answers from it: routine "go ahead with this step?" questions are
answered yes, and a question with a key in the file (the trusted branch, rig-check's by-hand
confirmations, the note, whether to go on when the rig is not prepared, the second output
device, whether the application ran in this boot) takes that answer. Hands-on questions
(do the takeover, unplug or rate steps, unplug now, what did the screen reader say, was it
correct) are still asked, so that a hands-on step can still be skipped at the machine. The answers never
make a result count as prepared: rig-check still judges every check it can read, and a check it
cannot read that was not answered stays unknown. An answer from a file written in advance
(`run-all.ps1 -Answers`) is recorded in `rig.txt` as such, not as confirmed by hand. `-AutoAnswer` (device recovery and screen
readers) is a test hook that also answers the hands-on questions with their defaults, so that
`run-all.ps1 -Simulate` needs no one; such results say SCRIPTED and are never evidence.

## run-all.ps1

```powershell
run-all.ps1 [-Out DIR] [-Only STAGE,...] [-Redo STAGE,...] [-Simulate] [-Yes] [-Harness EXE] [-App EXE] [-Device ID]
```

The one command for the owner's sessions. By default it uses
`build\win-ui\src\tools\hp-timing-harness.exe` and the deployed package
`build\win-ui\release-dry-run\package\handuphase.exe` in the repository; if one is missing it
prints the build command that makes it ([building.md](../../docs/building.md#user-interface),
[release.md](../../docs/release.md)).

1. **Questions, all at the start, before anything runs:** whether to allow exclusive-mode tests
   (type `YES`; another application cannot use the device during those runs), which hands-on
   parts to do in this sitting (device recovery, which needs unplugging; screen readers, which
   need listening; both by default), whether there is a second output device, whether the
   application was started since this boot (cold start), whether the branch is trusted, the
   checks rig-check cannot read on this machine (found first by a read-only
   `rig-check.ps1 -QuestionsOnly`; on a machine where it reads everything, none are asked), a
   note, and whether to go on if the rig is not prepared. It then prints the plan with the time
   each part takes and when you can walk away.
2. **Stages**, each in its own PowerShell process, in this order: `rig` (rig-check with the
   device probe, kept in `rig\<time>\rig.txt`); `cold-start`, if this boot has no cold-start run
   and the application was not started in it (first, because other runs warm the caches);
   `recovery` and `screen-readers` (hands-on); then "you can leave now"; `ui`;
   `timing-shared`; `timing-exclusive` (only after `YES`). When the prompt is elevated the
   timing runs record WPR traces (after the session's own free-space check), otherwise they run
   with `-NoTrace`. A failing stage does not stop the others. Each session still writes its own
   `rig.txt` at its start, silently, because a result counts only with the record made at the
   start of its own session.
3. **State and results:** `<Out>\run-all-state.json` has every stage with its result, exit code,
   folder and time; `<Out>\RESULTS.md` has one table of every stage (PASS, FAIL, NOT PREPARED,
   remaining; with the late starts and misses per timing run, the work-time p99 per UI scale and
   window, the milliseconds per cold-start boot, the losses, recoveries and flags per recovery
   step, and the correct answers per screen reader) and the next action, for example "reboot,
   then run the same command again (2 cold-start runs left)".

`-Out` defaults to a **fixed** folder, `hp-sessions` next to the repository folder
(`<repository>\..\hp-sessions`; when run from a linked worktree, next to the main working
tree, so never inside the repository), so that running the same command again resumes: the stages that
are done are skipped and only what is left runs, for example the second and third cold-start
runs after each reboot. The rig check runs at the start of every sitting. `-Redo STAGE,...`
runs those stages again together with what is left; `-Only STAGE,...` runs just those (after
the rig check). Stage names: `rig`, `cold-start`, `recovery`, `screen-readers`, `ui`,
`timing-shared`, `timing-exclusive`, and the groups `timing` and `hands-on`. `-Redo cold-start`
moves the earlier cold-start runs aside and starts the three boots again; `-Only cold-start`
does not, once all three runs are done. If run-all is stopped during a rerun of a stage that was
done, the earlier result is kept and the next run says so.

The sessions restore the power plan themselves. `run-all.ps1` also reads the plan before the
first stage and puts it back after every stage and at the end (also on Ctrl+C or an error) if
a stage left it changed, for example when a session was killed. If run-all itself was killed
during a stage, the next run says so, marks that stage as interrupted and restores the plan that
was active before it. A session that does not end within 30 s of being stopped is ended with
every process it started (and, for a timing stage in an elevated prompt, `wpr -cancel` stops a
trace it may have left recording).

**The boot of a cold start.** Every session that starts handuphase (cold start, UI frame times,
screen readers), in every mode and whatever its output folder, records the boot just before the
start in one record per user, `%LOCALAPPDATA%\handuPHASE-sessions\app-started-boots.txt`. A
real cold start is refused in a boot found there, and in a boot with an attempt in its own
folder, so a stage that stops before it starts the application leaves the boot usable.

`-Simulate` is an end-to-end test of all the scripts with no one at the machine, never
evidence: rig-check `-Simulate`; timing on the simulated device (one run of 6 s); UI runs of
2 s at each of the three scales; one cold start with the boot check bypassed; device recovery on the simulated
device (`--device-session --simulate`; its takeover and unplug steps are flagged because nothing
disturbs a simulated device) and the screen-reader walk-through, both with `-AutoAnswer`. No
exclusive mode. Everything is marked SIMULATED, and the default folder is `hp-sessions-simulate`.
It takes about 3 minutes, but it really starts handuphase, so **the next real cold start needs a
reboot first**.
`-Yes` is a dry run without any question (default folder `hp-sessions-dry-run`): nothing is
confirmed by hand, so nothing is prepared or evidence, and there is no exclusive mode. It is
**not short**: it uses the real device and the real lengths (3 runs of 10 minutes of shared
timing, the six UI runs, a scripted device-recovery session of a few minutes) and it starts
handuphase, so it also uses up the boot for a real cold start. Use `-Simulate` to test the
scripts.
`-Answers FILE` gives the questions' answers from a JSON file for unattended checks of the
script (it cannot allow exclusive mode).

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
check it during their runs. `-Simulate` probes the simulated device, so the device rate stays
unknown and the rig is not prepared. `-QuestionsOnly FILE` reads only the power source, radios
and antivirus state and writes the by-hand questions a full check would ask to `FILE`, without
writing `rig.txt` or asking anything (run-all uses it to ask them up front).

The timing, UI frame-time, cold-start and device-recovery scripts run rig-check first, writing
it to `rig\rig.txt` in their own output folder (`bootN\rig\rig.txt` for cold start), and ask
whether to go on if the rig is not prepared (the results are then not evidence; under run-all,
the answer given at its start decides). The timing, UI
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
`-Modes shared` or `-Modes exclusive` runs one of the two steps (run-all runs them as two
stages).

## ui-frame-session.ps1

```powershell
ui-frame-session.ps1 -App PATH\handuphase.exe
```

Rig check, High performance, then the six runs of
[m2.5-ui.md](../../docs/measurements/m2.5-ui.md): `QT_SCALE_FACTOR` 1.0, 1.5 and 2.0, each with
`--window 1920x1080` and `--fullscreen`, `--measure 20 --tracks 64`. Writes the JSON reports,
`summary.md` (the table of m2.5-ui.md, with the power plan during the runs and whether the
session counts as prepared) and `summary.csv`. Hands off the mouse and keyboard during a run.
`-Simulate` marks the session as a test of the script (SIMULATED, never prepared); run-all
`-Simulate` uses it with `-Seconds 2`. Under `powershell -File`, give several scales as one
comma-separated argument, `-Scales 1.0,1.5,2.0` (separate arguments would bind to other
parameters); each must be from 0.5 to 4.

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
fixed folder `.\cold-start-session`, so that the runs accumulate). It also refuses a boot in
which any session started handuphase (the per-user record above). `-Simulate` bypasses the
one-run-per-boot check and writes `cold-start-simulated.csv` and `simulated-bootN.*` instead;
it still starts the application, so it records the boot as used and a real cold start in the
same boot is refused.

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
`screen-reader-results.csv` after every answer, with a `mode` column (`by hand`, or `scripted`
with `-AutoAnswer`, where nothing is listened to).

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
step with no loss ("no disturbance seen"). `summary.txt` also says whether rig-check found the
rig prepared. `-Summarize FILE.csv` only prints that summary for an existing file.
`-Simulate` runs the session and the rig probe on the simulated device and never starts an
exclusive-mode takeover; `-AutoAnswer` answers the hands-on steps without waiting (a test hook);
`-SettleSeconds` sets the wait after each change (default 5).
