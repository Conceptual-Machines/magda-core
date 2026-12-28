// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include "../compiled/CompiledPluginPresentation.hpp"
#include "core/DeviceInfo.hpp"

namespace magda::daw::ui {

struct DeviceSlotTraits {
    bool isDrumGrid = false;
    bool isChordEngine = false;
    bool isArpeggiator = false;
    bool isStrum = false;
    bool isStepSequencer = false;
    bool isPolyStepSequencer = false;
    bool showsSentNotes = false;     // Key and MIDI Filter: a note meter of what they send
    bool expandsFaceplate = false;   // can lend its faceplate to the arrangement's area
    bool isFaust = false;            // runtime Faust effect
    bool isFaustInstrument = false;  // runtime Faust instrument
    bool isAnalysis = false;  // oscilloscope / spectrum / levels: passthrough, no gain/macros/mods
    bool hasAnalyzerPopout = false;  // scope/spectrum pop into a floating window; levels does not
    bool isAISupported = false;
    bool isSoundDesignSupported = false;
    bool showsAllControls = false;  // the debug device: every control, whatever its type gates
    const CompiledPresentationSpec* compiledPresentation = nullptr;
    int mixSlot = -1;  // the device's own dry/wet, on the side strip instead of the grid
};

DeviceSlotTraits makeDeviceSlotTraits(const juce::String& pluginId);
DeviceSlotTraits makeDeviceSlotTraits(const magda::DeviceInfo& device);

}  // namespace magda::daw::ui
