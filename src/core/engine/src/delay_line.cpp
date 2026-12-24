// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/engine/delay_line.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace hp::engine {

DelayLine::DelayLine(std::uint32_t channels, std::uint32_t delay) : channels_(channels), delay_(delay) {
    if (channels == 0 || channels > kMaxChannels) {
        throw std::invalid_argument("hp::engine::DelayLine: channel count out of range");
    }
    if (delay_ > 0) {
        const std::size_t samples = std::size_t{channels_} * std::size_t{delay_};
        history_ = std::make_unique<float[]>(samples); // value-initialised: silence
    }
}

template <bool Add>
void DelayLine::run(const float* const* in, float* const* out, std::uint32_t frames) noexcept {
    if (delay_ == 0) {
        for (std::uint32_t c = 0; c < channels_; ++c) {
            if constexpr (Add) {
                for (std::uint32_t f = 0; f < frames; ++f) {
                    out[c][f] += in[c][f];
                }
            } else if (out[c] != in[c]) {
                std::memcpy(out[c], in[c], sizeof(float) * frames);
            }
        }
        return;
    }
    std::uint32_t end_position = position_;
    for (std::uint32_t c = 0; c < channels_; ++c) {
        float* history = history_.get() + std::size_t{c} * delay_;
        const float* source = in[c];
        float* destination = out[c];
        std::uint32_t pos = position_;
        for (std::uint32_t f = 0; f < frames; ++f) {
            const float delayed = history[pos];
            history[pos] = source[f];
            if constexpr (Add) {
                destination[f] += delayed;
            } else {
                destination[f] = delayed;
            }
            pos = (pos + 1 == delay_) ? 0 : pos + 1;
        }
        end_position = pos;
    }
    position_ = end_position;
}

void DelayLine::process(const float* const* in, float* const* out, std::uint32_t frames) noexcept {
    run<false>(in, out, frames);
}

void DelayLine::accumulate(const float* const* in, float* const* accumulator, std::uint32_t frames) noexcept {
    run<true>(in, accumulator, frames);
}

void DelayLine::reset() noexcept {
    if (history_) {
        std::fill_n(history_.get(), std::size_t{channels_} * std::size_t{delay_}, 0.0f);
    }
    position_ = 0;
}

} // namespace hp::engine
