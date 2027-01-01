// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <bitset>

namespace magda::engine {

/**
 * @brief A Drum Grid pad's choke (#3534): a note-on another pad in its group plays fades the
 * pad out over kFadeSeconds, and it stays silent until a note of its own.
 *
 * Its voices keep running behind the silence. The pad's next note retriggers them the way any
 * repeated note does, so nothing choked comes back. A rack's
 * variations are cut by the same gate, with the chains' numbers for notes (#3915).
 */
class ChokeGate {
  public:
    static constexpr double kFadeSeconds = 0.005;

    void prepare(double sampleRate, double fadeSeconds = kFadeSeconds);
    bool hasConfiguration(double sampleRate, double fadeSeconds = kFadeSeconds) const {
        return sampleRate_ == sampleRate && fadeSeconds_ == fadeSeconds;
    }

    /**
     * @brief Applies this block's chokes to @p audio, in place, from the grid's notes @p in.
     *
     * @p own are the notes this pad plays, @p chokedBy the notes that choke it. A @p panic
     * lets the pad sound again, since a panic has stopped what was choked.
     */
    void process(const juce::MidiBuffer& in, const std::bitset<128>& own,
                 const std::bitset<128>& chokedBy, bool panic, juce::dsp::AudioBlock<float> audio,
                 int numSamples);

    /// 1 sounding, 0 choked, between while fading.
    float gain() const {
        return gain_;
    }

  private:
    /// Applies the current gain, and any fade in progress, to samples [from, to).
    void applyUntil(juce::dsp::AudioBlock<float> audio, int from, int to);

    double sampleRate_ = 0.0;
    double fadeSeconds_ = kFadeSeconds;
    float gain_ = 1.0f;
    float step_ = 0.0f;
    int fadeLeft_ = 0;
};

}  // namespace magda::engine
