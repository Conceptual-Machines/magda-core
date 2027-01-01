// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "exec/ChokeGate.hpp"

#include <algorithm>
#include <cmath>

namespace magda::engine {

void ChokeGate::prepare(double sampleRate, double fadeSeconds) {
    sampleRate_ = sampleRate;
    fadeSeconds_ = fadeSeconds;
    gain_ = 1.0f;
    step_ = 0.0f;
    fadeLeft_ = 0;
}

void ChokeGate::process(const juce::MidiBuffer& in, const std::bitset<128>& own,
                        const std::bitset<128>& chokedBy, bool panic,
                        juce::dsp::AudioBlock<float> audio, int numSamples) {
    if (panic) {
        gain_ = 1.0f;
        fadeLeft_ = 0;
    }

    int done = 0;
    for (const auto metadata : in) {
        const auto message = metadata.getMessage();
        if (!message.isNoteOn())
            continue;
        const auto note = static_cast<std::size_t>(message.getNoteNumber());
        const auto at = std::clamp(metadata.samplePosition, 0, numSamples);
        if (own.test(note)) {
            applyUntil(audio, done, at);
            done = at;
            gain_ = 1.0f;
            fadeLeft_ = 0;
        } else if (chokedBy.test(note) && (gain_ > 0.0f || fadeLeft_ > 0)) {
            applyUntil(audio, done, at);
            done = at;
            fadeLeft_ = std::max(1, static_cast<int>(std::lround(fadeSeconds_ * sampleRate_)));
            step_ = gain_ / static_cast<float>(fadeLeft_);
        }
    }
    applyUntil(audio, done, numSamples);
}

void ChokeGate::applyUntil(juce::dsp::AudioBlock<float> audio, int from, int to) {
    if (to <= from)
        return;
    const auto channels = audio.getNumChannels();

    // The fade, sample by sample, then whatever it reached held to the end of the run.
    while (fadeLeft_ > 0 && from < to) {
        gain_ = std::max(0.0f, gain_ - step_);
        --fadeLeft_;
        if (fadeLeft_ == 0)
            gain_ = 0.0f;
        for (std::size_t c = 0; c < channels; ++c)
            audio.getChannelPointer(c)[from] *= gain_;
        ++from;
    }
    if (from >= to || gain_ == 1.0f)
        return;
    audio.getSubBlock(static_cast<std::size_t>(from), static_cast<std::size_t>(to - from))
        .multiplyBy(gain_);
}

}  // namespace magda::engine
