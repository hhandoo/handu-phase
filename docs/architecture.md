# Architecture

This page describes how handuPHASE is put together. It describes the intended design; most of it
is not built yet. The [roadmap](roadmap.md) says what exists and what comes next, and the
[decision records](adr/README.md) give the reasons behind each choice.

## Goals that shape the design

- **The audio path never waits.** Audio threads never take locks that other threads hold, never
  allocate memory, never do file or network I/O and never wait for the user interface.
- **Deterministic rendering.** The same project rendered twice with the same build on the same
  platform gives bit-identical output, whether it is rendered offline or played live.
- **A portable core.** Everything that models music and processes audio is plain C++20 with no
  operating-system or UI-toolkit headers. It can run headless, in tests and on the command line.
- **Crashes stay contained.** Third-party plugins are scanned in a separate process, so a broken
  plugin cannot take the application down while it is being discovered.
- **Offline by default.** The only Internet feature is an optional update check that is off
  unless the user turns it on (see [privacy.md](privacy.md)).

## Layers

```mermaid
flowchart TB
    subgraph app["Application process"]
        ui["UI layer<br/>Qt 6, LGPL modules only"]
        cmd["Command API<br/>(edits, undo, transport)"]
        subgraph core["OS-free core (C++20, no OS or UI headers)"]
            model["Project model<br/>immutable snapshots"]
            engine["Engine<br/>render plan, scheduler, mixer"]
            dsp["DSP and built-in processors"]
            papi["Plugin interface<br/>(CLAP-shaped)"]
            rt["RT support<br/>queues, checker, timing"]
        end
        subgraph platform["Platform back ends (one set per OS)"]
            audio["Audio and MIDI devices"]
            files["Project file-system layer<br/>atomic save, recovery"]
            loader["Safe library loading"]
            probe["Update probe<br/>(off by default)"]
        end
    end

    scanner["Plugin scanner process<br/>(no UI toolkit)"]
    host["Plugin host process<br/>(later, on demand)"]
    render["Command-line renderer<br/>(no UI toolkit)"]
    bundle[("Project folder bundle")]

    ui --> cmd --> model
    model --> engine
    engine --> dsp
    engine --> papi
    engine --> rt
    engine <--> audio
    model <--> files
    files <--> bundle
    papi --> loader
    ui -. starts on a worker thread .-> scanner
    engine -. shared memory, later .-> host
    render --> model
    render --> engine
    ui -. opt-in only .-> probe
```

### OS-free core

The core libraries live in `src/core`. They depend only on the C++ standard library and on
permissively licensed header-only code. A CI check rejects operating-system and UI-toolkit
includes in these targets and checks their binary imports.

- **RT support** (`hp_rt`, `hp_rtcheck`, `hp_timing`): bounded single-producer, single-consumer
  queues, a debug checker that flags allocation, locking and other forbidden calls on real-time
  threads, and timing helpers for callback statistics.
- **Engine** (`hp_engine`): compiles the project into an immutable render plan off the audio
  thread and publishes it with a single atomic pointer swap. Retired plans are freed later by a
  non-real-time thread. Nodes are scheduled with dependency counters across worker threads;
  every mix point sums its inputs in a fixed order so that results do not depend on thread
  timing. The compiler also records the plan's parallelism (the most nodes that can be ready at
  once); a block asks the worker pool for at most that many helpers minus the audio thread, the
  pool wakes only the helpers it chooses (each has its own wake-up word), and a chain renders on
  the audio thread without calling the pool. A cost gate (`ParallelGate`, owned by the `Engine`)
  decides per block whether helpers are worth waking: the plan measures each block's
  serial-equivalent cost, and a block that is cheap compared with its real-time budget (by
  default below the larger of 25 % of the budget and 0.5 ms, with hysteresis) renders on the
  audio thread alone; an expensive one asks for helpers in proportion to its cost. A zero
  threshold forces parallel rendering (tests, offline render). Block size is a per-call
  parameter, and event lookup uses absolute sample time. The engine also accounts for over- and
  underruns (late callback starts, missed deadlines, timeline and device discontinuities),
  reports latency (device hints, plan latency, user offset), and provides a loopback calibrator
  that measures the real round trip with short quiet pulses (never above -40 dBFS). Level
  meters (`MeterTap`, `MeterChannel`) measure the peak and mean square of each block on the
  audio thread and pass them to the UI through a bounded single-producer, single-consumer ring;
  a full ring drops and counts the block.
- **Audio** (`hp_audio`): the device interfaces that every audio back end implements, sample
  formats and conversion, WAV encoding, and the device manager. The device manager runs on a
  non-real-time thread: it opens the device, reacts to device events (removal, return, a new
  default device, a changed sample rate, another application taking the device in exclusive
  mode), retries with back-off and periodic polling, and falls back from exclusive to shared
  mode when exclusive mode is refused. It is tested against a scripted back end, without
  hardware.
- **Render** (`hp_render`): simple deterministic nodes and offline rendering of a graph to a
  WAV file, used by `hp-render` and by the bit-exact render tests. Float multiply-add
  contraction is disabled in every build so that render hashes are the same for every
  supported compiler.
- **Peaks** (`hp_peaks`): the multi-resolution waveform peak cache. Level 0 holds the minimum and
  maximum of every 32 frames, each further level combines four pairs of the level below; a query
  picks the coarsest level no wider than one pixel column, so a column always contains the true
  extremes of its frames. Built once off the real-time thread, then read by any thread.
- **Plugin interface** (`hp_plugin_api`): the format-neutral instance interface, events,
  placeholders for missing plugins, `PluginNode`, which hosts an instance as an engine node, and
  `PluginHost`, which carries out the plugins' requests to the host on the main thread.
- **Scan** (`hp_scan`): the bounded scanner protocol and its decoder, the fingerprint cache and the
  scan driver, which talks to the scanner process through a small channel interface so that it
  can be tested without an operating system.
- **Model, DSP:** planned libraries with the same no-OS rule.
  The model is persistent and immutable with structural sharing, so the engine compiler and
  autosave can take a snapshot in constant time, and undo is built from command records.

### Platform back ends

Everything that talks to the operating system sits behind small interfaces owned by the project:
audio and MIDI devices, the project file-system layer, library loading, threads and clocks, and
the update probe. Windows is implemented first; Linux and macOS back ends follow later. Device
events (a device added, removed or changed) are handled on a non-real-time device-manager
thread. On an audio back-end error the callback outputs silence and raises a flag; the device
manager reopens the device while the engine keeps its graph and transport.

The Windows audio back end (`src/platform/win`) uses WASAPI in shared and exclusive mode. Both
modes are event driven, register the render thread with the pro-audio scheduling class, fill the
device buffer with silence before starting, and negotiate the buffer size (the low-latency shared
period where the device offers one; the aligned period in exclusive mode). Exclusive mode tries
32-bit float, 32-bit, 24-bit and 16-bit integer formats in that order. Device notifications and
stream errors are copied into bounded queues and read by the device manager; the system's
callback threads never do more than that. Exclusive mode must be enabled explicitly by the
application; it is never chosen by default.

### UI layer

The user interface is a client of the engine. It uses Qt 6, LGPL-licensed modules only, linked
dynamically and only in the application process. The UI sends edits through the command API and
reads engine state through lock-free snapshots; it never blocks the audio thread, and the audio
thread never waits for the UI. No other library or process uses Qt.

What exists (M2.5, `src/ui`, Windows, `HP_BUILD_UI=ON`):

- **Shell.** `MainWindow` is a Qt Widgets main window with the timeline as its central widget and
  three docks around it (transport, track list, mixer), with menus and keyboard shortcuts. The
  timeline takes whatever space the docks leave, so it grows with the window and gets the room
  of a hidden dock. Every interactive control has an accessible
  name that says what it acts on ("Mute Kick", "Volume Kick"); the fader reports its value in
  decibels and the position display its time through custom accessible interfaces, and the tab
  order runs transport, track list, mixer strips, timeline.
- **Dense view.** `DenseView` embeds a `QQuickWindow` in the shell through a window container. Its
  two items (`RenderListItem`: the timeline with waveform peaks, and the meter column) draw a
  project-owned render list: view code (`render_list.cpp`, Qt-free) lays out rectangles and
  waveform columns, one column per physical pixel, from the peak cache; the item turns the list into
  vertex-coloured `QSGGeometryNode`s. Another back end (ADR 0001's fallbacks) would consume the same
  list.
- **Engine connection.** `EngineRunner` builds a render plan from the tracks (a placeholder source
  per track, each with a `MeterTap`, into a master bus with its own meter) and calls
  `Engine::process()` from its own thread at the pace of the sample rate, as a device would (a
  late wake-up is made up by rendering every block that is due, so the position keeps to the
  clock even with a coarse system timer). Its
  output is discarded: no device is opened. Gain, mute and solo reach it through atomics; levels
  come back through the meter rings, which the GUI thread drains 60 times a second.
- **Projects.** A project folder is opened read-only through `hp::platform::open_bundle_folder`
  and `hp::project::open_project` (no recovery, nothing is written); its tracks fill the track
  list, mixer and timeline. Until media decoding exists, waveforms show a placeholder signal.
- **Layout persistence.** Window geometry and dock state are saved per screen configuration to a
  versioned JSON file in the per-user application data folder with an atomic replace; a damaged,
  oversized or unknown-version file, or a state Qt refuses, leaves the default layout.
- **Measurement.** During `handuphase --measure`, a frame recorder time stamps every presented
  frame and the work of each frame into buffers reserved for the length of the run (outside a
  measurement it keeps only a frame count and the time of the first frame); the measure mode
  drives the view programmatically and writes the statistics and the cold-start time as JSON.
- **Licences.** Help shows an About box and a display-only licence page for the notices file of
  the installation (`share/handuphase/NOTICES.txt`).

### Plugin hosting

Plugins are reached through an internal interface modelled on CLAP: activation with sample rate
and maximum block size, a process call with sample-accurate event lists, latency and tail
reporting, opaque state save and load, parameter metadata, and an editor window. Format adapters
translate between this interface and each plugin format; CLAP is the first. Built-in processors
use the same interface.

- **Scanner process.** Discovering plugins means loading unknown native code, so it happens in a
  separate helper process without a UI toolkit. The scanner is started from a worker thread,
  marks each plugin as "in progress" so that a crash can be attributed, sends heartbeats so that
  a hang can be detected and killed, and runs inside an OS job that is killed when the
  application exits. Everything the scanner reports is treated as untrusted input: it is
  size-limited and parsed with a strict, non-throwing parser. Results are cached by content
  fingerprint so that unchanged plugins are not rescanned.
- **Running plugins.** Plugins run in the application process by default. A separate plugin host
  process is designed in from the start and offered per plugin, for example after that plugin
  has crashed or hung. Isolation protects against crashes; it is not a security sandbox.
- **Plugin requests.** A plugin asks for things from any thread; the adapter only records them,
  and the main loop's `PluginHost::tick()` carries them out. A restart goes through the
  engine's `GraphController`: a silent stand-in with the same connections and latency is
  published in the plugin's place, and once no plan the audio thread could still be using holds
  the plugin, it is deactivated and activated again on the main thread and published back. If
  the plan that brings it back does not compile, the stand-in keeps playing and every tick tries
  again; the restart is reported only once the plugin is back. The audio thread never waits for
  any of this. A latency change compiles a new plan with new delay
  compensation, a parameter rescan reads the parameter list again, and a "state changed" request
  is passed to a listener that the project layer implements to mark the document as changed.
- **Note ids.** Every note-on reaches a CLAP plugin with a concrete note id (one is generated
  when the source has none), and note-offs, chokes and expressions sent with wildcards reach each
  voice they address with its concrete id, port, channel and key. The plugin's note-end events
  are reported back the way the source addressed the note.
- **Missing plugins** become placeholder nodes that keep the saved state and channel layout,
  output silence and are written back unchanged when the project is saved.
- **Safe loading.** Every executable restricts the library search path before it does anything
  else, and plugins are loaded only by absolute path with a restricted search for their own
  dependencies: the plugin's own folder and the system folder, never the current directory, the
  application folder or `PATH`. A planted-library test matrix with in-tree test plugins checks
  each of these cases.

The scanner protocol is a stream of frames, each a 32-bit little-endian payload length, a type
byte and the payload, at most 64 KiB. The application sends `Probe` (a path) and `Quit`; the
scanner sends `Hello` when it starts, then for each probe `Begin`, `Heartbeat` every 250 ms while
the module loads, one `Plugin` per plugin found and `End` with a result code. Heartbeats come
from their own thread, so they show that the process is alive and responsive; a plugin that
hangs while loading is caught by the per-module deadline. No heartbeat of a probe follows its
`End`, and the application ignores one from an earlier probe if it sees it. A crash or timeout
before `Begin` is retried once in a new process; after `Begin` it is recorded against the module.
Before each probe the module's cache entry is saved as "in progress", so a module that takes the
whole application down is found and marked on the next scan. The cache stores path, size, time
stamp and SHA-256 of every module; a module whose size and time stamp are unchanged is not opened
at all, and one whose time stamp changed but whose hash did not is not probed again. Recorded
failures are not retried unless the user asks for it.

### Project folder bundle

A project is a folder rather than a single file:

| Item | Purpose |
|---|---|
| `project.hdp.json` | The canonical document and the only source of truth. Human-readable, versioned, byte-stable. |
| `media/` | Recorded and imported audio. Files are not changed once a project refers to them. |
| `state/` | Large plugin state blobs, named by content hash. |
| `snapshots/`, `backups/` | Autosave snapshots, a crash marker and the previous document. |
| `renders/` | Rendered output. |
| `cache/` | Waveform peaks and analysis data. Safe to delete. |

The document is canonical JSON: keys in a fixed order, stable entity IDs, integer musical time,
locale-independent number formatting and an extension area on every object that keeps data
written by newer versions. Saving writes new content first, flushes it, keeps a backup of the
previous document and then replaces the document atomically. Opening a project recovers from an
interrupted save. All project file access goes through one file-system layer that stays inside
the project folder, refuses links that point out of it and creates files exclusively. Projects
are untrusted input: size, depth and count limits apply before anything reaches the engine, and
every parser has a fuzz target. Files are named so that they stay valid when a project moves
between operating systems. The exact folder and file names may still change before the format is
declared stable. [project-format.md](project-format.md) describes the format as implemented.

## Threads

| Thread | Real-time | Role |
|---|---|---|
| UI thread | no | Qt event loop, user input, drawing |
| Audio callback | yes | Runs the render plan; also acts as a worker |
| RT workers | yes | Run independent graph nodes in parallel; joined to the OS pro-audio scheduling class |
| Graph compiler | no | Builds new render plans from model snapshots |
| Reclaimer | no | Frees retired plans once no audio thread can still see them |
| Device manager | no | Device events, reopening after errors |
| Disk and record threads | no | Streaming from and to disk |
| Job threads | no | Saves, opens, scans and other long operations, with progress and cancel |

Communication into the audio threads uses one bounded queue per producer, drained in a fixed
order. Telemetry flows out through the same kind of queue or through snapshots. A full queue is
counted, never waited on.

## Source layout

| Path | Contents |
|---|---|
| `src/core/` | OS-free core libraries |
| `src/platform/common/` | Declarations every platform layer implements (the project file-system layer) |
| `src/platform/win/` | Windows platform layer: clocks, worker threads, WASAPI audio, project file-system layer, restricted library loading, scanner process launcher |
| `src/platform/posix/` | POSIX platform layer (project file-system layer) |
| `src/plugin/clap/` | CLAP adapter for the plugin interface |
| `src/scanner/` | `hp-scanner`, the plugin scanner process (Windows) |
| `src/tools/` | Command-line tools: `hp-render` (offline renderer) and the timing harness |
| `src/ui/` | The UI application `handuphase` (Qt, Windows, `HP_BUILD_UI=ON`): shell, dense view, accessibility, layout persistence, measurement mode |
| `tests/` | Unit and integration tests (Catch2; the UI tests in `tests/ui` use Qt Test) |
| `tests/plugins/` | In-tree CLAP test plugins: well-behaved, crashing, hanging, slow and refusing variants, and a plugin with a dependency for the planted-library tests |
| `tests/kill/` | Kill test for project saving |
| `tests/fuzz/` | Fuzz targets for the decoders of untrusted input, and the seed corpus of the project-format targets |
| `cmake/` | Build helpers: dependencies, warnings, hardening, sanitizers |
| `tools/ci/` | Repository checks used by CI |
| `docs/` | This documentation |

