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
// Besides the xrun counters it prints the worker-pool counters and the cost-gate counters (blocks
// rendered serially because they were cheap, blocks handed to the pool with helpers requested,
// of which the pool may still have run some on the audio thread alone (its "serial runs"), probe
// blocks after an over-budget block, helpers requested, mode switches, the cost estimate and the
// largest block cost).
//
// Exit status: 0 all runs passed, 1 a run failed, 2 usage or set-up error.

#include "hp/audio/device_manager.hpp"
#include "hp/audio/engine_callback.hpp"
#include "hp/engine/engine.hpp"
#include "hp/engine/graph.hpp"
#include "hp/engine/xrun.hpp"
#include "hp/platform/win/wasapi.hpp"
#include "hp/platform/win/win.hpp"
#include "hp/render/nodes.hpp"

#include <windows.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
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
                 "                         [--node-cost-us N] [--insert-cost-us N] [--simulate [--simulate-stall MS]]\n";
}

std::optional<Options> parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        const auto next = [&]() -> std::string_view { return i + 1 < argc ? std::string_view(argv[++i]) : std::string_view{}; };
        if (a == "--simulate") {
            o.simulate = true;
        } else if (a == "--simulate-stall") {
            const auto v = number<unsigned>(next());
            if (!v || *v == 0 || *v > 10000) {
                return std::nullopt;
            }
            o.simulate_stall_ms = *v;
        } else if (a == "--node-cost-us" || a == "--insert-cost-us") {
            const auto v = number<unsigned>(next());
            if (!v || *v > (a == "--node-cost-us" ? 5000u : 50000u)) {
                return std::nullopt;
            }
            (a == "--node-cost-us" ? o.node_cost_us : o.insert_cost_us) = *v;
        } else if (a == "--runs") {
            const auto v = number<unsigned>(next());
            if (!v || *v == 0) {
                return std::nullopt;
            }
            o.runs = *v;
        } else if (a == "--minutes" || a == "--seconds") {
            const auto v = number<unsigned>(next());
            if (!v || *v == 0) {
                return std::nullopt;
            }
            o.seconds = a == "--minutes" ? 60.0 * *v : static_cast<double>(*v);
        } else if (a == "--edits") {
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
            } else if (a == "--rate") {
                o.rate = *v;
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
    std::uint64_t blocks = 0;
    std::string device;
    std::uint32_t period = 0;
    std::uint32_t rate = 0;
    bool opened = false;
    bool passed = false;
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
    engine::EngineConfig config;
    config.pool = &pool;
    config.xrun = &xruns;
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
    audio::EngineRenderCallback callback(eng, audio::OutputPolicy::Silence);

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
    const engine::XrunCounts baseline = xruns.counts();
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

    r.xruns = engine::counts_since(xruns.counts(), baseline);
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
    r.blocks = callback.blocks();
    eng.publish(nullptr);
    (void)eng.collect();
    r.passed = r.opened && r.xruns.total() == 0 && r.stream.underruns == 0 && r.stream.wait_timeouts == 0 &&
               r.manager.losses == 0 && r.edits_published == o.edits;
    return r;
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
        std::cout << "  callbacks " << r.blocks << ", edits " << r.edits_published << "/" << o.edits << ", late starts "
                  << r.xruns.late_starts << ", deadline misses " << r.xruns.deadline_misses
                  << ", timeline discontinuities " << r.xruns.timeline_discontinuities << ", device discontinuities "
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
        if (r.passed) {
            ++passed;
        }
    }
    std::cout << "result: " << passed << " of " << o.runs << " runs passed"
              << (o.simulate ? " (simulated: not evidence)" : "") << "\n";
    return passed == o.runs ? 0 : 1;
}
