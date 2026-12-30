# ADR 0007: Threading and real-time model

## Status

Accepted as working decision 2026-12-24.

## Context

The engine must be real-time safe and checked by machine, deterministic offline, able to use
several cores, editable while playing, and ready for a later mode that processes parts of the
graph ahead of time, without a redesign.

## Decision

1. **Threads:** a UI thread; a non-real-time graph-compiler thread; a non-real-time reclaimer; the
   audio callback thread, which also works on the graph; up to N-1 real-time worker threads that
   join the operating system's pro-audio scheduling class, where N counts the physical cores of
   the fastest class (on a hybrid processor the count leaves out efficiency cores and second
   hardware threads; the workers are sized to those cores, not pinned to them);
   disk-prefetch and record-writer threads; a waveform-peak builder; and job threads for long,
   cancellable operations with progress.
2. **Graph updates:** an immutable render plan is built off the audio thread from an immutable
   model snapshot and published with an atomic pointer (release on store, acquire on load). The
   audio thread loads it once per callback. An epoch counter tells the reclaimer when a retired
   plan can be freed. Node state is handed over by node ID; inserted and removed nodes are
   crossfaded over a preallocated window.
3. **Queues:** one bounded single-producer, single-consumer ring per producer (UI, scripting,
   remote control, MIDI input), drained in a fixed order. Telemetry leaves through rings or
   sequence-locked snapshots. A full queue is counted and never blocks.
4. **Scheduling:** dependency counters with a ready queue. At every point where signals are mixed,
   inputs are summed in an order fixed by the compiler, which makes results independent of thread
   timing. The compiler records how many nodes of a plan can run at once; a block wakes at most
   that many workers minus the audio thread, and a chain renders on the audio thread without
   waking any (M2.1 timing runs showed that waking every worker for every block causes missed
   deadlines when a woken worker holding a node is pre-empted). Parallel rendering is also gated
   on measured cost: the engine measures each block's serial-equivalent cost (the sum of its node
   times on whichever thread ran them; a serial block is timed as a whole, a parallel block per
   node; the per-node sum reads somewhat high, because running in parallel slows each node) and
   keeps a decaying-peak estimate that falls by 1/64 per block. The estimate rises only to the
   cheaper of the last two blocks, so a single outlier (an audio thread pre-empted in a serial
   block) is ignored and a sustained rise makes the third block the first parallel one; a block
   whose own cost reached its real-time budget makes the next block a one-off parallel probe,
   so a step above the budget costs one late block. The estimate carries across plan switches.
   A block whose estimate is below the larger of 25 % of its real-time budget and 0.5 ms
   renders on the audio thread without calling the pool; above it, the block asks for
   ceil(cost / 0.5 ms) - 1 helpers, capped by the plan and the pool, and it returns to serial
   only below 60 % of the threshold (hysteresis). A 10-minute device run showed why: on a
   block costing well under 0.5 ms of 10 ms about nine in ten woken workers arrived after the
   block was done, and the run still missed deadlines. The thresholds are engine options; a zero
   threshold forces every block parallel, which tests and render-hash tests use. Work stealing
   is considered only if the ready queue proves to be a bottleneck.
5. **Readiness for ahead-of-time processing:** every node carries a live or ahead label (all live
   for now), each call receives its block size as an argument, events are found by their absolute
   sample position, and
   node outputs can be redirected to FIFOs. Whether and when ahead-of-time execution ships is a
   separate, later decision.
6. **Floating-point environment:** flush-to-zero and denormals-are-zero are set per job and
   restored around plugin calls where a format requires it. Offline rendering uses the same
   environment.
7. **Real-time checking:** an in-house debug checker on every compiler (a thread-local real-time
   flag, a replaced global allocator, wrapped engine mutexes), plus the sanitizers available on
   each platform in CI. Calls into plugins are excluded from the checker and reported separately.
8. **Model:** an immutable, persistent data structure whose versions share unchanged parts, edited
   through recorded commands (with labels, transactions and merging of one gesture into a single
   step). One command interface serves the UI, scripting and remote
   control. Parameter-only changes bypass recompilation through the command ring.
9. **Rules:** no UI event loop and no blocking wait on a non-real-time lock in any real-time
   thread. Waiting for the last node of a block uses a bounded spin, then an OS wait primitive. No
   millisecond timers on audio paths.

## Consequences

- Readers never take locks, autosave and the compiler get snapshots in constant time, and undo is
  always consistent with the model.
- Model edits allocate more, and reclamation is more complex than with a mutable model.
- Only the scheduling-class, wait-primitive and clock calls differ between operating systems.
- Determinism is guaranteed per build and platform, not across platforms (ADR 0009).
- Revisit if the scheduler cannot keep its real-time budget at small buffer sizes, or if edit cost
  of the immutable model breaks the UI frame budget.
