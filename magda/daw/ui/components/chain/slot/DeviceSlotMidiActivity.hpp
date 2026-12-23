// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <bitset>

namespace magda {
class MidiNoteStrip;
}

namespace magda::daw::ui {

class DeviceCustomUIManager;
struct DeviceSlotTraits;

void refreshDeviceSlotMidiActivity(const DeviceSlotTraits& traits,
                                   const DeviceCustomUIManager& customUI,
                                   magda::MidiNoteStrip& midiNoteStrip, int& lastSingleNote,
                                   std::array<int, 32>& lastChordNotes, int& lastChordCount,
                                   std::bitset<128>& lastSentNotes);

}  // namespace magda::daw::ui
