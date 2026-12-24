// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "slot/DeviceSlotMidiActivity.hpp"

#include "slot/DeviceCustomUIManager.hpp"
#include "slot/DeviceSlotTraits.hpp"
#include "ui/components/mixer/MidiNoteStrip.hpp"

namespace magda::daw::ui {

void refreshDeviceSlotMidiActivity(const DeviceSlotTraits& traits,
                                   const DeviceCustomUIManager& customUI,
                                   magda::MidiNoteStrip& midiNoteStrip, int& lastSingleNote,
                                   std::array<int, 32>& lastChordNotes, int& lastChordCount,
                                   std::bitset<128>& lastSentNotes) {
    if (traits.isArpeggiator) {
        customUI.refreshArpeggiatorMidiActivity(midiNoteStrip, lastSingleNote);
    } else if (traits.isStrum) {
        customUI.refreshStrumMidiActivity(midiNoteStrip, lastSingleNote);
    } else if (traits.isStepSequencer) {
        customUI.refreshStepSequencerMidiActivity(midiNoteStrip, lastSingleNote);
    } else if (traits.isPolyStepSequencer) {
        customUI.refreshPolyStepSequencerMidiActivity(midiNoteStrip, lastSingleNote);
    } else if (traits.isChordEngine) {
        customUI.refreshChordEngineMidiActivity(midiNoteStrip, lastChordNotes, lastChordCount);
    } else if (traits.showsSentNotes) {
        customUI.refreshSentNotes(midiNoteStrip, lastSentNotes);
    }
}

}  // namespace magda::daw::ui
