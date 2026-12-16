// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

namespace magda {

/**
 * State-change sink implemented by an audio engine.
 *
 * This lives beside AudioEngine so engine implementations do not depend on
 * headers owned by the UI layer.
 */
class AudioEngineListener {
  public:
    virtual ~AudioEngineListener() = default;

    // Positions are timeline beats.
    virtual void onTransportPlay(double positionBeat) = 0;
    virtual void onTransportStop(double returnBeat) = 0;
    virtual void onTransportPause() = 0;
    virtual void onTransportRecord(double positionBeat) = 0;
    virtual void onTransportStopRecording() = 0;
    virtual void onEditPositionChanged(double positionBeat) = 0;

    virtual void onTempoChanged(double bpm) = 0;
    virtual void onTimeSignatureChanged(int numerator, int denominator) = 0;

    virtual void onLoopRegionChanged(double startBeat, double endBeat, bool enabled) = 0;
    virtual void onLoopEnabledChanged(bool enabled) = 0;

    virtual void onPunchRegionChanged(double startBeat, double endBeat, bool punchInEnabled,
                                      bool punchOutEnabled) {
        juce::ignoreUnused(startBeat, endBeat, punchInEnabled, punchOutEnabled);
    }

    virtual void onPunchEnabledChanged(bool punchInEnabled, bool punchOutEnabled) {
        juce::ignoreUnused(punchInEnabled, punchOutEnabled);
    }

    /** Whether Record may be armed now and bounded by this engine's audio clock. */
    virtual bool hasSampleAccuratePunch() const {
        return false;
    }
};

using TransportStateListener = AudioEngineListener;

}  // namespace magda
