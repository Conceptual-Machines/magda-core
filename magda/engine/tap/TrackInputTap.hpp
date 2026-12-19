// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cstdint>
#include <magda/sdk/audio/BufferView.hpp>
#include <memory>
#include <vector>

#include "exec/RenderContext.hpp"

namespace magda::engine {

/**
 * @brief A track's input as a take records it, when that input is another track (#3632).
 *
 * The track's LiveInputMeter op writes every block, wherever it renders, ahead or at the callback,
 * so the last second is kept by block clock and a take reads its block back once the plan has run.
 * A take holds the tap while it lives, and the store keeps a held tap past the op that fed it.
 */
class TrackInputTap {
  public:
    TrackInputTap();
    ~TrackInputTap();
    TrackInputTap(const TrackInputTap&) = delete;
    TrackInputTap& operator=(const TrackInputTap&) = delete;

    /// Publishing thread: room for @p numChannels at @p sampleRate, made anew only when either
    /// changes.
    void prepare(int numChannels, double sampleRate);

    void hold() noexcept;
    void release() noexcept;
    bool held() const noexcept;

    int numChannels() const noexcept;

    /** @brief Whichever thread renders the op. Keep one block at its place on the block clock. */
    void write(ConstBufferView block, const BlockInfo& info) noexcept;

    /// Audio thread: the input from @p start on, into @p out. Silence for what no block has
    /// written yet, or what the ring has since written over.
    void read(SamplePosition start, juce::dsp::AudioBlock<float> out) const noexcept;

  private:
    /// Relaxed atomics: a writer missing its deadline glitches a take as it glitches the output,
    /// without a data race.
    struct Ring {
        Ring(int channels, std::int64_t length, double rate);
        int numChannels;
        std::int64_t frames;
        double sampleRate;
        std::unique_ptr<std::atomic<float>[]> samples;
        /// One past the latest block written, released after its samples.
        std::atomic<std::int64_t> writtenEnd{0};
    };

    std::atomic<Ring*> ring_{nullptr};
    /// Every ring made, kept until this goes: a writer may still hold the one a prepare replaced.
    std::vector<std::unique_ptr<Ring>> rings_;
    std::atomic<int> holders_{0};
};

}  // namespace magda::engine
