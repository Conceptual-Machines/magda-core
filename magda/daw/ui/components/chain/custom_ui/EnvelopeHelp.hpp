// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

/**
 * @file EnvelopeHelp.hpp
 * @brief Help text for ADSR envelopes: the stages' value boxes and the graphs' handles.
 */

namespace magda::daw::ui::envelope_help {

/// Help for stage 0-3 (attack, decay, sustain, release) of @p envelope, such as "amp envelope".
inline juce::String stage(int index, const juce::String& envelope) {
    switch (index) {
        case 0:
            return "Attack: the time the " + envelope +
                   " takes to reach its peak after a note starts";
        case 1:
            return "Decay: the time the " + envelope +
                   " takes to fall from its peak to the sustain level";
        case 2:
            return "Sustain: the level of the " + envelope +
                   " while a note is held, after the decay";
        default:
            return "Release: the time the " + envelope + " takes to fall to zero after a note ends";
    }
}

inline constexpr const char* kAttackHandle = "Attack: drag left or right to set the time";
inline constexpr const char* kDecayHandle =
    "Decay and sustain: drag left or right for the decay time, up or down for the sustain level";
inline constexpr const char* kReleaseHandle = "Release: drag left or right to set the time";
inline constexpr const char* kGraph = "Envelope: drag a point to change the shape";

}  // namespace magda::daw::ui::envelope_help
