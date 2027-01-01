// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "core/NoteTagMessage.hpp"
#include "core/VariationKeys.hpp"
#include "core/VariationPicker.hpp"
#include "plan/RenderPlan.hpp"

namespace magda::engine {

/**
 * @brief A rack's notes sent to one variation of its chains per hit (#3915), or to the chain of
 * the channel they name (#3938).
 *
 * A note says its channel in a NoteTagMessage just ahead of it. Live notes do not, and play the
 * rack's live channel, which their note-offs follow when it changes under them.
 *
 * Shared by the plans of one rack, so an edit does not restart the turns. Its state follows the
 * chains by id; the audio thread alone touches it after prepare().
 */
class HitRouter {
  public:
    /// How long a cut chain fades; its voices are stopped as the fade ends, whatever they play.
    static constexpr double kFadeSeconds = 0.003;

    /** @brief What the plan and its values say about the rack's chains, in port order. */
    struct Chains {
        std::span<const ChainZones> zones;
        std::span<const HitRoute> routes;
        HitRules rules;
        /// The rack, which the articulation lane may send a variation (#3921).
        RackId rack = INVALID_RACK_ID;
        /// The chains that take turns at all, by bit.
        std::uint64_t playable = ~std::uint64_t{0};
        /// The channel a note that names none plays, or 0 for its own MIDI channel's (#3938).
        int liveChannel = 0;
    };

    void prepare(double sampleRate);
    bool hasConfiguration(double sampleRate) const {
        return sampleRate_ == sampleRate;
    }

    /** @brief Starts the sequence again, as the transport starts. */
    void restart() {
        picker_.restart();
        selected_ = 0;
    }

    /** @brief Forgets what is sounding, which a panic or a silent rack has ended. */
    void forgetNotes();

    /**
     * @brief Routes a block of @p in to @p outs, one buffer per chain.
     *
     * @p hits gets a note-on for every gate a hit opens, the chain's index, or closes, that plus
     * kHitCutOffset.
     */
    void process(const Chains& chains, const juce::MidiBuffer& in, juce::MidiBuffer& hits,
                 std::span<juce::MidiBuffer* const> outs, int numSamples);

    /** @brief The variation the lane or the keys have picked (#3918, #3921), or 0 for turns. */
    int pickedVariation() const {
        if (selected_ > 0 && selected_ <= variations_)
            return selected_;
        return keys_.picked(variations_);
    }

    /** @brief The chains @p note is sounding on, by bit. */
    std::uint64_t routed(int channel, int note) const {
        return routed_[slotOf(channel, note)];
    }

  private:
    static constexpr int kNone = -1;

    static std::size_t slotOf(int channel, int note) {
        return static_cast<std::size_t>(((channel - 1) & 15) * 128 + (note & 127));
    }

    /// Moves the state onto @p routes where the rack's chains were added, removed or reordered.
    void follow(std::span<const HitRoute> routes);
    /// The chains a hit plays, by bit.
    std::uint64_t pick(const Chains& chains, int note, int velocity);
    /// The chain of the channel a note-on names, by bit; a channel the rack lacks is the first's.
    std::uint64_t channelFor(const Chains& chains, const juce::MidiMessage& message);
    /// The chains a note-off or aftertouch goes to, by bit, letting go of those it ends.
    std::uint64_t release(const Chains& chains, const juce::MidiMessage& message);
    /// The channel the tag ahead of @p message names, or -1 without one. Takes the tag.
    int takeTag(const juce::MidiMessage& message);
    void strike(const Chains& chains, const juce::MidiMessage& message, int at,
                juce::MidiBuffer& hits, std::span<juce::MidiBuffer* const> outs);
    /// @p picked if the hit could play it, else @p lowest, the lowest it could.
    int takePicked(int picked, int lowest);
    /// Starts the fade of every chain in @p cut at @p at.
    void cut(std::uint64_t cut, int at, juce::MidiBuffer& hits);
    /// Stops the voices of every chain whose fade has ended by @p upTo.
    void stopFaded(std::span<juce::MidiBuffer* const> outs, int upTo);

    double sampleRate_ = 0.0;
    int fadeSamples_ = 1;
    VariationPicker picker_;
    VariationKeys keys_;
    /// What the articulation lane chose since the transport or a key last had the say, or 0.
    int selected_ = 0;
    std::size_t count_ = 0;
    /// The highest variation of the chains.
    int variations_ = 0;
    std::array<ChainId, kMaxZoneRoutes> ids_{};
    std::array<std::uint32_t, kMaxZoneRoutes> stamps_{};
    /// The sample, from this block's start, at which a cut chain's voices stop; kNone if not cut.
    std::array<int, kMaxZoneRoutes> stopAt_{};
    /// The MIDI channels each chain was struck on since its voices were last stopped, by bit.
    std::array<std::uint16_t, kMaxZoneRoutes> struckOn_{};
    /// The tag waiting for the note it is for, and which chain each live note struck, by bit.
    std::optional<NoteTagMessage> tag_;
    std::array<std::uint64_t, 16 * 128> live_{};
    /// The chains holding each note, and those still sounding it, released or not, by bit.
    std::array<std::uint64_t, 16 * 128> routed_{};
    std::array<std::uint64_t, 16 * 128> ringing_{};
};

}  // namespace magda::engine
