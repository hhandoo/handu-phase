// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/latency.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace hp::engine {

namespace {

bool valid_rate(double rate) noexcept {
    return rate > 0.0 && std::isfinite(rate);
}

} // namespace

LatencyReport make_latency_report(const LatencySources& sources) {
    if (!valid_rate(sources.sample_rate)) {
        throw std::invalid_argument("hp::engine::make_latency_report: sample rate must be positive and finite");
    }
    LatencyReport r;
    r.sample_rate = sources.sample_rate;
    r.output_frames = sources.output_device_frames;
    r.input_frames = sources.has_input ? sources.input_device_frames : 0;
    r.plan_frames = sources.plan_latency_frames;
    r.reported_round_trip_frames = std::int64_t{r.output_frames} + std::int64_t{r.input_frames} +
                                   std::int64_t{sources.user_offset_frames};
    if (sources.measured_round_trip_frames.has_value()) {
        r.round_trip_frames = std::int64_t{*sources.measured_round_trip_frames};
        r.calibrated = true;
    } else {
        r.round_trip_frames = r.reported_round_trip_frames;
        r.calibrated = false;
    }
    r.playback_frames = std::int64_t{r.plan_frames} + std::int64_t{r.output_frames};
    r.record_offset_frames = r.round_trip_frames;
    return r;
}

LoopbackCalibrator::LoopbackCalibrator(const LoopbackConfig& config) : config_(config) {
    if (!valid_rate(config.sample_rate)) {
        throw std::invalid_argument("hp::engine::LoopbackCalibrator: sample rate must be positive and finite");
    }
    if (config.pulses == 0 || config.pulse_frames == 0 || config.interval_frames == 0) {
        throw std::invalid_argument("hp::engine::LoopbackCalibrator: pulses, pulse width and interval must be non-zero");
    }
    if (config.pulse_frames >= config.interval_frames || config.max_latency_frames >= config.interval_frames) {
        throw std::invalid_argument(
            "hp::engine::LoopbackCalibrator: pulse width and maximum latency must be below the interval");
    }
    if (!(config.threshold_fraction > 0.0f) || !(config.threshold_fraction < 1.0f)) {
        throw std::invalid_argument("hp::engine::LoopbackCalibrator: threshold fraction must be in (0, 1)");
    }
    if (!(config_.amplitude > 0.0f) || config_.amplitude > kMaxProbeAmplitude) {
        config_.amplitude = kMaxProbeAmplitude;
    }
    threshold_ = config_.amplitude * config_.threshold_fraction;
    end_ = pulse_start(config_.pulses - 1) + std::int64_t{config_.interval_frames};
    match_.assign(config_.pulses, -1);
}

std::int64_t LoopbackCalibrator::pulse_start(std::uint32_t index) const noexcept {
    return std::int64_t{config_.lead_in_frames} + std::int64_t{index} * std::int64_t{config_.interval_frames};
}

void LoopbackCalibrator::process(const float* in, float* out, std::uint32_t frames) noexcept {
    const std::int64_t first = std::int64_t{config_.lead_in_frames};
    const std::int64_t interval = std::int64_t{config_.interval_frames};
    for (std::uint32_t f = 0; f < frames; ++f) {
        const std::int64_t p = position_ + std::int64_t{f};
        // Pulse whose window contains p (the latest pulse that started at or before p).
        std::int64_t pulse = -1;
        std::int64_t offset = 0;
        if (p >= first) {
            pulse = (p - first) / interval;
            offset = (p - first) % interval;
            if (pulse >= std::int64_t{config_.pulses}) {
                pulse = -1;
            }
        }
        if (out != nullptr) {
            out[f] = (pulse >= 0 && offset < std::int64_t{config_.pulse_frames}) ? config_.amplitude : 0.0f;
        }
        if (in != nullptr) {
            const float magnitude = std::fabs(in[f]);
            peak_ = std::max(peak_, magnitude);
            if (pulse >= 0 && offset <= std::int64_t{config_.max_latency_frames} && magnitude > threshold_) {
                std::int64_t& slot = match_[static_cast<std::size_t>(pulse)];
                if (slot < 0) {
                    slot = offset;
                }
            }
        }
    }
    position_ += std::int64_t{frames};
}

LoopbackResult LoopbackCalibrator::result() const {
    LoopbackResult r;
    r.input_peak = peak_;
    std::vector<std::int64_t> found;
    found.reserve(match_.size());
    for (const std::int64_t m : match_) {
        if (m >= 0) {
            found.push_back(m);
        }
    }
    r.matched = static_cast<std::uint32_t>(found.size());
    r.unmatched = static_cast<std::uint32_t>(match_.size() - found.size());
    if (found.empty()) {
        return r;
    }
    std::sort(found.begin(), found.end());
    r.round_trip_frames = found[(found.size() - 1) / 2];
    r.spread_frames = found.back() - found.front();
    r.ok = r.unmatched == 0 && r.spread_frames <= 1;
    return r;
}

} // namespace hp::engine
