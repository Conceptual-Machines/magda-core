// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>

#include "compiled/CompiledPluginPresentation.hpp"
#include "custom_ui/PianoKeyboardPanel.hpp"

namespace magda::daw::ui {

namespace {

// Host slots, in voiceSlotInfos() order with Gain after them.
enum Slot {
    Sustain,
    Hammer,
    Brightness,
    Dynamics,
    KeyNoise,
    Unison,
    Stiffness,
    Stretch,
    Decay,
    Damper,
    Duplex,
    Soundboard,
    Width,
    Octave,
    Sympathetic,
    Gain,
    NumSlots
};

// A tab per part of the piano, from the hammer to the output.
constexpr int kKnobSlots[] = {
    Hammer,     Brightness,  Dynamics,  //
    Unison,     Stiffness,   Stretch,   //
    Decay,      Damper,      Sustain,   //
    Soundboard, Sympathetic, Duplex,    //
    KeyNoise,   Width,       Gain,
};
constexpr const char* kKnobPages[] = {"Strike", "Strings", "Ring", "Body", "Out"};
constexpr int kFaceplateSlots[] = {Octave};

}  // namespace

const CompiledPresentationSpec& getMagdaPianofortePresentation() {
    static const CompiledPresentationSpec kSpec{
        .pluginId = "magda_pianoforte",
        .layoutCellCount = NumSlots,
        .layoutCellsPerRow = 3,
        .createPanel = [](juce::String) -> std::unique_ptr<CompiledDevicePanel> {
            return std::make_unique<PianoKeyboardPanel>(PianoKeyboardPanel::Strings::Shown);
        },
        .knobSlots = kKnobSlots,
        .knobColumns = 3,
        .knobPageNames = kKnobPages,
        .faceplateWidth = 460,
        .faceplateSlots = kFaceplateSlots,
        .captionsFaceplateSlots = true,
    };
    return kSpec;
}

}  // namespace magda::daw::ui
