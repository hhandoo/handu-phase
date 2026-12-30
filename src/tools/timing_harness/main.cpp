// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp-timing-harness: measurement harness for the M2.2 goal "live graph edits run without
// dropouts on the reference machine" (see docs/roadmap.md). By default it makes three runs of
// ten minutes each at a 256-frame period, publishing 100 graph edits (an insert node added and
// removed) per run, and requires every xrun counter to stay at zero.
//
// Status: written for the prepared reference machine. Results from any other machine are not
// evidence for the criterion, and the harness has not yet been run there.
//
// What it does, per run:
//   * opens the default output device (or --device) through the device manager, in shared mode
//     by default; exclusive mode needs --mode exclusive and HP_ALLOW_EXCLUSIVE_TEST=1;
//   * renders the "mix" graph with the Windows worker pool; the device receives DIGITAL SILENCE
//     only (OutputPolicy::Silence): the engine output never reaches the speakers. The pool has
//     --workers helpers, by default win::default_worker_count() (as many as there are physical
//     performance cores besides the audio thread's; not pinned to them); a block wakes at most
//     the plan's parallelism minus one, and only when the engine's cost gate finds the block
//     expensive enough (hp/engine/parallel_gate.hpp; cheap blocks render on the audio thread);
//   * --node-cost-us N makes each of the 32 track nodes (16 sources, 16 filters) also do about
//     N microseconds of deterministic arithmetic per block (calibrated once at start-up), so that
//     a heavier graph exercises the parallel path on the device; the audio is unchanged;
//   * --insert-cost-us N does the same for the edited insert node only, so that the block cost
//     changes with every edit and the gate's switching between serial and parallel is exercised
//     on the device (the insert sits in a chain, so its own cost is never shared);
//   * while it plays, a non-real-time thread alternately inserts and removes a processing node
//     (--edits times, evenly spread), compiling and publishing a new render plan each time;
//   * counts late starts, deadline misses and discontinuities (engine xrun counter), device
//     underruns and stalls (stream counters) and stream losses (device manager).
// A run passes when every counter is zero, no stream was lost and every edit was published.
//
// --simulate replaces the device by a thread on this machine that is paced by a high-resolution
// waitable timer and registered with MMCSS like the device thread: a smoke test of the harness
// itself, never evidence. A simulated run is judged like a real one, so it passes on an idle
// machine and fails when callbacks are late or miss their deadline. --simulate-stall MS makes
// the simulated device thread stall once per run, half-way through, for MS milliseconds (as a
// preempted audio thread would), to check that such a run fails.
//
// Event log. Besides counting, every run records each late start, deadline miss and
// discontinuity with the performance-counter (QPC) tick at which the engine reported it, the QPC
// tick at which its callback woke up and the callback's budget, its timeline position and its
// size, into a preallocated log of 65536 events (events beyond that are still counted, and the
// number that did not fit is reported). It also records the longest callback (wake-up to end of
// render), the longest wake-to-wake interval and a histogram of callback durations; these count
// blocks, and a later block of a wake-up that renders several is timed from the shared wake-up.
// At the start and the end of the measured interval of each run the harness reads QPC together
// with GetSystemTimePreciseAsFileTime, so that event ticks can be converted to UTC with
// microsecond resolution and matched with a performance trace taken at the same time. The UTC
// times are extrapolated from the start pair; the raw QPC ticks are the exact key.
// After each run it prints the number of events of each kind, the largest late_by and over_by
// and the ten largest events with their local time of day. With --events FILE it also writes
// FILE, a CSV file with one row per event of every run (the "run" column holds the run number;
// one file covers all runs and is replaced when the harness starts), and FILE's summary sidecar
// (FILE with its extension replaced by ".summary.csv") with one row per run: the clocks at the
// start and the end, the counters, the maxima and the callback-duration histogram. Both files
// are written after each run, off the audio thread, so a later failing run keeps the earlier
// rows. All times in them are UTC.
//
// Besides the xrun counters it prints the worker-pool counters and the cost-gate counters (blocks
// rendered serially because they were cheap, blocks handed to the pool with helpers requested,
// of which the pool may still have run some on the audio thread alone (its "serial runs"), probe
// blocks after an over-budget block, helpers requested, mode switches, the cost estimate and the
// largest block cost).
//
// Device session. --device-session --out FILE.csv [--device ID] [--mode shared|exclusive]
// [--period N] [--rate HZ] [--workers N] [--simulate] makes no timing runs: it opens the device
// through the device manager (the device's own rate and period unless --rate and --period are
// given), plays digital silence through the same engine and graph without edits, and records how
// the device manager handles device trouble until a line "quit" or the end of the input arrives
// on standard input. It is driven by tools/sessions/device-recovery-session.ps1. FILE is replaced;
// it gets one row per device-manager notice ("started", "lost", "recovered", "rate-changed",
// "device-changed", "open-failed", "failed", "stopped", ...), per change of the manager's state
// ("state"), per rise of the underrun count ("underrun") and per line "mark <text>" ("mark"),
// between a "session-start" and a "session-end" row, with the columns utc_iso8601, qpc_ticks,
// kind, detail, stream_state (the manager's state), rate and period (of the running stream, empty
// when none runs) and the running counters recoveries, losses and underruns (summed over the
// streams opened in turn). The file is flushed after every row, so a crash keeps what was written.
// Standard input is read on its own thread; the main thread polls the device manager every 20 ms
// and writes the rows in time order. The underrun count is read from the running stream at each
// poll, so underruns a stream reports in its last 20 ms before the device manager closes it
// (after a loss) are not counted. A notice's time is the manager's (millisecond resolution); a
// state change's is when it was seen. When the session ends it prints a summary. With --simulate
// the device manager drives the timer-paced simulated device instead of a real one (a smoke test
// of the session itself). Exclusive mode needs HP_ALLOW_EXCLUSIVE_TEST=1 as for timing runs.
//
// Exit status: 0 all runs passed (a device session: it ended on "quit" or the end of the input),
// 1 a run failed, 2 usage or set-up error.

#include "hp/audio/device_manager.hpp"
#include "hp/audio/engine_callback.hpp"
#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/engine/xrun.hpp"
#include "hp/platform/win/wasapi.hpp"
#include "hp/platform/win/win.hpp"
#include "hp/render/nodes.hpp"
#include "device_session.hpp"
#include "timing_events.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <ratio>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace audio = hp::audio;
namespace engine = hp::engine;
namespace render = hp::render;
namespace win = hp::platform::win;
namespace timing = hp::tools::timing;

constexpr std::size_t kEventCapacity = 65536;
constexpr std::size_t kLargestEvents = 10;

struct Options {
    unsigned runs = 3;
    double seconds = 600.0;
    unsigned edits = 100;
    std::uint32_t period = 256;
    std::uint32_t rate = 48000;
    audio::ShareMode mode = audio::ShareMode::Shared;
    std::string device;
    unsigned workers = 0; // 0: win::default_worker_count()
    bool simulate = false;
    unsigned simulate_stall_ms = 0; // 0: none
    unsigned node_cost_us = 0;      // 0: the plain test graph
    unsigned insert_cost_us = 0;    // 0: a plain insert node
    std::string events;             // --events FILE; empty: none
    bool device_session = false;    // --device-session
    std::string out;                // --out FILE (device session)
    bool period_set = false;        // --period given (a device session uses the device's otherwise)
    bool rate_set = false;          // --rate given
    bool timing_option = false;     // an option of timing runs only was given
};

template <class T>
std::optional<T> number(std::string_view text) {
    T value{};
    const auto [p, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || p != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

bool exclusive_allowed() {
    wchar_t value[8] = {};
    const DWORD n = GetEnvironmentVariableW(L"HP_ALLOW_EXCLUSIVE_TEST", value, 8);
    return n == 1 && value[0] == L'1';
}

void usage() {
    std::cerr << "usage: hp-timing-harness [--runs N] [--minutes M | --seconds S] [--edits N] [--period FRAMES]\n"
                 "                         [--rate HZ] [--mode shared|exclusive] [--device ID] [--workers N]\n"
                 "                         [--node-cost-us N] [--insert-cost-us N]\n"
                 "                         [--simulate [--simulate-stall MS]] [--events FILE]\n"
                 "       hp-timing-harness --device-session --out FILE.csv [--device ID] [--mode shared|exclusive]\n"
                 "                         [--period FRAMES] [--rate HZ] [--workers N] [--simulate]\n"
                 "  --events FILE  write every late start, deadline miss and discontinuity of all runs to the CSV\n"
                 "                 file FILE (column \"run\" holds the run number) and one row per run to\n"
                 "                 FILE with its extension replaced by \".summary.csv\"; both are replaced.\n"
                 "                 Times are UTC, for matching events with a performance trace.\n"
                 "  --device-session  play digital silence and write one row per device-manager notice, state\n"
                 "                 change, underrun rise and stdin line \"mark <text>\" to FILE.csv until stdin\n"
                 "                 says \"quit\" or ends; prints a summary.\n";
}

std::optional<Options> parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        const auto next = [&]() -> std::string_view { return i + 1 < argc ? std::string_view(argv[++i]) : std::string_view{}; };
        if (a == "--simulate") {
            o.simulate = true;
        } else if (a == "--device-session") {
            o.device_session = true;
        } else if (a == "--out") {
            o.out = std::string(next());
            if (o.out.empty()) {
                return std::nullopt;
            }
        } else if (a == "--simulate-stall") {
            o.timing_option = true;
            const auto v = number<unsigned>(next());
            if (!v || *v == 0 || *v > 10000) {
                return std::nullopt;
            }
            o.simulate_stall_ms = *v;
        } else if (a == "--node-cost-us" || a == "--insert-cost-us") {
            o.timing_option = true;
            const auto v = number<unsigned>(next());
            if (!v || *v > (a == "--node-cost-us" ? 5000u : 50000u)) {
                return std::nullopt;
            }
            (a == "--node-cost-us" ? o.node_cost_us : o.insert_cost_us) = *v;
        } else if (a == "--runs") {
            o.timing_option = true;
            const auto v = number<unsigned>(next());
            if (!v || *v == 0) {
                return std::nullopt;
            }
            o.runs = *v;
        } else if (a == "--minutes" || a == "--seconds") {
            o.timing_option = true;
            const auto v = number<unsigned>(next());
            if (!v || *v == 0) {
                return std::nullopt;
            }
            o.seconds = a == "--minutes" ? 60.0 * *v : static_cast<double>(*v);
        } else if (a == "--edits") {
            o.timing_option = true;
            const auto v = number<unsigned>(next());
            if (!v) {
                return std::nullopt;
            }
            o.edits = *v;
        } else if (a == "--period" || a == "--rate" || a == "--workers") {
            const auto v = number<std::uint32_t>(next());
            if (!v) {
                return std::nullopt;
            }
            if (a == "--period") {
                o.period = *v;
                o.period_set = true;
            } else if (a == "--rate") {
                o.rate = *v;
                o.rate_set = true;
            } else {
                o.workers = *v;
            }
        } else if (a == "--mode") {
            const std::string_view v = next();
            if (v == "shared") {
                o.mode = audio::ShareMode::Shared;
            } else if (v == "exclusive") {
                o.mode = audio::ShareMode::Exclusive;
            } else {
                return std::nullopt;
            }
        } else if (a == "--events") {
            o.timing_option = true;
            o.events = std::string(next());
            if (o.events.empty()) {
                return std::nullopt;
            }
        } else if (a == "--device") {
            o.device = std::string(next());
            if (o.device.empty()) {
                return std::nullopt;
            }
        } else {
            return std::nullopt;
        }
    }
    if (o.period == 0 || o.period > 8192 || o.rate < 8000 || (o.simulate_stall_ms != 0 && !o.simulate)) {
        return std::nullopt;
    }
    if (o.device_session ? (o.out.empty() || o.timing_option) : !o.out.empty()) {
        return std::nullopt;
    }
    return o;
}

/// Iterations of burn() per microsecond on this machine, measured once on the main thread.
std::uint64_t burn_iterations_per_us = 0;

/// Deterministic arithmetic that takes about `iterations` / burn_iterations_per_us microseconds.
std::uint32_t burn(std::uint64_t iterations, std::uint32_t state) noexcept {
    for (std::uint64_t i = 0; i < iterations; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
    }
    return state;
}

void calibrate_burn() {
    std::uint64_t iterations = 1u << 16;
    volatile std::uint32_t sink = 0;
    for (;;) {
        const auto start = std::chrono::steady_clock::now();
        sink = burn(iterations, sink + 1u);
        const auto took = std::chrono::steady_clock::now() - start;
        const double us = std::chrono::duration<double, std::micro>(took).count();
        if (us >= 20'000.0 || iterations >= (1ull << 40)) {
            burn_iterations_per_us = static_cast<std::uint64_t>(static_cast<double>(iterations) / us) + 1;
            return;
        }
        iterations *= 2;
    }
}

/// Runs an inner node, then burns a fixed number of iterations (the "plug-in" getting heavier).
/// The output is the inner node's, so the audio does not change.
class CostlyNode final : public engine::Node {
public:
    CostlyNode(std::shared_ptr<engine::Node> inner, std::uint64_t iterations)
        : inner_(std::move(inner)), iterations_(iterations) {}
    void prepare(double sample_rate, std::uint32_t max_block, std::uint32_t channels) override {
        inner_->prepare(sample_rate, max_block, channels);
    }
    [[nodiscard]] std::uint32_t latency_samples() const noexcept override { return inner_->latency_samples(); }
    void process(const engine::BlockContext& ctx, const float* const* in, float* const* out,
                 std::uint32_t channels) noexcept override {
        inner_->process(ctx, in, out, channels);
        state_ = burn(iterations_, state_ + 1u);
    }

private:
    std::shared_ptr<engine::Node> inner_;
    std::uint64_t iterations_;
    volatile std::uint32_t state_ = 1; // one thread at a time runs a node
};

/// The nodes of the measured graph. They are created once per run and shared by every plan, so
/// that node state carries across edits as it does in the application.
struct GraphNodes {
    std::vector<std::shared_ptr<engine::Node>> sources;
    std::vector<std::shared_ptr<engine::Node>> filters;
    std::vector<std::shared_ptr<engine::Node>> groups;
    std::shared_ptr<engine::Node> master = std::make_shared<render::Mixer>();
    std::shared_ptr<engine::Node> insert; // the "plugin"

    GraphNodes(unsigned node_cost_us, unsigned insert_cost_us) {
        const auto costly_by = [](unsigned cost_us, std::shared_ptr<engine::Node> node) -> std::shared_ptr<engine::Node> {
            const std::uint64_t iterations = std::uint64_t{cost_us} * burn_iterations_per_us;
            if (iterations == 0) {
                return node;
            }
            return std::make_shared<CostlyNode>(std::move(node), iterations);
        };
        const auto costly = [&](std::shared_ptr<engine::Node> node) { return costly_by(node_cost_us, std::move(node)); };
        insert = costly_by(insert_cost_us, std::make_shared<render::OnePole>(8, 0.6f));
        for (std::uint32_t t = 0; t < 16; ++t) {
            sources.push_back(costly(std::make_shared<render::NoiseSource>(1234u + t * 77u)));
            filters.push_back(costly(std::make_shared<render::OnePole>(4, 0.3f + 0.01f * static_cast<float>(t))));
        }
        for (std::uint32_t b = 0; b < 4; ++b) {
            groups.push_back(std::make_shared<render::Gain>(0.125f));
        }
    }

    engine::GraphDesc graph(bool with_insert, std::uint32_t max_block, std::uint64_t version) const {
        engine::GraphDesc g;
        g.channels = 2;
        g.max_block = max_block;
        g.output = 1000;
        g.version = version;
        g.add_node(1000, master, "master");
        for (engine::NodeId b = 0; b < 4; ++b) {
            g.add_node(800 + b, groups[b], "group");
            g.connect(800 + b, 1000);
        }
        for (engine::NodeId t = 0; t < 16; ++t) {
            g.add_node(100 + t, sources[t], "source");
            g.add_node(200 + t, filters[t], "filter");
            g.connect(100 + t, 200 + t);
            if (t == 0 && with_insert) {
                g.add_node(300, insert, "insert");
                g.connect(200, 300);
                g.connect(300, 800);
            } else {
                g.connect(200 + t, 800 + (t % 4));
            }
        }
        return g;
    }
};

struct RunResult {
    engine::XrunCounts xruns;
    std::uint64_t pool_runs = 0;
    std::uint64_t helpers_offered = 0;
    std::uint64_t helper_joins = 0;
    std::uint64_t wakeup_calls = 0;
    std::uint64_t serial_runs = 0;
    std::uint64_t late_wakeups = 0;
    std::uint32_t parallelism = 0;
    std::uint64_t serial_by_cost = 0;
    std::uint64_t parallel_blocks = 0;
    std::uint64_t helpers_requested = 0;
    std::uint64_t gate_switches = 0;
    std::uint64_t gate_probes = 0;
    double cost_estimate_us = 0.0;
    double max_cost_us = 0.0;
    audio::StreamCounters stream;
    audio::ManagerMetrics manager;
    unsigned edits_published = 0;
    std::uint64_t blocks = 0;          // the whole run, start-up included
    std::uint64_t measured_blocks = 0; // the measured interval
    std::string device;
    std::uint32_t period = 0;
    std::uint32_t rate = 0;
    bool opened = false;
    bool passed = false;
    // Event log of the measured interval (see the header comment).
    std::vector<timing::Event> events;
    std::uint64_t events_dropped = 0;
    timing::CallbackStatsSnapshot stats;
    timing::ClockPair start_clock; // reference pair for converting event ticks to UTC
    timing::ClockPair end_clock;
    std::uint64_t ticks_per_second = 0;
};

/// Reads QPC and UTC (GetSystemTimePreciseAsFileTime) as close together as possible: the
/// tightest of a few QPC reads bracketing the UTC read, with the QPC value at its midpoint.
timing::ClockPair capture_clock_pair() noexcept {
    timing::ClockPair best;
    std::uint64_t best_span = ~std::uint64_t{0};
    for (int attempt = 0; attempt < 8; ++attempt) {
        const std::uint64_t before = win::qpc_now();
        FILETIME ft{};
        GetSystemTimePreciseAsFileTime(&ft);
        const std::uint64_t after = win::qpc_now();
        const std::uint64_t span = after - before;
        if (span < best_span) {
            best_span = span;
            best.ticks = before + span / 2;
            const auto filetime =
                static_cast<std::int64_t>((std::uint64_t{ft.dwHighDateTime} << 32) | ft.dwLowDateTime);
            best.utc_us = timing::filetime_to_unix_us(filetime);
        }
    }
    return best;
}

/// Local time of day "HH:MM:SS.mmm" of a UTC time (microseconds since 1970), with the time-zone
/// rules in force at that time.
std::string local_time_of_day(std::int64_t utc_us) {
    const auto filetime = static_cast<std::uint64_t>(timing::unix_us_to_filetime(utc_us));
    FILETIME ft{static_cast<DWORD>(filetime & 0xffffffffu), static_cast<DWORD>(filetime >> 32)};
    SYSTEMTIME utc{};
    SYSTEMTIME local{};
    FILETIME local_ft{};
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local) ||
        !SystemTimeToFileTime(&local, &local_ft)) {
        return timing::format_time_of_day_ms(utc_us) + "Z";
    }
    const auto local_filetime =
        static_cast<std::int64_t>((std::uint64_t{local_ft.dwHighDateTime} << 32) | local_ft.dwLowDateTime);
    // SYSTEMTIME holds milliseconds only; that is all that is printed.
    return timing::format_time_of_day_ms(timing::filetime_to_unix_us(local_filetime));
}

/// Wraps the engine callback to hand each block's wake-up tick and budget to the event log and
/// to time every block for CallbackStats (real-time safe: two plain stores, one QPC read and a
/// few relaxed atomics per block).
class TimedCallback final : public audio::IRenderCallback {
public:
    TimedCallback(audio::IRenderCallback& inner, timing::EventLog& log, timing::CallbackStats& stats) noexcept
        : inner_(inner), log_(log), stats_(stats) {}

    void render(const audio::RenderBlock& block) noexcept override {
        log_.begin_callback(block.wake_ticks, block.budget_ticks);
        inner_.render(block);
        stats_.record(block.wake_ticks, win::qpc_now(), block.first_block);
    }

private:
    audio::IRenderCallback& inner_;
    timing::EventLog& log_;
    timing::CallbackStats& stats_;
};

/// Waits until a steady-clock time point. std::this_thread::sleep_until wakes up only at the
/// system timer resolution (about 15.6 ms by default), later than a device period of a few
/// milliseconds, so a high-resolution waitable timer is used where the system has one (Windows 10
/// version 1803 and later).
class PeriodTimer {
public:
    PeriodTimer() noexcept
        : timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {}
    ~PeriodTimer() {
        if (timer_ != nullptr) {
            CloseHandle(timer_);
        }
    }
    PeriodTimer(const PeriodTimer&) = delete;
    PeriodTimer& operator=(const PeriodTimer&) = delete;
    PeriodTimer(PeriodTimer&&) = delete;
    PeriodTimer& operator=(PeriodTimer&&) = delete;

    [[nodiscard]] bool high_resolution() const noexcept { return timer_ != nullptr; }

    void wait_until(std::chrono::steady_clock::time_point due) const {
        using Hns = std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>;
        const auto left = std::chrono::ceil<Hns>(due - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            return;
        }
        if (timer_ != nullptr) {
            LARGE_INTEGER relative{};
            relative.QuadPart = -left.count(); // negative: relative to now
            if (SetWaitableTimer(timer_, &relative, 0, nullptr, nullptr, FALSE) &&
                WaitForSingleObject(timer_, INFINITE) == WAIT_OBJECT_0) {
                return;
            }
        }
        std::this_thread::sleep_until(due);
    }

private:
    HANDLE timer_;
};

/// Timer-paced stand-in for a device (smoke test only).
void simulate(audio::IRenderCallback& callback, const Options& o, const std::atomic<bool>& stop) {
    const win::MmcssScope mmcss; // like the device thread
    const PeriodTimer timer;
    std::vector<float> left(o.period);
    std::vector<float> right(o.period);
    float* rows[2] = {left.data(), right.data()};
    const auto period = std::chrono::duration<double>(static_cast<double>(o.period) / o.rate);
    const auto started = std::chrono::steady_clock::now();
    auto due = started;
    const auto stall_at = started + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                        std::chrono::duration<double>(0.5 + o.seconds / 2.0));
    bool stalled = o.simulate_stall_ms == 0;
    const auto budget = static_cast<std::uint64_t>(static_cast<double>(o.period) / o.rate *
                                                   static_cast<double>(win::qpc_frequency()));
    std::int64_t frame = 0;
    bool first = true;
    while (!stop.load(std::memory_order_acquire)) {
        timer.wait_until(due);
        if (!stalled && std::chrono::steady_clock::now() >= stall_at) {
            stalled = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(o.simulate_stall_ms));
        }
        audio::RenderBlock b;
        b.out = rows;
        b.channels = 2;
        b.frames = o.period;
        b.stream_frame = frame;
        b.sample_rate = o.rate;
        b.wake_ticks = win::qpc_now();
        b.budget_ticks = budget;
        b.first_block = first;
        callback.render(b);
        first = false;
        frame += o.period;
        due += std::chrono::duration_cast<std::chrono::steady_clock::duration>(period);
    }
}

/// How far a counter has moved past a baseline; zero if it was restarted below it.
template <typename T>
T since(T now, T baseline) {
    return now > baseline ? now - baseline : T{0};
}

RunResult run_once(const Options& o, unsigned index) {
    RunResult r;
    const unsigned workers = o.workers != 0 ? o.workers : win::default_worker_count();
    win::WinWorkerPool pool(workers);
    engine::XrunCounter xruns;
    // The event log forwards every call to xruns, which stays the source of the counts.
    timing::EventLog event_log(xruns, &win::qpc_now, kEventCapacity);
    r.ticks_per_second = win::qpc_frequency();
    timing::CallbackStats callback_stats(r.ticks_per_second);
    engine::EngineConfig config;
    config.pool = &pool;
    config.xrun = &event_log;
    config.xrun_detector.ticks_per_second = win::qpc_frequency();
    config.clock_now = [](void*) noexcept { return win::qpc_now(); };
    config.cost_clock = engine::CostClock{[](void*) noexcept { return win::qpc_now(); }, nullptr, win::qpc_frequency()};
    engine::Engine eng(config);
    GraphNodes nodes(o.node_cost_us, o.insert_cost_us);
    std::uint64_t version = 1;
    const std::uint32_t max_block = o.period * 4;
    {
        engine::CompileResult c = engine::compile_plan(nodes.graph(false, max_block, version));
        if (!c) {
            std::cerr << "graph does not compile: " << c.message << "\n";
            return r;
        }
        r.parallelism = c.plan->parallelism();
        eng.publish(std::move(c.plan));
    }
    audio::EngineRenderCallback engine_callback(eng, audio::OutputPolicy::Silence);
    TimedCallback callback(engine_callback, event_log, callback_stats);

    std::unique_ptr<win::WasapiBackend> backend;
    std::unique_ptr<audio::DeviceManager> manager;
    std::unique_ptr<audio::DeviceManagerThread> manager_thread;
    std::atomic<bool> stop_sim{false};
    std::thread sim;
    if (o.simulate) {
        r.device = "simulated";
        r.period = o.period;
        r.rate = o.rate;
        r.opened = true;
        sim = std::thread([&] { simulate(callback, o, stop_sim); });
    } else {
        win::WasapiOptions wo;
        wo.allow_exclusive = o.mode == audio::ShareMode::Exclusive;
        backend = std::make_unique<win::WasapiBackend>(wo);
        audio::DeviceManagerConfig mc;
        mc.request.device_id = o.device;
        mc.request.mode = o.mode;
        mc.request.sample_rate = o.rate;
        mc.request.period_frames = o.period;
        mc.shared_fallback = false; // a fallback would measure the wrong configuration
        manager = std::make_unique<audio::DeviceManager>(*backend, callback, mc);
        manager_thread = std::make_unique<audio::DeviceManagerThread>(*manager);
        manager_thread->start();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (manager->state() != audio::ManagerState::Running && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (const auto f = manager->format()) {
            r.opened = true;
            r.device = f->device_name;
            r.period = f->period_frames;
            r.rate = f->sample_rate;
        } else {
            for (const audio::Notice& n : manager->take_notices()) {
                std::cerr << "  " << audio::to_string(n.kind) << ": " << n.message << "\n";
            }
            manager_thread->stop();
            return r;
        }
    }

    std::cout << "run " << (index + 1) << ": device \"" << r.device << "\", " << r.rate << " Hz, period " << r.period
              << " frames, " << workers << " helper threads" << (o.workers != 0 ? " (--workers)" : " (default)")
              << ", plan parallelism " << r.parallelism << ", " << o.seconds << " s, " << o.edits << " edits";
    if (o.node_cost_us != 0) {
        std::cout << ", node cost " << o.node_cost_us << " us x 32 nodes";
    }
    if (o.insert_cost_us != 0) {
        std::cout << ", insert cost " << o.insert_cost_us << " us";
    }
    std::cout << "\n";
    // Let the stream settle before the first edit, and forget anything counted during start-up.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    // A baseline, not XrunCounter::reset(): the audio thread is already reporting. The stream's
    // underrun and stall counters and the manager's losses get one too.
    r.start_clock = capture_clock_pair();
    // One reading of the counter and the log, so that both count the same events.
    const timing::LogMark first = timing::mark(event_log, xruns);
    const std::uint64_t blocks_baseline = engine_callback.blocks();
    callback_stats.arm(true);
    const engine::PortableWorkerPool& stats = pool.portable();
    const std::uint64_t runs_baseline = stats.runs();
    const std::uint64_t offered_baseline = stats.helpers_offered();
    const std::uint64_t joins_baseline = stats.helper_joins();
    const std::uint64_t notifies_baseline = stats.notifies();
    const std::uint64_t serial_baseline = stats.serial_runs();
    const std::uint64_t late_baseline = stats.late_wakeups();
    const std::uint64_t serial_by_cost_baseline = eng.serial_by_cost_blocks();
    const std::uint64_t parallel_blocks_baseline = eng.parallel_blocks();
    const std::uint64_t requested_baseline = eng.helpers_requested();
    const std::uint64_t switches_baseline = eng.gate_switches();
    const std::uint64_t probes_baseline = eng.gate_probes();
    audio::StreamCounters stream_baseline;
    std::uint32_t losses_baseline = 0;
    if (!o.simulate) {
        manager_thread->run_on_thread([&] {
            if (audio::IAudioStream* s = manager->stream()) {
                stream_baseline = s->counters();
            }
        });
        losses_baseline = manager->metrics().losses;
    }
    const auto start = std::chrono::steady_clock::now();
    const auto length = std::chrono::duration<double>(o.seconds);
    for (unsigned e = 0; e < o.edits; ++e) {
        const auto due = start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                     length * (static_cast<double>(e + 1) / static_cast<double>(o.edits + 1)));
        std::this_thread::sleep_until(due);
        engine::CompileResult c = engine::compile_plan(nodes.graph(e % 2 == 0, max_block, ++version));
        if (c) {
            eng.publish(std::move(c.plan));
            ++r.edits_published;
        }
        (void)eng.collect();
    }
    std::this_thread::sleep_until(start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(length));

    const timing::LogMark last = timing::mark(event_log, xruns);
    r.measured_blocks = since(engine_callback.blocks(), blocks_baseline);
    callback_stats.arm(false);
    r.xruns = engine::counts_since(last.counts, first.counts);
    r.events_dropped = since(last.dropped, first.dropped);
    if (!first.consistent || !last.consistent) {
        std::cerr << "  warning: the event log and the counters may differ by events reported while they were read\n";
    }
    r.end_clock = capture_clock_pair();
    r.stats = callback_stats.snapshot();
    // Off the audio thread; the slots below last.size are complete and no longer written.
    r.events.reserve(last.size - first.size);
    for (std::size_t i = first.size; i < last.size; ++i) {
        r.events.push_back(event_log.at(i));
    }
    r.pool_runs = stats.runs() - runs_baseline;
    r.helpers_offered = stats.helpers_offered() - offered_baseline;
    r.helper_joins = stats.helper_joins() - joins_baseline;
    r.wakeup_calls = stats.notifies() - notifies_baseline;
    r.serial_runs = stats.serial_runs() - serial_baseline;
    r.late_wakeups = stats.late_wakeups() - late_baseline;
    r.serial_by_cost = eng.serial_by_cost_blocks() - serial_by_cost_baseline;
    r.parallel_blocks = eng.parallel_blocks() - parallel_blocks_baseline;
    r.helpers_requested = eng.helpers_requested() - requested_baseline;
    r.gate_switches = eng.gate_switches() - switches_baseline;
    r.gate_probes = eng.gate_probes() - probes_baseline;
    const double us_per_tick = 1e6 / static_cast<double>(eng.cost_ticks_per_second());
    r.cost_estimate_us = static_cast<double>(eng.cost_estimate_ticks()) * us_per_tick;
    r.max_cost_us = static_cast<double>(eng.max_block_cost_ticks()) * us_per_tick;
    if (o.simulate) {
        stop_sim.store(true, std::memory_order_release);
        sim.join();
    } else {
        manager_thread->run_on_thread([&] {
            if (audio::IAudioStream* s = manager->stream()) {
                r.stream = s->counters();
            }
        });
        // A stream reopened after a loss counts from zero again; that run fails on the loss.
        r.stream.underruns = since(r.stream.underruns, stream_baseline.underruns);
        r.stream.wait_timeouts = since(r.stream.wait_timeouts, stream_baseline.wait_timeouts);
        r.manager = manager->metrics();
        r.manager.losses = since(r.manager.losses, losses_baseline);
        manager_thread->stop();
    }
    r.blocks = engine_callback.blocks();
    eng.publish(nullptr);
    (void)eng.collect();
    r.passed = r.opened && r.xruns.total() == 0 && r.stream.underruns == 0 && r.stream.wait_timeouts == 0 &&
               r.manager.losses == 0 && r.edits_published == o.edits;
    return r;
}

/// Prints the event summary of a run and, with --events, appends its rows to the CSV files.
/// Returns false if a file could not be written.
bool report_events(const RunResult& r, unsigned run, std::ofstream* events_out, std::ofstream* summary_out) {
    const std::uint64_t tps = r.ticks_per_second;
    std::array<std::uint64_t, timing::kEventKinds> logged{};
    std::uint64_t max_late = 0;
    std::uint64_t max_over = 0;
    for (const timing::Event& e : r.events) {
        ++logged[static_cast<std::size_t>(e.kind)];
        if (e.kind == timing::EventKind::LateStart) {
            max_late = (std::max)(max_late, e.magnitude_ticks);
        } else if (e.kind == timing::EventKind::DeadlineMiss) {
            max_over = (std::max)(max_over, e.magnitude_ticks);
        }
    }
    std::cout << "  events logged " << r.events.size() << " (did not fit: " << r.events_dropped << "):";
    for (std::size_t k = 0; k < timing::kEventKinds; ++k) {
        std::cout << (k == 0 ? " " : ", ") << timing::to_string(static_cast<timing::EventKind>(k)) << " " << logged[k];
    }
    std::cout << "\n  largest late_by " << timing::format_fixed(timing::ticks_to_ms(max_late, tps), 3)
              << " ms, largest over_by " << timing::format_fixed(timing::ticks_to_ms(max_over, tps), 3)
              << " ms, longest callback "
              << timing::format_fixed(timing::ticks_to_ms(r.stats.max_duration_ticks, tps), 3)
              << " ms, longest wake-to-wake "
              << timing::format_fixed(timing::ticks_to_ms(r.stats.max_wake_interval_ticks, tps), 3)
              << " ms\n  callback durations (wake-up to end of render, " << r.stats.callbacks << " callbacks):";
    for (std::size_t b = 0; b < timing::kDurationBuckets; ++b) {
        const bool last = b == timing::kDurationBucketMs.size();
        const double bound = timing::kDurationBucketMs[last ? b - 1 : b];
        std::cout << (b == 0 ? " " : ", ") << (last ? ">" : "<=") << bound << " ms " << r.stats.histogram[b];
    }
    timing::RunSummary s;
    s.run = run;
    s.passed = r.passed;
    s.device = r.device;
    s.sample_rate = r.rate;
    s.period_frames = r.period;
    s.ticks_per_second = tps;
    s.start = r.start_clock;
    s.end = r.end_clock;
    s.callbacks = r.measured_blocks;
    s.counts = {r.xruns.late_starts, r.xruns.deadline_misses, r.xruns.timeline_discontinuities,
                r.xruns.device_discontinuities};
    s.underruns = r.stream.underruns;
    s.stalls = r.stream.wait_timeouts;
    s.stream_losses = r.manager.losses;
    s.events_logged = r.events.size();
    s.events_dropped = r.events_dropped;
    s.max_late_ticks = max_late;
    s.max_over_ticks = max_over;
    s.stats = r.stats;
    std::cout << "\n  measured from " << timing::format_utc_iso8601(r.start_clock.utc_us) << " (QPC "
              << r.start_clock.ticks << ") to " << timing::format_utc_iso8601(r.end_clock.utc_us) << " (QPC "
              << r.end_clock.ticks << "), QPC " << tps << " Hz, UTC minus QPC drift " << s.clock_drift_us() << " us\n";

    std::vector<timing::Event> largest;
    for (const timing::Event& e : r.events) {
        if (e.timed()) {
            largest.push_back(e);
        }
    }
    const std::size_t shown = (std::min)(largest.size(), kLargestEvents);
    std::partial_sort(largest.begin(), largest.begin() + static_cast<std::ptrdiff_t>(shown), largest.end(),
                      [](const timing::Event& a, const timing::Event& b) {
                          return a.magnitude_ticks > b.magnitude_ticks;
                      });
    if (shown > 0) {
        std::cout << "  largest events (local time):\n";
    }
    for (std::size_t i = 0; i < shown; ++i) {
        const timing::Event& e = largest[i];
        const double since_start = static_cast<double>(static_cast<std::int64_t>(e.ticks - r.start_clock.ticks)) /
                                   static_cast<double>(tps);
        std::cout << "    " << local_time_of_day(timing::ticks_to_utc_us(r.start_clock, e.ticks, tps)) << "  "
                  << timing::to_string(e.kind) << " "
                  << timing::format_fixed(timing::ticks_to_ms(e.magnitude_ticks, tps), 3)
                  << " ms, sample " << e.sample_time << ", +" << timing::format_fixed(since_start, 3) << " s\n";
    }

    if (events_out != nullptr) {
        for (const timing::Event& e : r.events) {
            *events_out << timing::csv_event_row(run, e, r.start_clock, tps);
        }
        events_out->flush();
    }
    if (summary_out != nullptr) {
        *summary_out << timing::csv_summary_row(s);
        summary_out->flush();
    }
    return (events_out == nullptr || events_out->good()) && (summary_out == nullptr || summary_out->good());
}

// ---- device session (see the header comment) ----------------------------------------------------

/// The timer-paced simulated device as a device-manager stream (--device-session --simulate).
class SimulatedStream final : public audio::IAudioStream {
public:
    SimulatedStream(audio::IRenderCallback& callback, Options pacing, audio::StreamFormat format)
        : callback_(callback), pacing_(std::move(pacing)), format_(std::move(format)) {}
    ~SimulatedStream() override { stop(); }
    SimulatedStream(const SimulatedStream&) = delete;
    SimulatedStream& operator=(const SimulatedStream&) = delete;
    SimulatedStream(SimulatedStream&&) = delete;
    SimulatedStream& operator=(SimulatedStream&&) = delete;

    bool start() override {
        if (!thread_.joinable()) {
            stop_.store(false, std::memory_order_release);
            thread_ = std::thread([this] { simulate(callback_, pacing_, stop_); });
        }
        return true;
    }
    void stop() override {
        stop_.store(true, std::memory_order_release);
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    [[nodiscard]] bool running() const noexcept override { return thread_.joinable(); }
    [[nodiscard]] const audio::StreamFormat& format() const noexcept override { return format_; }
    bool poll_event(audio::StreamEvent& /*event*/) override { return false; }
    [[nodiscard]] audio::StreamCounters counters() const noexcept override { return {}; }

private:
    audio::IRenderCallback& callback_;
    Options pacing_;
    audio::StreamFormat format_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

/// One always-present simulated device, opened at the requested rate and period (48000 Hz and
/// 480 frames when the request leaves them to the device).
class SimulatedBackend final : public audio::IAudioBackend {
public:
    [[nodiscard]] std::string_view name() const noexcept override { return "simulated"; }
    bool enumerate(std::vector<audio::DeviceInfo>& out) override {
        audio::DeviceInfo d;
        d.id = kId;
        d.name = kId;
        d.is_default = true;
        d.mix_rate = 48000;
        d.mix_channels = 2;
        d.default_period_frames = 480;
        out.push_back(d);
        return true;
    }
    [[nodiscard]] std::string default_device_id() override { return kId; }
    audio::OpenResult open(const audio::StreamRequest& request, audio::IRenderCallback& callback,
                           std::unique_ptr<audio::IAudioStream>& stream) override {
        audio::OpenResult r;
        if (!request.device_id.empty() && request.device_id != kId) {
            r.error = audio::OpenError::NotFound;
            r.message = "no such simulated device";
            return r;
        }
        Options pacing;
        pacing.period = request.period_frames != 0 ? request.period_frames : 480;
        pacing.rate = request.sample_rate != 0 ? request.sample_rate : 48000;
        r.format.device_id = kId;
        r.format.device_name = kId;
        r.format.mode = request.mode;
        r.format.sample_rate = pacing.rate;
        r.format.channels = request.channels;
        r.format.device_channels = 2;
        r.format.period_frames = pacing.period;
        r.format.buffer_frames = pacing.period * 2;
        r.format.max_callback_frames = pacing.period;
        stream = std::make_unique<SimulatedStream>(callback, pacing, r.format);
        r.error = audio::OpenError::None;
        return r;
    }
    bool poll_device_event(audio::DeviceEvent& /*event*/) override { return false; }
    [[nodiscard]] std::uint64_t device_events_dropped() const noexcept override { return 0; }

private:
    static constexpr const char* kId = "simulated";
};

/// Commands read from standard input on the reader thread, with the QPC tick of their arrival.
struct InputQueue {
    struct Entry {
        timing::SessionCommand command;
        std::uint64_t ticks = 0;
    };
    std::mutex mutex;
    std::deque<Entry> entries;
    std::atomic<bool> finished{false}; ///< the reader thread has returned
};

std::atomic<bool> console_quit{false};

BOOL WINAPI on_console_control(DWORD type) noexcept {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        console_quit.store(true, std::memory_order_release);
        return TRUE;
    }
    return FALSE;
}

/// Not real-time: blocks on standard input. Ends after "quit" or at the end of the input, which
/// it reports as a Quit command with the text "end of input".
void read_input(InputQueue& queue) {
    std::string line;
    bool quit = false;
    while (!quit && std::getline(std::cin, line)) {
        timing::SessionCommand c = timing::parse_session_command(line);
        if (c.kind == timing::SessionCommandKind::Empty) {
            continue;
        }
        quit = c.kind == timing::SessionCommandKind::Quit;
        if (quit) {
            c.text = "quit";
        }
        const std::lock_guard lock(queue.mutex);
        queue.entries.push_back({std::move(c), win::qpc_now()});
    }
    if (!quit) {
        timing::SessionCommand c;
        c.kind = timing::SessionCommandKind::Quit;
        c.text = "end of input";
        const std::lock_guard lock(queue.mutex);
        queue.entries.push_back({std::move(c), win::qpc_now()});
    }
    queue.finished.store(true, std::memory_order_release);
}

std::string notice_detail(const audio::Notice& n) {
    std::string d = n.message;
    if (n.kind == audio::NoticeKind::RateChanged) {
        d += " (" + std::to_string(n.old_rate) + " -> " + std::to_string(n.new_rate) + " Hz)";
    }
    if (n.outage_ms >= 0) {
        d += ", outage " + std::to_string(n.outage_ms) + " ms";
    }
    if (!n.device_id.empty()) {
        d += ", device " + n.device_id;
    }
    return d;
}

int device_session(const Options& o) {
    std::ofstream out(o.out, std::ios::binary | std::ios::trunc);
    out << timing::session_csv_header();
    out.flush();
    if (!out.good()) {
        std::cerr << "cannot write " << o.out << "\n";
        return 2;
    }
    std::cout << "hp-timing-harness device session" << (o.simulate ? " (SIMULATED DEVICE: smoke test only)" : "")
              << "\nThe device receives digital silence only. Type \"mark <text>\" to add a marker row and"
                 " \"quit\" to end.\n"
              << std::flush;

    const unsigned workers = o.workers != 0 ? o.workers : win::default_worker_count();
    win::WinWorkerPool pool(workers);
    engine::XrunCounter xruns;
    engine::EngineConfig config;
    config.pool = &pool;
    config.xrun = &xruns;
    config.xrun_detector.ticks_per_second = win::qpc_frequency();
    config.clock_now = [](void*) noexcept { return win::qpc_now(); };
    config.cost_clock = engine::CostClock{[](void*) noexcept { return win::qpc_now(); }, nullptr, win::qpc_frequency()};
    engine::Engine eng(config);
    GraphNodes nodes(0, 0);
    {
        // The engine renders longer device blocks in chunks of max_block frames.
        engine::CompileResult c = engine::compile_plan(nodes.graph(false, 2048, 1));
        if (!c) {
            std::cerr << "graph does not compile: " << c.message << "\n";
            return 2;
        }
        eng.publish(std::move(c.plan));
    }
    audio::EngineRenderCallback callback(eng, audio::OutputPolicy::Silence);

    std::unique_ptr<audio::IAudioBackend> backend;
    if (o.simulate) {
        backend = std::make_unique<SimulatedBackend>();
    } else {
        win::WasapiOptions wo;
        wo.allow_exclusive = o.mode == audio::ShareMode::Exclusive;
        backend = std::make_unique<win::WasapiBackend>(wo);
    }
    audio::DeviceManagerConfig mc;
    mc.request.device_id = o.device;
    mc.request.mode = o.mode;
    mc.request.sample_rate = o.rate_set ? o.rate : 0;
    mc.request.period_frames = o.period_set ? o.period : 0;
    mc.shared_fallback = false; // a fallback would hide the mode that was asked for
    audio::DeviceManager manager(*backend, callback, mc);
    audio::DeviceManagerThread manager_thread(manager);

    const std::uint64_t tps = win::qpc_frequency();
    timing::SessionTally tally;
    timing::StreamTotal underruns;
    timing::StreamTotal nonsilent;
    std::uint64_t underruns_written = 0;
    bool write_failed = false;
    const auto write = [&](timing::SessionRow row, std::int64_t outage_ms) {
        out << timing::session_csv_row(row);
        out.flush();
        write_failed = write_failed || !out.good();
        tally.add(row, outage_ms);
    };
    struct Pending {
        timing::SessionRow row;
        std::int64_t outage_ms = -1;
    };
    const auto row_now = [&](std::uint64_t ticks, std::string kind, std::string detail) {
        timing::SessionRow r;
        r.ticks = ticks;
        r.kind = std::move(kind);
        r.detail = std::move(detail);
        return r;
    };
    // Fills in the columns that describe the manager now: its state, the running stream, the
    // counters. `pending` rows get the UTC time of their tick and are written in time order.
    const auto flush_rows = [&](std::vector<Pending>& pending) {
        const timing::ClockPair clock = capture_clock_pair();
        const audio::ManagerMetrics metrics = manager.metrics();
        const std::optional<audio::StreamFormat> format = manager.format();
        std::stable_sort(pending.begin(), pending.end(),
                         [](const Pending& a, const Pending& b) { return a.row.ticks < b.row.ticks; });
        for (Pending& p : pending) {
            p.row.utc_us = timing::ticks_to_utc_us(clock, p.row.ticks, tps);
            p.row.stream_state = audio::to_string(manager.state());
            if (format) {
                p.row.rate = format->sample_rate;
                p.row.period = format->period_frames;
            }
            p.row.counters.recoveries = metrics.recoveries;
            p.row.counters.losses = metrics.losses;
            p.row.counters.underruns = underruns.total();
            write(std::move(p.row), p.outage_ms);
        }
        pending.clear();
    };
    audio::ManagerState last_state = manager.state();
    // Collects the manager's notices, its state and the stream counters into `pending`.
    const auto poll_manager = [&](std::vector<Pending>& pending, bool thread_running) {
        const std::uint64_t now_ticks = win::qpc_now();
        const std::uint64_t now_ms = audio::DeviceManagerThread::now_ms();
        for (const audio::Notice& n : manager.take_notices()) {
            const std::uint64_t ago_ms = now_ms > n.at_ms ? now_ms - n.at_ms : 0;
            const std::uint64_t ago_ticks = (std::min)(now_ticks, ago_ms * tps / 1000);
            pending.push_back({row_now(now_ticks - ago_ticks, audio::to_string(n.kind), notice_detail(n)), n.outage_ms});
        }
        const audio::ManagerState state = manager.state();
        if (state != last_state) {
            pending.push_back({row_now(now_ticks, "state",
                                       std::string(audio::to_string(last_state)) + " -> " + audio::to_string(state)),
                               -1});
            last_state = state;
        }
        if (thread_running) {
            std::uintptr_t id = 0;
            audio::StreamCounters counters;
            manager_thread.run_on_thread([&] {
                if (audio::IAudioStream* s = manager.stream()) {
                    id = reinterpret_cast<std::uintptr_t>(s);
                    counters = s->counters();
                }
            });
            underruns.update(id, counters.underruns);
            nonsilent.update(id, counters.nonzero_output_blocks);
        } else {
            underruns.update(0, 0);
            nonsilent.update(0, 0);
        }
        if (underruns.total() > underruns_written) {
            pending.push_back({row_now(now_ticks, "underrun", "+" + std::to_string(underruns.total() - underruns_written)),
                               -1});
            underruns_written = underruns.total();
        }
    };

    std::vector<Pending> pending;
    {
        std::string detail = "device " + (o.device.empty() ? std::string("(default)") : o.device) + ", mode " +
                             audio::to_string(o.mode) + ", period " +
                             (o.period_set ? std::to_string(o.period) : std::string("(device)")) + ", rate " +
                             (o.rate_set ? std::to_string(o.rate) : std::string("(device)")) + ", " +
                             std::to_string(workers) + " helper threads" + (o.simulate ? ", simulated" : "");
        pending.push_back({row_now(win::qpc_now(), "session-start", std::move(detail)), -1});
        flush_rows(pending);
    }
    SetConsoleCtrlHandler(&on_console_control, TRUE);
    manager_thread.start();
    // Shared with the reader thread, which may outlive this function if its read cannot be ended.
    const auto input_ptr = std::make_shared<InputQueue>();
    InputQueue& input = *input_ptr;
    std::thread reader([input_ptr] { read_input(*input_ptr); });

    std::string end_reason;
    while (end_reason.empty() && !write_failed) {
        poll_manager(pending, true);
        {
            const std::lock_guard lock(input.mutex);
            while (!input.entries.empty()) {
                InputQueue::Entry e = std::move(input.entries.front());
                input.entries.pop_front();
                if (e.command.kind == timing::SessionCommandKind::Mark) {
                    pending.push_back({row_now(e.ticks, "mark", std::move(e.command.text)), -1});
                } else if (e.command.kind == timing::SessionCommandKind::Quit) {
                    end_reason = e.command.text;
                    break; // later input is ignored
                } else {
                    std::cerr << "ignored input line: " << e.command.text << "\n";
                }
            }
        }
        if (end_reason.empty() && console_quit.load(std::memory_order_acquire)) {
            end_reason = "console interrupt";
        }
        flush_rows(pending);
        if (end_reason.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    poll_manager(pending, true);
    flush_rows(pending);
    manager_thread.stop(); // closes the stream: a "stopped" notice and state
    poll_manager(pending, false);
    pending.push_back({row_now(win::qpc_now(), "session-end", end_reason.empty() ? "write error" : end_reason), -1});
    flush_rows(pending);

    if (!input.finished.load(std::memory_order_acquire)) {
        // Interrupted while the reader still waits for input: cancel its read, then wait briefly.
        for (int i = 0; i < 20 && !input.finished.load(std::memory_order_acquire); ++i) {
            CancelSynchronousIo(static_cast<HANDLE>(reader.native_handle()));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    const bool reader_detached = !input.finished.load(std::memory_order_acquire);
    if (reader_detached) {
        reader.detach();
    } else {
        reader.join();
    }
    eng.publish(nullptr);
    (void)eng.collect();

    const engine::XrunCounts x = xruns.counts();
    std::cout << "device session summary (" << o.out << ")\n"
              << tally.summary() << "  engine: late starts " << x.late_starts << ", deadline misses "
              << x.deadline_misses << ", discontinuities " << x.discontinuities() << "; non-silent device blocks "
              << nonsilent.total() << "\n"
              << "  ended by: " << (end_reason.empty() ? "write error" : end_reason) << "\n";
    if (write_failed) {
        std::cerr << "cannot write " << o.out << "\n";
    }
    const int status = write_failed ? 2 : 0;
    if (reader_detached) {
        // The reader thread may still be inside std::cin. Returning from main() would destroy the
        // standard streams under it, so end the process without running static destructors. The
        // CSV file has been flushed row by row; flush the console streams first.
        out.close();
        std::cout.flush();
        std::cerr.flush();
        std::quick_exit(status);
    }
    return status;
}

} // namespace

int main(int argc, char** argv) {
    const std::optional<Options> parsed = parse(argc, argv);
    if (!parsed) {
        usage();
        return 2;
    }
    const Options& o = *parsed;
    if (o.mode == audio::ShareMode::Exclusive && !o.simulate && !exclusive_allowed()) {
        std::cerr << "exclusive mode stops all other audio on the device; set HP_ALLOW_EXCLUSIVE_TEST=1 to allow it\n";
        return 2;
    }
    if (o.device_session) {
        return device_session(o);
    }
    std::ofstream events_out;
    std::ofstream summary_out;
    const std::string summary_file = o.events.empty() ? std::string{} : timing::summary_path(o.events);
    if (!o.events.empty()) {
        events_out.open(o.events, std::ios::binary | std::ios::trunc);
        summary_out.open(summary_file, std::ios::binary | std::ios::trunc);
        events_out << timing::csv_events_header();
        summary_out << timing::csv_summary_header();
        events_out.flush();
        summary_out.flush();
        if (!events_out.good() || !summary_out.good()) {
            std::cerr << "cannot write " << o.events << " or " << summary_file << "\n";
            return 2;
        }
    }
    std::cout << "hp-timing-harness" << (o.simulate ? " (SIMULATED DEVICE: smoke test only, not evidence)" : "") << "\n"
              << "Only results from the prepared reference machine count as evidence.\n"
              << "The device receives digital silence only.\n";
    const win::ProcessorTopology topology = win::processor_topology();
    std::cout << "processors: " << topology.logical << " logical, " << topology.cores << " cores, "
              << topology.classes << " efficiency class(es); highest class " << topology.performance_logical
              << " logical on " << topology.performance_cores << " cores; default helpers "
              << win::default_worker_count() << "\n";
    if (o.node_cost_us != 0 || o.insert_cost_us != 0) {
        calibrate_burn();
        std::cout << "node cost calibration: " << burn_iterations_per_us << " iterations per microsecond\n";
    }
    unsigned passed = 0;
    for (unsigned i = 0; i < o.runs; ++i) {
        const RunResult r = run_once(o, i);
        if (!r.opened) {
            std::cout << "run " << (i + 1) << ": could not open the device\n";
            return 2;
        }
        std::cout << "  callbacks " << r.measured_blocks << " (" << r.blocks << " with start-up), edits "
                  << r.edits_published << "/" << o.edits << ", late starts " << r.xruns.late_starts
                  << ", deadline misses " << r.xruns.deadline_misses << ", timeline discontinuities "
                  << r.xruns.timeline_discontinuities << ", device discontinuities "
                  << r.xruns.device_discontinuities << ", underruns " << r.stream.underruns << ", stalls "
                  << r.stream.wait_timeouts << ", stream losses " << r.manager.losses << ", non-silent device blocks "
                  << r.stream.nonzero_output_blocks << " -> " << (r.passed ? "PASS" : "FAIL") << "\n"
                  << "  pool: runs " << r.pool_runs << ", helpers offered " << r.helpers_offered << ", helper joins "
                  << r.helper_joins << ", wake-up calls " << r.wakeup_calls << ", late wake-ups " << r.late_wakeups
                  << ", serial runs (a helper still inside the previous run) " << r.serial_runs << "\n"
                  << "  gate: serial by cost " << r.serial_by_cost << ", handed to the pool " << r.parallel_blocks
                  << " (of which probes " << r.gate_probes << "; see the pool's serial runs), helpers requested "
                  << r.helpers_requested << ", mode switches " << r.gate_switches
                  << ", cost estimate " << r.cost_estimate_us << " us, largest block cost " << r.max_cost_us
                  << " us (since start-up)\n";
        if (!report_events(r, i + 1, o.events.empty() ? nullptr : &events_out,
                           o.events.empty() ? nullptr : &summary_out)) {
            std::cerr << "cannot write " << o.events << " or " << summary_file << "\n";
            return 2;
        }
        if (r.passed) {
            ++passed;
        }
    }
    if (!o.events.empty()) {
        std::cout << "events written to " << o.events << ", run summaries to " << summary_file << "\n";
    }
    std::cout << "result: " << passed << " of " << o.runs << " runs passed"
              << (o.simulate ? " (simulated: not evidence)" : "") << "\n";
    return passed == o.runs ? 0 : 1;
}
