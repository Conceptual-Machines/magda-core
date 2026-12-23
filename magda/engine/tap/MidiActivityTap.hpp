// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <atomic>

#include "tap/MidiTap.hpp"

namespace magda::engine {

/**
 * @brief Whether any MIDI passed a point in a chain since the last take, for its MIDI dot (#3798).
 *
 * One writer (the thread rendering the op) and one reader.
 */
class MidiActivityTap final : public MidiTap {
  public:
    void write(const juce::MidiBuffer& midi, const BlockInfo& /*block*/) override {
        for (const auto event : midi) {
            const auto type = event.numBytes > 0 ? event.data[0] & 0xF0 : 0;
            // A note-off alone is not a signal arriving, and neither is clock.
            const bool noteOff =
                type == 0x80 || (type == 0x90 && event.numBytes > 2 && event.data[2] == 0);
            if (type >= 0x90 && type < 0xF0 && !noteOff) {
                active_.store(true, std::memory_order_relaxed);
                return;
            }
        }
    }

    /// Off the audio thread.
    bool take() {
        return active_.exchange(false, std::memory_order_relaxed);
    }

  private:
    std::atomic<bool> active_{false};
};

}  // namespace magda::engine
