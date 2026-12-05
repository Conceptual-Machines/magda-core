// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <magda/sdk/dsp/Biquad.hpp>

namespace magda::engine {

/**
 * @brief A sidechain key's high-pass and low-pass, 12 dB/oct each.
 *
 * A cutoff of 0 is that filter switched out. Redesigns only on a changed cutoff, so it is
 * real-time safe to set every block.
 */
class KeyFilter {
  public:
    static constexpr int kMaxChannels = 2;

    void prepare(double sampleRate) {
        sampleRate_ = sampleRate;
        highPassHz_ = -1.0f;
        lowPassHz_ = -1.0f;
        reset();
    }

    bool hasConfiguration(double sampleRate) const {
        return sampleRate_ == sampleRate;
    }

    void reset() {
        for (auto& state : highState_)
            state.reset();
        for (auto& state : lowState_)
            state.reset();
    }

    void setCutoffs(float highPassHz, float lowPassHz) {
        const auto nyquistBelow = static_cast<float>(sampleRate_ * 0.49);
        if (highPassHz != highPassHz_) {
            highPassHz_ = highPassHz;
            if (highPassHz > 0.0f)
                high_ =
                    sdk::biquad::highPass(sampleRate_, std::clamp(highPassHz, 1.0f, nyquistBelow));
            else
                for (auto& state : highState_)
                    state.reset();
        }
        if (lowPassHz != lowPassHz_) {
            lowPassHz_ = lowPassHz;
            if (lowPassHz > 0.0f)
                low_ = sdk::biquad::lowPass(sampleRate_, std::clamp(lowPassHz, 1.0f, nyquistBelow));
            else
                for (auto& state : lowState_)
                    state.reset();
        }
    }

    void process(float* samples, int channel, int numSamples) {
        const auto c = static_cast<std::size_t>(std::clamp(channel, 0, kMaxChannels - 1));
        const bool high = highPassHz_ > 0.0f;
        const bool low = lowPassHz_ > 0.0f;
        for (int n = 0; n < numSamples; ++n) {
            double x = samples[n];
            if (high)
                x = sdk::processBiquad(high_, highState_[c], x);
            if (low)
                x = sdk::processBiquad(low_, lowState_[c], x);
            samples[n] = static_cast<float>(x);
        }
    }

  private:
    double sampleRate_ = 44100.0;
    float highPassHz_ = -1.0f;
    float lowPassHz_ = -1.0f;
    sdk::BiquadCoeffs<double> high_{};
    sdk::BiquadCoeffs<double> low_{};
    std::array<sdk::BiquadState<double>, kMaxChannels> highState_{};
    std::array<sdk::BiquadState<double>, kMaxChannels> lowState_{};
};

}  // namespace magda::engine
