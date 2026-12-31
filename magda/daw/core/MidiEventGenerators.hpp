// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file MidiEventGenerators.hpp
 * @brief Extensions that add MIDI events to clip playback without storing them as notes (#3640).
 *
 * Message thread only. The engine asks for a clip's events each time it compiles the clips it
 * plays, so playback, loops, locates, freeze and render all hear the same events. The clip's
 * articulations (ClipArticulations.hpp) come first, before any extension's. They are not
 * in the clip: MIDI export writes them through bakeInto(), and anything else that copies a clip's
 * events leaves them out.
 */
#pragma once

#include <juce_events/juce_events.h>

#include <functional>
#include <map>
#include <vector>

#include "core/ClipInfo.hpp"
#include "core/GeneratedMidiEvent.hpp"

namespace magda {

class MidiEventGenerators : public juce::ChangeBroadcaster {
  public:
    /// The same clip must give the same events, or playback and render would disagree.
    using Generator = std::function<std::vector<GeneratedMidiEvent>(const ClipInfo& clip)>;

    static MidiEventGenerators& getInstance();

    /** @brief Adds or replaces the generator registered as @p id. */
    void add(const juce::String& id, Generator generator);
    void remove(const juce::String& id);
    /** @brief A generator's output changed; playback compiles the clips again. */
    void changed();

    /** @brief Every generator's events for a MIDI clip, in generator id order. */
    std::vector<GeneratedMidiEvent> generate(const ClipInfo& clip) const;

    /**
     * @brief Adds the clip's generated events to its own, as playback hears them.
     *
     * At one beat a generated event goes before the clip's own, as playback sends it, so a
     * keyswitch stays ahead of its note and the clip's own controller value is the one left.
     * The model has no channel per event, so each lands on the channel the clip is written on.
     */
    void bakeInto(ClipInfo& clip) const;

  private:
    std::map<juce::String, Generator> generators_;
};

}  // namespace magda
