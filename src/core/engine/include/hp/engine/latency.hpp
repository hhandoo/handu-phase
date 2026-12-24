// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_engine: latency reporting and loopback calibration.
//
// Latency report. The device back end reports how many frames lie between the engine and the
// converters on each side (buffer, stream latency and safety offsets). Those numbers are hints:
// drivers are known to under-report. make_latency_report() combines them with the user's driver
// offset, the render plan's own latency and, when available, a measured round trip, and says
// whether the result is calibrated. All values are in frames at the stream's sample rate; the
// _ms helpers convert for display.
//
// Loopback calibration. With a physical loopback path (output wired to input), LoopbackCalibrator
// emits a short train of rectangular pulses on the output, finds their onsets on the input and
// reports the round trip in frames. The pulses are quiet (at most kMaxProbeAmplitude, -40 dBFS)
// and the emitting window is short. process() is real-time safe; everything is preallocated by
// the constructor. The calibrator knows nothing about devices: the caller feeds it the input and
// output blocks of a duplex stream (or, in tests, a simulated loop).

#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace hp::engine {

// ---- latency report -----------------------------------------------------------------------------

struct LatencySources {
    double sample_rate = 48000.0;
    std::uint32_t output_device_frames = 0; ///< reported by the back end for the output side
    bool has_input = false;
    std::uint32_t input_device_frames = 0;  ///< reported by the back end for the input side
    std::int32_t user_offset_frames = 0;    ///< user-entered driver offset, added to the round trip
    std::uint32_t plan_latency_frames = 0;  ///< RenderPlan::output_latency() of the live plan
    /// Round trip measured by loopback calibration on this stream; replaces the reported value.
    std::optional<std::uint32_t> measured_round_trip_frames;
};

struct LatencyReport {
    double sample_rate = 48000.0;
    std::uint32_t output_frames = 0;           ///< device output latency (reported)
    std::uint32_t input_frames = 0;            ///< device input latency (reported, 0 without input)
    std::uint32_t plan_frames = 0;             ///< processing latency of the render plan
    std::int64_t reported_round_trip_frames = 0; ///< input + output + user offset
    std::int64_t round_trip_frames = 0;        ///< measured if calibrated, otherwise reported
    bool calibrated = false;
    /// Playback latency heard at the output for material on the timeline: plan + output.
    std::int64_t playback_frames = 0;
    /// Shift that aligns a recording with the playback it was made against (the round trip).
    std::int64_t record_offset_frames = 0;

    [[nodiscard]] double to_ms(std::int64_t frames) const noexcept {
        return sample_rate > 0.0 ? static_cast<double>(frames) * 1000.0 / sample_rate : 0.0;
    }
    [[nodiscard]] double round_trip_ms() const noexcept { return to_ms(round_trip_frames); }
    [[nodiscard]] double output_ms() const noexcept { return to_ms(output_frames); }
    [[nodiscard]] double input_ms() const noexcept { return to_ms(input_frames); }
    [[nodiscard]] double playback_ms() const noexcept { return to_ms(playback_frames); }
};

/// Not real-time. Throws std::invalid_argument for a sample rate that is not a positive finite
/// number.
[[nodiscard]] LatencyReport make_latency_report(const LatencySources& sources);

// ---- loopback calibration -----------------------------------------------------------------------

/// Largest pulse amplitude the calibrator emits (linear, -40 dBFS).
inline constexpr float kMaxProbeAmplitude = 0.01f;

struct LoopbackConfig {
    double sample_rate = 48000.0;
    float amplitude = kMaxProbeAmplitude;  ///< clamped to (0, kMaxProbeAmplitude]
    std::uint32_t pulse_frames = 4;        ///< width of each pulse
    std::uint32_t interval_frames = 9600;  ///< distance between pulse starts
    std::uint32_t pulses = 4;
    std::uint32_t lead_in_frames = 4800;   ///< silence before the first pulse
    /// Largest round trip that is searched for; must be smaller than interval_frames.
    std::uint32_t max_latency_frames = 8000;
    /// Onset threshold as a fraction of the amplitude.
    float threshold_fraction = 0.5f;
};

struct LoopbackResult {
    bool ok = false;               ///< every pulse matched and the matches agree within one frame
    std::int64_t round_trip_frames = -1; ///< median of the matched pulses, -1 if none matched
    std::uint32_t matched = 0;
    std::uint32_t unmatched = 0;
    std::int64_t spread_frames = 0; ///< largest minus smallest match
    float input_peak = 0.0f;       ///< largest input magnitude seen
};

class LoopbackCalibrator {
public:
    /// Not real-time. Throws std::invalid_argument for a configuration that cannot work (zero
    /// pulses or widths, max_latency_frames >= interval_frames, bad sample rate or threshold).
    explicit LoopbackCalibrator(const LoopbackConfig& config);

    /// Real-time. Writes the probe signal for the next `frames` frames into `out` (mono; may be
    /// null) and scans `in` (mono; may be null) for onsets. Both refer to the same frames of a
    /// duplex stream.
    void process(const float* in, float* out, std::uint32_t frames) noexcept;

    /// True once every pulse has been emitted and the search window after the last one is over.
    [[nodiscard]] bool finished() const noexcept { return position_ >= end_; }
    /// Frames processed so far.
    [[nodiscard]] std::int64_t position() const noexcept { return position_; }
    /// Absolute frame of the first sample of pulse `index`.
    [[nodiscard]] std::int64_t pulse_start(std::uint32_t index) const noexcept;

    /// Not real-time (sorts a copy).
    [[nodiscard]] LoopbackResult result() const;

    [[nodiscard]] const LoopbackConfig& config() const noexcept { return config_; }

private:
    LoopbackConfig config_;
    float threshold_ = 0.0f;
    std::int64_t position_ = 0;
    std::int64_t end_ = 0;
    float peak_ = 0.0f;
    std::vector<std::int64_t> match_; // per pulse: onset - start, or -1
};

} // namespace hp::engine
