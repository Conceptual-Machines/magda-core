// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

#include "exec/NoteFractions.hpp"

namespace magda::engine {

/**
 * @brief A rack chain's MIDI, heard later by a delay that may change every block (#3578).
 *
 * Events keep their order: each is due no earlier than the one before it, so a shortened
 * delay waits out what is already in flight. A note-on is taken only with room for its
 * note-off, and the note-off of a note-on that was dropped is dropped with it.
 */
class NoteDelayLine {
  public:
    /// Events in flight. Four bars at 20 BPM of a dense note stream fit.
    static constexpr int kCapacity = 32768;

    /// Off the audio thread: sizes the ring and empties it.
    void prepare(double sampleRate);

    bool hasConfiguration(double sampleRate) const {
        return sampleRate_ == sampleRate;
    }

    /**
     * @brief Takes this block's events at @p delaySamples and writes what falls due in it.
     *
     * A @p panic empties the line first; the caller passes the panic on.
     */
    void process(const juce::MidiBuffer& in, const NoteFractions& inFractions, bool panic,
                 int delaySamples, juce::MidiBuffer& out, NoteFractions& outFractions,
                 int numSamples);

    /// Drops everything in flight.
    void clear();

    /// The delay the line last ran at, for a block whose values do not apply.
    int lastDelaySamples() const {
        return lastDelay_;
    }

    /// Events dropped for want of room since prepare(). Safe to read while rendering.
    std::uint32_t dropped() const {
        return dropped_.load(std::memory_order_relaxed);
    }

    int pending() const {
        return count_;
    }

  private:
    struct Event {
        std::int64_t due = 0;
        float fraction = 0.0f;
        std::array<std::uint8_t, 3> data{};
        std::uint8_t size = 0;
    };

    void push(const Event& event);
    void countDrop();

    std::vector<Event> ring_;
    int head_ = 0;
    int count_ = 0;

    /// Taken note-ons whose note-off has not arrived, per (channel, note); room is kept for them.
    std::array<std::uint16_t, 16 * 128> held_{};
    int owedOffs_ = 0;
    /// Dropped note-ons whose note-off is still to come, so it is dropped too.
    std::array<std::uint16_t, 16 * 128> droppedOns_{};

    std::int64_t now_ = 0;
    std::int64_t lastDue_ = 0;
    int lastDelay_ = 0;
    double sampleRate_ = 0.0;
    std::atomic<std::uint32_t> dropped_{0};
};

}  // namespace magda::engine
