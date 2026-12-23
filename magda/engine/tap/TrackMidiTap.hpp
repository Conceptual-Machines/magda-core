// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "exec/RenderContext.hpp"

namespace magda::engine {

/**
 * @brief The MIDI one track hands another, as a take records it (#3797).
 *
 * The MIDI counterpart of TrackInputTap: the route's gate writes every block, wherever it renders,
 * and a take reads its block back by block clock once the plan has run. A take holds the tap while
 * it lives, and the store keeps a held tap past the op that fed it.
 */
class TrackMidiTap {
  public:
    /// A power of two, far past what render-ahead's 100 ms carries.
    static constexpr std::int64_t kCapacity = 8192;

    void hold() noexcept;
    void release() noexcept;
    bool held() const noexcept;

    /**
     * @brief Whichever thread renders the op. Keep one block's events at their place on the clock.
     *
     * Replaces whatever was kept from the block's start on, so a block rendered again is not
     * recorded twice. @p channel is the 1-16 every event moves to, or 0 for as they are. @p panic
     * ends the notes still held, ahead of the block's own events.
     */
    void write(const juce::MidiBuffer& midi, int channel, bool panic,
               const BlockInfo& block) noexcept;

    /// Audio thread: the events in the @p numSamples from @p start on, offset to it, into @p out.
    /// Leaves out what sounded before @p notBefore. @p out has room for kMaxMidiBytesPerPort, and
    /// nothing past that is added.
    void read(SamplePosition start, int numSamples, juce::MidiBuffer& out,
              std::int64_t notBefore = std::numeric_limits<std::int64_t>::min()) const;

  private:
    /// Atomics so a slot written again ahead of the reader is not a data race.
    struct Slot {
        std::atomic<std::int64_t> sample{0};
        /// The three bytes, low first, then how many there are and whether they moved down_.
        std::atomic<std::uint32_t> message{0};
    };

    Slot& slotAt(std::int64_t index) noexcept;
    const Slot& slotAt(std::int64_t index) const noexcept;
    void push(std::int64_t sample, const std::uint8_t* bytes, int numBytes) noexcept;
    /// Take back everything from @p sample on, and what it did to the notes down.
    void rewind(std::int64_t sample) noexcept;
    void endHeldNotes(std::int64_t sample) noexcept;

    std::array<Slot, static_cast<std::size_t>(kCapacity)> slots_{};
    /// One past the latest event, released after it.
    std::atomic<std::int64_t> end_{0};
    std::atomic<int> holders_{0};

    /// The writer's alone: its end before release, and the notes down, by channel and pitch.
    std::int64_t writing_ = 0;
    std::bitset<std::size_t{16} * 128> down_;
};

}  // namespace magda::engine
