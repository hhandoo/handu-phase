# Building handuPHASE

By default the build produces the core libraries, the command-line tools and their tests. The
user interface (`handuphase.exe`, Windows only) is built when `HP_BUILD_UI` is on; see
[User interface](#user-interface).

## Requirements

| Tool | Version |
|---|---|
| CMake | 3.28 or newer |
| Ninja | any recent version |
| Git | needed at configure time to fetch dependencies |
| Windows compiler | Visual Studio Build Tools with the MSVC x64 toolset; clang-cl is optional |
| Linux compiler | GCC or Clang with C++20 support; Clang for the sanitizer presets |
| Python 3 | only for the repository checks in `tools/ci` and the release tools in `tools/release` |
| Qt 6 (6.12.1 tested) | only for the user interface: the prebuilt MSVC 2022 x64 package with the LGPL modules listed in [third-party.md](third-party.md#qt-module-policy) |

Dependencies are fetched by CMake from their upstream repositories at pinned commits (see
[third-party.md](third-party.md)). The first configure therefore needs network access, unless you
use local copies as described under [Offline builds](#offline-builds).

## Presets

All configurations are defined in `CMakePresets.json`. Build output goes to `out/build/<preset>`.

| Configure preset | Platform | Compiler | Configuration |
|---|---|---|---|
| `win-msvc-debug` | Windows | MSVC | Debug |
| `win-msvc-release` | Windows | MSVC | Release |
| `win-msvc-asan` | Windows | MSVC | RelWithDebInfo, AddressSanitizer |
| `win-clangcl-release` | Windows | clang-cl | Release |
| `linux-gcc-release` | Linux | GCC | Release |
| `linux-clang-asan-ubsan` | Linux | Clang | RelWithDebInfo, AddressSanitizer and UndefinedBehaviorSanitizer |
| `linux-clang-tsan` | Linux | Clang | RelWithDebInfo, ThreadSanitizer |

Each configure preset has a build preset and a test preset of the same name.

| Workflow preset | Steps |
|---|---|
| `win-msvc-ci` | configure, build and test `win-msvc-release` |
| `linux-gcc-release` | configure, build and test `linux-gcc-release` |
| `linux-clang-asan-ubsan` | configure, build and test `linux-clang-asan-ubsan` |
| `linux-clang-tsan` | configure, build and test `linux-clang-tsan` |

## Windows

1. Open an **x64 Native Tools Command Prompt** for your Visual Studio Build Tools installation, so
   that `cl`, `clang-cl` (if installed) and Ninja are on `PATH`. Visual Studio's bundled CMake and
   Ninja work.
2. From the repository root, run:

   ```
   cmake --preset win-msvc-debug
   cmake --build --preset win-msvc-debug
   ctest --preset win-msvc-debug
   ```

   Or all three steps at once:

   ```
   cmake --workflow --preset win-msvc-ci
   ```

The Windows presets are only visible on a Windows host, and the Linux presets only on a Linux
host.

## Linux

Install CMake, Ninja, Git and a compiler (for example GCC, or Clang for the sanitizer presets),
then run from the repository root:

```
cmake --workflow --preset linux-gcc-release
```

The sanitizer presets set their sanitizer runtime options in the test presets, so run their tests
through `ctest --preset <name>` or the workflow preset.

## Build options

These cache variables are set by the presets and can be overridden in a user preset or on the
command line with `-D`.

| Variable | Default | Meaning |
|---|---|---|
| `HP_BUILD_TESTS` | `ON` for a top-level build | Build the unit tests (fetches Catch2) |
| `HP_WARNINGS_AS_ERRORS` | `ON` | Treat warnings in handuPHASE targets as errors (third-party code is exempt) |
| `HP_HARDENING` | `ON` | Compiler and linker hardening flags (see below) |
| `HP_SANITIZERS` | empty | Semicolon-separated list: `address`, `undefined`, `thread` |
| `HP_RTCHECK` | `ON` without sanitizers | Link the operator-new real-time checker into the test executables; cannot be combined with sanitizers |
| `HP_WIN_DEPENDENT_LOAD_FLAG` | `0xA00` | Windows load-time DLL search flag; provisional, not applied in AddressSanitizer builds |
| `HP_FETCH_ALL_DEPENDENCIES` | `OFF` | Fetch every declared dependency, even those no target uses yet, and verify every pin (CI runs one configure with it `ON`) |
| `HP_ALLOW_UNPINNED_DEPENDENCIES` | `OFF` | Warn instead of failing when a dependency tree is not at its pinned commit or not clean |
| `HP_FUZZ` | `OFF` | Build the project-format fuzz targets as libFuzzer binaries (clang on Linux, not clang-cl); otherwise they are corpus-replay tests |
| `HP_BUILD_FUZZERS` | `OFF` | Build coverage-guided libFuzzer executables for the scanner-protocol and scan-cache decoders; needs Clang or clang-cl (see below) |
| `HP_KILL_TEST_ITERATIONS` | `100` | Number of kills in the `kill.project_save` ctest test |
| `HP_BUILD_UI` | `OFF` | Build the Qt user interface `handuphase.exe` and its tests (Windows; Qt 6 must be found through `CMAKE_PREFIX_PATH`) |
| `HP_NOTICES_FILE` | empty | With `HP_BUILD_UI`: a notices text file to embed as the fallback of the licence page |

Hardening applies to the whole build. On Windows it includes Control Flow Guard, ASLR with high
entropy, DEP, CET shadow-stack compatibility and a restricted load-time DLL search. On Linux it
includes stack protection, stack-clash and control-flow protection, standard-library assertions,
position-independent executables, full RELRO and a non-executable stack; `_FORTIFY_SOURCE=3` is
added to optimised builds without sanitizers.

## Kill test and project-format fuzzing

The kill test needs Python 3.10 or newer; without it the test is not registered. To run more
kills than ctest does, call the harness directly, for example:

```
python -I tests/kill/kill_test.py out/build/win-msvc-release/tests/hp_kill_child.exe --iterations 1000
```

It creates its bundle under the system's temporary folder (`--folder` chooses another parent
folder) and prints the seed, so a failure can be repeated with `--seed`.

Fuzz targets with libFuzzer need clang with its sanitizer run-times:

```
cmake -S . -B out/build/fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DHP_FUZZ=ON "-DHP_SANITIZERS=address;undefined"
cmake --build out/build/fuzz --target hp_fuzz_document
out/build/fuzz/tests/hp_fuzz_document -max_total_time=600 new-corpus tests/fuzz/corpus/document
```

In other builds the same targets replay the seed corpus plus a fixed number of random mutations
(`hp_fuzz_<target> --mutate=N --seed=S <files or folders>`); a failing input is written to
`hp-fuzz-failure.bin` in the current folder.

## Scanner decoder fuzzing

The decoders that read data from the scanner process (the scanner protocol and the scan cache)
have libFuzzer targets in `tests/fuzz`. Every test run replays a fixed, seeded mutation run
through them inside `hp_core_tests`; for coverage-guided fuzzing, build with Clang or clang-cl
and `HP_BUILD_FUZZERS=ON`, write the seed corpus and start the fuzzer:

```sh
cmake --preset win-clangcl-release -B out/build/fuzz -DHP_BUILD_FUZZERS=ON
cmake --build out/build/fuzz --target hp_fuzz_scan_protocol hp_fuzz_scan_cache
mkdir out/build/fuzz/corpus
out/build/fuzz/tests/hp_fuzz_scan_cache --write-seeds=out/build/fuzz/corpus
out/build/fuzz/tests/hp_fuzz_scan_cache out/build/fuzz/corpus -max_total_time=120
```

On Linux, use a Clang preset; adding `-DHP_SANITIZERS=address;undefined` also checks memory and
undefined behaviour while fuzzing.

## Plugin tests

The plugin tests use only plugins built from `tests/plugins`; no third-party plugin is loaded.
On Windows, `hp_scanner_win_tests` starts `hp-scanner.exe` against copies of them in temporary
folders: crash, hang and slow-start attribution, the rescan of an unchanged folder, and the
planted-library matrix, which plants a second copy of a plugin dependency in the scanner's
current directory, in a folder on `PATH` and next to the scanner executable and checks that only
the copy in the plugin's own folder is ever loaded. The test plugins are linked without
`/DEPENDENTLOADFLAG` (target property `HP_NO_DEPENDENT_LOAD_FLAG`) so that, like third-party
plugins, they depend on the loader's run-time search flags alone.

To try another CLAP module offline on Windows, set `HP_TEST_CLAP_PATH` to the absolute path of
its `.clap` file (and optionally `HP_TEST_CLAP_ID` to a plugin id; the module's first plugin is
used otherwise) and run `hp_scanner_win_tests "[external]"`. The test loads the module into the
test process, activates the plugin at 48000 Hz for blocks of 1 to 256 frames, processes 400
blocks of silence whose sizes cycle through 1, 256 and odd sizes on a separate thread while the
main thread services the plugin's requests, checks that
the output is finite, and round-trips the plugin's state. Nothing is played on an audio device.
Without the variable the test is skipped; the same check always runs against the in-tree gain
plugin.

## Offline builds

To build without network access, clone each dependency yourself, check out its pinned commit
from [third-party.md](third-party.md), and point CMake at the local copies through FetchContent's
`FETCHCONTENT_SOURCE_DIR_<NAME>` variables. Put them in a `CMakeUserPresets.json` in the repository
root. That file is personal: it is listed in `.gitignore` and must never be committed.

```json
{
  "version": 6,
  "configurePresets": [
    {
      "name": "offline-debug",
      "inherits": "win-msvc-debug",
      "cacheVariables": {
        "FETCHCONTENT_FULLY_DISCONNECTED": "ON",
        "FETCHCONTENT_SOURCE_DIR_CATCH2": "D:/src/Catch2",
        "FETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON": "D:/src/json",
        "FETCHCONTENT_SOURCE_DIR_CLAP": "D:/src/clap"
      }
    }
  ],
  "buildPresets": [
    { "name": "offline-debug", "configurePreset": "offline-debug" }
  ],
  "testPresets": [
    { "name": "offline-debug", "configurePreset": "offline-debug" }
  ]
}
```

Then use `offline-debug` in place of `win-msvc-debug` in the commands above. On Linux, inherit from
a Linux preset instead.

When a local copy is a Git checkout, the configure step reads its `HEAD` and status (with
read-only Git commands) and stops if it is not the pinned commit or if its working tree has
modified, staged or untracked files; files ignored by the dependency's own `.gitignore` are
allowed. A local copy that is not a Git checkout cannot be verified and gives a warning (an error
with `HP_FETCH_ALL_DEPENDENCIES=ON`). Set `HP_ALLOW_UNPINNED_DEPENDENCIES=ON` only for local
experiments; CI never sets it.

Keep the paths in `CMakeUserPresets.json` generic and out of anything you share, such as issue
reports and logs, because they often contain your account name.

## User interface

The UI is optional and off by default, so builds without Qt (and every Linux build) are not
affected. It needs the prebuilt Qt 6 package for MSVC 2022 x64 (6.12.1 is the tested version) with
the modules Core, Gui, Widgets, Qml, Quick and, for the tests, Test; only modules on the
[allow-list](third-party.md#qt-module-policy) may be requested, and the configure step stops if
another one is. Qt is linked dynamically.

```
cmake --preset win-msvc-release -B out/build/ui -DHP_BUILD_UI=ON -DCMAKE_PREFIX_PATH=<Qt>/6.12.1/msvc2022_64
cmake --build out/build/ui --target handuphase hp_ui_tests
ctest --test-dir out/build/ui -L ui
```

The CI job `windows-ui` installs Qt with `tools/ci/fetch_qt.py`, which downloads only the qtbase
and qtdeclarative archives and the licence texts of their source tarballs (plus the qtsvg source tarball, whose LICENSES folder holds texts that the qtbase licence data cites), each pinned by SHA-256
in `tools/ci/qt-6.12.1-msvc2022_64.json`, and needs the 7z program of 7-Zip. The same script gives
a minimal local Qt (about 335 MB of downloads); use `<Qt>/6.12.1/msvc2022_64` as
`CMAKE_PREFIX_PATH`:

```
python -I tools/ci/fetch_qt.py --manifest tools/ci/qt-6.12.1-msvc2022_64.json --out <Qt>
```

The executables are written to `<build>/ui/`. After each link the Qt libraries they load and the
Windows, offscreen and style plug-ins are copied next to them, because they run with the
restricted DLL search of every handuPHASE executable (application folder and system folder only).
This copy is for running from the build tree; the release layout is made by the deployment step
(M2.6). The copy needs about 170 MB in a debug build and about 40 MB in a release build.

The UI tests (ctest label `ui`) are Qt Test functions that run on the offscreen platform with the
software scene-graph back end (`QT_QPA_PLATFORM=offscreen`, `QT_QUICK_BACKEND=software`, set by
ctest), so no window appears. They drive the application's own objects; no input is injected.

`handuphase` runs the engine without an audio device (it renders to memory), so it makes no sound:

```
handuphase [--project FOLDER] [--tracks N]
handuphase --measure SECONDS --out FILE.json [--window WxH | --fullscreen] [--tracks N]
```

`--project` opens a project folder read-only and shows its tracks; waveforms are placeholders
until media decoding exists. `--measure` scrolls and zooms the timeline programmatically for the
given time (after one second of warm-up), then writes the frame intervals, the per-frame work and
render-thread times (p50, p95, p99, maximum), the number of frame intervals longer than 100 ms and
the cold-start time (process creation to first presented frame) to `FILE.json` and exits. It does
not read or write the saved window layout. `--window` takes device pixels. The display scale can
be changed for one run with `QT_SCALE_FACTOR` (for example `1.5`), which does not change any
system setting. Results are in [measurements/m2.5-ui.md](measurements/m2.5-ui.md).

The window layout is saved to `layout.json` in the per-user application data folder
(`%APPDATA%/handuPHASE`) when the window closes, and restored at the next start; a damaged file or
one of another format version is ignored.

## Repository checks

The scripts in `tools/ci` run in CI and can be run locally; see `tools/ci/README.md`. For example,
the name and personal-path check reads its list of names from a file named by the
`HP_NAME_DENYLIST` environment variable and is run with `python -I tools/ci/check_names.py`.

## Release dry run

`tools/release` builds a curated package, its SBOM and notices and a reproducible source bundle
from a release build, and checks them; nothing is published. From an x64 developer prompt:

```
python -I tools/release/dry_run.py --build-dir out/build/win-msvc-release
```

See [release.md](release.md) for the steps, the checks and what is still blocked.

## Command-line tools

`hp-render` renders one of the built-in test graphs to a WAV file without any audio device. The
output is the same, byte for byte, for every block size, number of helper threads and supported
compiler, and the tool prints its FNV-1a 64-bit hash:

```
hp-render --list
hp-render --graph mix --seconds 10 --out mix.wav
hp-render --graph impulse --frames 4096 --format int16 --out impulse.wav --expect-hash 93a8e2172ed146fe
```

Formats are `float32` (default), `int16`, `int24` and `int32`; `--rate`, `--channels`, `--block`,
`--max-block` and `--workers` set the render parameters. The tool writes to a temporary file and
renames it (`FILE.partial`), and it replaces neither an existing output file nor an existing
`FILE.partial` unless `--force` is given, also when one of them appears while the tool runs.
Exit codes: 0 on success, 1 when `--expect-hash` does not match, 2 for a usage error and 3 for
any other error.

`hp-timing-harness` (Windows) measures dropouts during live graph edits: it plays digital silence
through the device manager while publishing graph edits, and fails a run on any late callback,
missed deadline, discontinuity, underrun or stream loss. Its results count only on the prepared
reference machine; it has not been run there yet. Runs on a development machine are recorded in
[measurements/m2.1-timing.md](measurements/m2.1-timing.md). `--simulate` replaces the device by a thread
paced by a high-resolution timer to check the harness itself; such runs are not measurements, but
they are judged like real ones, so they pass on an idle machine and fail on late callbacks or
missed deadlines (`--simulate-stall MS` stalls the simulated device once per run to show that).

To find the cause of an intermittent failure, the harness also logs every late start, deadline
miss and discontinuity with the performance-counter (QPC) tick at which it was reported, the QPC
tick at which its callback woke up and the callback's budget, its timeline position and its size,
and it records the longest callback, the longest wake-to-wake interval and a histogram of callback
durations. After each run it prints the counts, the largest `late_by` and `over_by` and the ten
largest events with their local time of day. `--events FILE` writes every event of all runs to
the CSV file `FILE` (one row per event; the `run` column holds the run number) and one row per run
to `FILE` with its extension replaced by `.summary.csv`, with the run's start and end in both
clocks, the counters, the maxima and the histogram. Both files are replaced when the harness
starts.

In the events file, `qpc_ticks` is when the event was reported and `wake_qpc` when its callback
woke up, so the audio thread's window to examine runs from `wake_qpc` to the end of render. A late
start is reported just after the late wake-up and was due `magnitude_ms` before `wake_qpc`. A
deadline miss is reported at the end of render, `qpc_ticks`, which is `magnitude_ms` after the
deadline at `wake_qpc` plus `budget_ms`. `wake_qpc` and `budget_ms` are empty when the device did
not measure them. In the summary, `callbacks` counts the blocks rendered in the measured interval
(after the stream has settled) and `timed_callbacks` those of them with a wake-up tick; the event
counts and `events_logged` plus `events_dropped` cover the same events. The duration histogram counts blocks: after an
underrun a wake-up can render several blocks, all timed from the shared wake-up tick, so a later
block's duration includes the blocks rendered before it.

Event times are converted to UTC with microsecond resolution from a QPC and
`GetSystemTimePreciseAsFileTime` pair read at the start of each run, extrapolated from that pair
only (the end pair shows the drift between the two clocks, `clock_drift_us`). The raw QPC ticks
are the exact key: they match the default clock of a Windows Performance Recorder trace recorded
at the same time. For example:

```powershell
hp-timing-harness --period 480 --events timing-events.csv
```

The device session records how the device manager handles device trouble, for the guided
recovery session (`tools/sessions/device-recovery-session.ps1`, see
[measurements/rig.md](measurements/rig.md)):

```powershell
hp-timing-harness --device-session --out device-events.csv [--device ID] [--mode shared|exclusive] [--period N] [--rate HZ]
```

It makes no timing runs and publishes no edits. It opens the default output device (or
`--device`) through the device manager, at the device's own rate and period unless `--rate` and
`--period` are given, and plays digital silence through the normal engine until a line `quit`
arrives on standard input or the input ends. A line `mark <text>` adds a marker row. Standard
input is read on its own thread, never on the audio thread. The CSV file is replaced when the
session starts and flushed after every row, so a crash keeps what was written. Its columns are
`utc_iso8601`, `qpc_ticks`, `kind`, `detail`, `stream_state` (the device manager's state when the
row was written), `rate` and `period` (of the running stream; empty when none runs), and the
running counters `recoveries`, `losses` and `underruns` (summed over the streams opened in turn).
There is one row per device-manager notice (`kind` is `started`, `lost`, `recovered`,
`rate-changed`, `device-changed`, `open-failed`, `failed` or `stopped`), per change of the
manager's state (`state`), per rise of the underrun count (`underrun`) and per marker (`mark`),
between a `session-start` and a `session-end` row. A notice's time is the device manager's, to the
millisecond. When the session ends it prints a summary: the rows of each kind, the counters, the
longest outage and the last state. The underrun count is read from the running stream every
20 ms, so underruns that a stream reports in its last 20 ms before the device manager closes it
after a loss are not counted. Exclusive mode needs `HP_ALLOW_EXCLUSIVE_TEST=1`, as for timing
runs. `--simulate` runs the session on the simulated device, as the smoke test does. Exit codes: 0
when the session ended on `quit` or the end of the input, 2 for a usage error or a file that
cannot be written.

## Audio device tests

The Windows platform tests open the default output device in shared mode and play one second of
digital silence; they skip when there is no output device, as on CI runners. Tests that use
exclusive mode, which silences every other application on the device, run only when the
environment variable `HP_ALLOW_EXCLUSIVE_TEST` is set to `1`, and skip otherwise.
