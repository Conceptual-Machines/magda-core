// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>

#include "../../themes/ActiveTheme.hpp"
#include "core/ClipInfo.hpp"

namespace magda {

static constexpr int PHASE_HIT_TOLERANCE = 8;

/// The content beat a looped MIDI clip's start reads, where its phase marker sits.
inline double phaseMarkerBeat(const ClipInfo& clip) {
    return contentBeatAt(clip.midiFold(0.0), 0.0);
}

/// Whether the clip's start reads anywhere but its loop start.
inline bool hasLoopPhase(const ClipInfo& clip) {
    return phaseMarkerBeat(clip) != clip.midiFold().loopStartBeats;
}

/** Paint the loop phase marker (yellow vertical line) on a MIDI grid.
 *  Returns true if something was drawn. */
inline bool paintPhaseMarker(juce::Graphics& g, const ClipInfo* clip, int phaseX, int height,
                             bool nearPhaseMarker, bool forceVisible = false) {
    if (!clip || !clip->loopEnabled) {
        return false;
    }

    if (forceVisible || hasLoopPhase(*clip)) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::OFFSET_MARKER));
        g.fillRect(phaseX - 1, 0, 2, height);
        return true;
    }

    if (nearPhaseMarker) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::OFFSET_MARKER).withAlpha(0.4f));
        g.fillRect(phaseX - 1, 0, 2, height);
        return true;
    }

    return false;
}

/** Check if the mouse is near the phase marker position (when phase is at 0).
 *  Returns true if within tolerance. */
inline bool isNearPhaseMarker(int mouseX, int phaseX, const ClipInfo* clip) {
    if (!clip || !clip->loopEnabled || hasLoopPhase(*clip)) {
        return false;
    }
    return std::abs(mouseX - phaseX) <= PHASE_HIT_TOLERANCE;
}

}  // namespace magda
