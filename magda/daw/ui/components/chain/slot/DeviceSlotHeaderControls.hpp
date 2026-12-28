// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

#include "core/DeviceInfo.hpp"
#include "slot/DeviceSlotTraits.hpp"

namespace magda::daw::ui {

struct DeviceSlotHeaderControls {
    juce::Component* gainLabel = nullptr;
    juce::Component* macroButton = nullptr;
    juce::Component* modButton = nullptr;
    juce::Component* aiButton = nullptr;
    juce::Component* learnButton = nullptr;
    juce::Component* sidechainButton = nullptr;
    juce::Component* multiOutButton = nullptr;
    juce::Component* uiButton = nullptr;
    juce::Component* expandButton = nullptr;  // lends the faceplate to the arrangement
    juce::Component* deltaButton = nullptr;
    juce::Component* powerButton = nullptr;
    juce::Component* presetButton = nullptr;
    juce::Component* exportClipButton = nullptr;
    juce::Component* randomButton = nullptr;      // step-sequencer pattern randomize
    juce::Component* stepRecordButton = nullptr;  // step-sequencer step record toggle
    juce::Component* midiThruButton = nullptr;    // MIDI source/thru toggle
};

struct DeviceSlotCollapsedControls {
    juce::Component* levelMeter = nullptr;
    juce::Component* midiNoteStrip = nullptr;
    DeviceSlotHeaderControls headerControls;
};

struct DeviceSlotHeaderMetrics {
    int buttonWidth = 24;
    int buttonHeight = 20;
    int gap = 4;
    int separatorMargin = 6;
    int separatorHeight = 14;
};

/// Where the expanded header's separators landed; empty when not drawn. @c routing sits
/// between the modulation and routing buttons on the left, @c preset between the preset
/// control and the name.
struct DeviceSlotHeaderSeparators {
    juce::Rectangle<int> left, routing, preset;
};

/// Delta keeps its visibility here but is placed by the slot's side strip, not the
/// expanded header; so are the buttons sidebarHeaderButtons() lists, by its sidebar (#3827).
DeviceSlotHeaderSeparators layoutExpandedDeviceSlotHeader(juce::Rectangle<int>& headerArea,
                                                          const DeviceSlotTraits& traits,
                                                          const magda::DeviceInfo& device,
                                                          bool isInternalDevice,
                                                          DeviceSlotHeaderControls controls,
                                                          const DeviceSlotHeaderMetrics& metrics);

/** @brief The buttons at the top of the sidebar, in order: macros and modulators, and on a hosted
 *  plug-in every other left-hand button too. */
std::vector<juce::Component*> sidebarHeaderButtons(const DeviceSlotTraits& traits,
                                                   const magda::DeviceInfo& device,
                                                   bool isInternalDevice,
                                                   DeviceSlotHeaderControls controls);

/** @brief Place the preset control just before the name, at most @p maxWidth wide, and return the
 *  separator after it (#3234). */
juce::Rectangle<int> layoutDeviceSlotHeaderPreset(juce::Rectangle<int>& headerArea,
                                                  juce::Component& preset, int preferredWidth,
                                                  int maxWidth,
                                                  const DeviceSlotHeaderMetrics& metrics);

void layoutCollapsedDeviceSlotControls(juce::Rectangle<int>& area,
                                       juce::Rectangle<int> collapsedMeterArea,
                                       const DeviceSlotTraits& traits,
                                       const magda::DeviceInfo& device, bool isInternalDevice,
                                       DeviceSlotCollapsedControls controls, int maxButtonSize);

void applyMidiOnlyDeviceHeaderVisibility(const DeviceSlotTraits& traits,
                                         const magda::DeviceInfo& device,
                                         juce::Component* modButton, juce::Component* macroButton);

}  // namespace magda::daw::ui
