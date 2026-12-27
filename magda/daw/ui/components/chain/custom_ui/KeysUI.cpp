// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>

#include "compiled/CompiledPluginPresentation.hpp"
#include "custom_ui/PianoKeyboardPanel.hpp"
#include "devices/keys/KeysModel.hpp"

namespace magda::daw::ui {

namespace {

using namespace devices::keys;

bool enabled(const DeviceInfo& device, int slot) {
    if (slot != Voicing)
        return true;
    for (const auto& p : device.parameters)
        if (p.paramIndex == Model)
            return p.currentValue < 0.5f;
    return true;
}

// A tab per part of the instrument: the strike, the pickup, the ring, then tuning and level.
constexpr int kKnobSlots[] = {
    Hammer, Bell,     Velocity,   //
    Bark,   Voicing,  Variation,  //
    Decay,  Release,  -1,         //
    Tune,   OutputDb, -1,
};
constexpr const char* kKnobPages[] = {"Strike", "Pickup", "Ring", "Tune"};
constexpr int kFaceplateSlots[] = {Model};

}  // namespace

const CompiledPresentationSpec& getKeysPresentation() {
    static const CompiledPresentationSpec kSpec{
        .pluginId = kPluginId,
        .layoutCellCount = NumParams,
        .layoutCellsPerRow = 3,
        .createPanel = [](juce::String) -> std::unique_ptr<CompiledDevicePanel> {
            return std::make_unique<PianoKeyboardPanel>(PianoKeyboardPanel::Strings::Hidden);
        },
        .isParameterEnabled = enabled,
        .knobSlots = kKnobSlots,
        .knobColumns = 3,
        .knobPageNames = kKnobPages,
        .faceplateWidth = 460,
        .faceplateSlots = kFaceplateSlots,
    };
    return kSpec;
}

}  // namespace magda::daw::ui
