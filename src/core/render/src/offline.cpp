// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/render/offline.hpp"

#include "hp/audio/wav.hpp"
#include "hp/engine/engine.hpp"
#include "hp/engine/worker_pool.hpp"
#include "hp/render/nodes.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>

namespace hp::render {

namespace {

using engine::GraphDesc;
using engine::NodeId;

struct PresetInfo {
    std::string_view name;
    std::string_view description;
};

constexpr PresetInfo kPresets[] = {
    {"mix", "16 noise tracks through filters, group buses, a send and look-ahead nodes"},
    {"impulse", "an impulse on two paths, one with 2000 samples of latency (compensated)"},
    {"null", "like impulse with the delayed path inverted; compensated output is silent"},
    {"noise", "one noise source at -12 dBFS"},
    {"silence", "a silent source"},
};

GraphDesc base(const PresetOptions& options, NodeId output) {
    GraphDesc g;
    g.channels = options.channels;
    g.max_block = options.max_block;
    g.output = output;
    g.version = 1;
    return g;
}

GraphDesc make_mix(const PresetOptions& options) {
    GraphDesc g = base(options, 1000);
    const std::uint32_t it = options.filter_iterations;
    g.add_node(1000, std::make_shared<Mixer>(), "master");
    g.add_node(900, std::make_shared<OnePole>(it, 0.7f), "send bus");
    g.add_node(901, std::make_shared<LatencyNode>(37), "send look-ahead");
    g.add_node(902, std::make_shared<Gain>(0.0625f), "send return");
    g.add_node(950, std::make_shared<LatencyNode>(5), "track 3 look-ahead");
    for (NodeId b = 0; b < 4; ++b) {
        g.add_node(800 + b, std::make_shared<Gain>(0.125f + 0.03125f * static_cast<float>(b)), "group " + std::to_string(b));
    }
    for (NodeId t = 0; t < 16; ++t) {
        g.add_node(100 + t, std::make_shared<NoiseSource>(1234u + t * 77u), "source " + std::to_string(t));
        g.add_node(200 + t, std::make_shared<OnePole>(it, 0.3f + 0.01f * static_cast<float>(t)),
                   "filter " + std::to_string(t));
    }
    // Edges in a scrambled order: the compiler, not insertion order, fixes the summation order.
    for (NodeId t = 16; t-- > 0;) {
        if (t == 3) {
            g.connect(200 + t, 950);
            g.connect(950, 800 + (t % 4));
        } else {
            g.connect(200 + t, 800 + (t % 4));
        }
        g.connect(100 + t, 200 + t);
        if (t % 4 == 0) {
            g.connect(200 + t, 900);
        }
    }
    g.connect(902, 1000);
    g.connect(901, 902);
    g.connect(900, 901);
    for (NodeId b = 4; b-- > 0;) {
        g.connect(800 + b, 1000);
    }
    return g;
}

GraphDesc make_impulse(const PresetOptions& options, bool inverted) {
    GraphDesc g = base(options, 100);
    g.add_node(100, std::make_shared<Mixer>(), "master");
    g.add_node(1, std::make_shared<ImpulseSource>(0, 1.0f), "impulse");
    g.add_node(10, std::make_shared<Gain>(0.5f), "track A");
    g.add_node(20, std::make_shared<LatencyNode>(2000), "track B look-ahead");
    g.add_node(21, std::make_shared<Gain>(inverted ? -0.5f : 0.5f), "track B");
    g.connect(1, 10);
    g.connect(1, 20);
    g.connect(20, 21);
    g.connect(10, 100);
    g.connect(21, 100);
    return g;
}

GraphDesc make_single(const PresetOptions& options, std::shared_ptr<engine::Node> source, std::string name) {
    GraphDesc g = base(options, 2);
    g.add_node(1, std::move(source), std::move(name));
    g.add_node(2, std::make_shared<Mixer>(), "master");
    g.connect(1, 2);
    return g;
}

} // namespace

std::vector<std::string_view> preset_names() {
    std::vector<std::string_view> names;
    for (const PresetInfo& p : kPresets) {
        names.push_back(p.name);
    }
    return names;
}

std::string_view preset_description(std::string_view name) noexcept {
    for (const PresetInfo& p : kPresets) {
        if (p.name == name) {
            return p.description;
        }
    }
    return {};
}

std::optional<GraphDesc> make_preset(std::string_view name, const PresetOptions& options) {
    if (name == "mix") {
        return make_mix(options);
    }
    if (name == "impulse") {
        return make_impulse(options, false);
    }
    if (name == "null") {
        return make_impulse(options, true);
    }
    if (name == "noise") {
        return make_single(options, std::make_shared<NoiseSource>(20261225u, 0.25f), "noise");
    }
    if (name == "silence") {
        return make_single(options, std::make_shared<SilenceSource>(), "silence");
    }
    return std::nullopt;
}

OfflineResult render_offline(const GraphDesc& graph, const OfflineOptions& options) {
    if (options.sample_rate == 0 || options.callback_frames == 0) {
        throw std::invalid_argument("hp::render::render_offline: sample rate and callback size must be non-zero");
    }
    if (graph.channels == 0 || graph.channels > engine::kMaxChannels) {
        throw std::invalid_argument("hp::render::render_offline: unsupported channel count");
    }
    for (const GraphDesc::Entry& entry : graph.nodes) {
        if (entry.node) {
            entry.node->prepare(static_cast<double>(options.sample_rate), graph.max_block, graph.channels);
        }
    }
    engine::CompileResult compiled = engine::compile_plan(graph);
    if (!compiled) {
        throw std::runtime_error("hp::render::render_offline: graph does not compile: " + compiled.message);
    }

    std::unique_ptr<engine::PortableWorkerPool> pool;
    if (options.workers > 0) {
        pool = std::make_unique<engine::PortableWorkerPool>(options.workers);
    }
    engine::EngineConfig config;
    config.pool = pool.get();
    // An offline render has no deadline, and the render hashes must cover the parallel path:
    // every block with helpers is rendered in parallel, whatever it costs.
    config.parallel_gate = engine::ParallelGateOptions::always_parallel();
    engine::Engine eng(config);
    OfflineResult result;
    result.plan_latency = compiled.plan->output_latency();
    result.channels = graph.channels;
    eng.publish(std::move(compiled.plan));

    audio::WavEncoder encoder(audio::WavSpec{options.sample_rate, graph.channels, options.format});
    std::vector<std::vector<float>> buffers(graph.channels, std::vector<float>(options.callback_frames));
    std::vector<float*> rows(graph.channels);
    for (std::uint32_t c = 0; c < graph.channels; ++c) {
        rows[c] = buffers[c].data();
    }
    std::uint64_t done = 0;
    while (done < options.frames) {
        const auto n = static_cast<std::uint32_t>(std::min<std::uint64_t>(options.callback_frames, options.frames - done));
        engine::BlockContext ctx;
        ctx.frames = n;
        ctx.sample_time = static_cast<std::int64_t>(done);
        ctx.sample_rate = static_cast<double>(options.sample_rate);
        eng.process(ctx, rows.data(), graph.channels);
        for (std::uint32_t c = 0; c < graph.channels; ++c) {
            for (std::uint32_t f = 0; f < n; ++f) {
                result.peak = std::max(result.peak, std::fabs(rows[c][f]));
            }
        }
        encoder.append(rows.data(), n);
        done += n;
    }
    eng.publish(nullptr);
    (void)eng.collect();
    result.frames = done;
    result.wav = encoder.finish();
    result.hash = audio::fnv1a64(result.wav);
    return result;
}

} // namespace hp::render
