// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "slot/DeviceSlotHeaderSpec.hpp"

#include "core/PluginCapabilities.hpp"
#include "core/PluginPreferences.hpp"
#include "drum_grid/DeviceSlotDrumGridBridge.hpp"

namespace magda::daw::ui {
namespace {

// The AI Sound Designer icon/panel is exposed per-device: a plugin with a
// registered agent shows it unless the user has hidden it from the plugin
// browser (PluginPreferences, opt-out).
bool aiSoundDesignerEnabledForDevice(const magda::DeviceInfo& device) {
    return magda::PluginPreferences::getInstance().aiSoundDesignerEnabled(
        magda::PluginPreferences::identifierForDevice(device));
}

// Single source of truth for the AI Sound Designer control: shown whenever the
// device has a registered AI agent (sound-design or coder) and the user hasn't
// hidden it per-device. Both the collapsed and expanded headers read this via
// HeaderControlVisibility::ai.
bool aiSoundDesignerControlVisible(const DeviceSlotTraits& traits,
                                   const magda::DeviceInfo& device) {
    return traits.isAISupported && aiSoundDesignerEnabledForDevice(device);
}

bool getExpandedVisibility(HeaderControlId id, const HeaderControlVisibility& visibility) {
    switch (id) {
        case HeaderControlId::Macro:
            return visibility.macro;
        case HeaderControlId::Mod:
            return visibility.mod;
        case HeaderControlId::AI:
            return visibility.ai;
        case HeaderControlId::Random:
            return visibility.random;
        case HeaderControlId::StepRecord:
            return visibility.stepRecord;
        case HeaderControlId::MidiThru:
            return visibility.midiThru;
        case HeaderControlId::Learn:
            return visibility.learn;
        case HeaderControlId::UI:
            return visibility.ui;
        case HeaderControlId::Expand:
            return visibility.expand;
        case HeaderControlId::MultiOut:
            return visibility.multiOut;
        case HeaderControlId::Sidechain:
            return visibility.sidechain;
        case HeaderControlId::ExportClip:
            return visibility.exportClip;
        case HeaderControlId::Delta:
            return visibility.delta;
    }

    return false;
}

bool getCollapsedVisibility(HeaderControlId id, const HeaderControlVisibility& visibility,
                            const DeviceSlotTraits& traits, const magda::DeviceInfo& device,
                            bool isInternalDevice) {
    switch (id) {
        case HeaderControlId::Macro:
            return drum_grid_slot::shouldShowMacroButton(
                traits.isDrumGrid, device.deviceType, traits.isArpeggiator || traits.isStrum,
                traits.isStepSequencer || traits.isPolyStepSequencer);
        case HeaderControlId::Mod:
            return visibility.mod;
        case HeaderControlId::AI:
            return visibility.ai;
        case HeaderControlId::Random:
            return visibility.random;
        case HeaderControlId::StepRecord:
            return visibility.stepRecord;
        case HeaderControlId::MidiThru:
            return visibility.midiThru;
        case HeaderControlId::UI:
            return drum_grid_slot::shouldShowCollapsedUiButton(traits.isDrumGrid,
                                                               isInternalDevice) ||
                   traits.hasAnalyzerPopout || traits.showsAllControls;
        case HeaderControlId::MultiOut:
            return visibility.multiOut;
        case HeaderControlId::ExportClip:
            return visibility.exportClip;
        case HeaderControlId::Delta:
            return visibility.delta;
        case HeaderControlId::Sidechain:
            return visibility.sidechain;
        case HeaderControlId::Expand:
            return false;
        case HeaderControlId::Learn:
            // MIDI Learn stays expanded-only: it drives a mapping session the
            // user has to see the parameter grid for.
            return false;
    }

    return false;
}

}  // namespace

bool isMidiUtilityDeviceSlot(const DeviceSlotTraits& traits) {
    return traits.isChordEngine || traits.isArpeggiator || traits.isStrum ||
           traits.isStepSequencer || traits.isPolyStepSequencer;
}

bool showsMidiNoteStrip(const DeviceSlotTraits& traits) {
    return isMidiUtilityDeviceSlot(traits) || traits.showsSentNotes;
}

HeaderControlVisibility getHeaderControlVisibility(const DeviceSlotTraits& traits,
                                                   const magda::DeviceInfo& device,
                                                   bool isInternalDevice) {
    HeaderControlVisibility visibility;

    visibility.mod = drum_grid_slot::shouldShowModButton(traits.isDrumGrid, device.deviceType);
    visibility.macro = visibility.mod || traits.isArpeggiator || traits.isStrum ||
                       traits.isStepSequencer || traits.isPolyStepSequencer;
    visibility.ai = aiSoundDesignerControlVisible(traits, device);
    visibility.random = traits.isStepSequencer || traits.isPolyStepSequencer;
    visibility.stepRecord = visibility.random;
    // The Drum Grid plays its pads and emits no MIDI of its own.
    visibility.midiThru = supportsMidiSourceToggle(device) && !traits.isDrumGrid;
    // The sequencers carry theirs beside the steps (#3205).
    visibility.expand =
        traits.expandsFaceplate && !traits.isStepSequencer && !traits.isPolyStepSequencer;
    // A device that only sets level and image (the Utility) has no processing to solo.
    const auto* presentation = traits.compiledPresentation;
    visibility.delta = device.deviceType == magda::DeviceType::Effect &&
                       (presentation == nullptr || !presentation->ownsOutputGain);

    if (traits.showsAllControls) {
        for (bool* shown : {&visibility.macro, &visibility.mod, &visibility.ai, &visibility.random,
                            &visibility.stepRecord, &visibility.midiThru, &visibility.learn,
                            &visibility.ui, &visibility.expand, &visibility.multiOut,
                            &visibility.sidechain, &visibility.exportClip, &visibility.delta})
            *shown = true;
        return visibility;
    }

    if (isMidiUtilityDeviceSlot(traits)) {
        visibility.learn = false;
        visibility.sidechain = false;
        visibility.multiOut = false;
        visibility.ui = false;
        visibility.exportClip = true;
        visibility.preset = !traits.isChordEngine;
        return visibility;
    }

    visibility.learn = !isInternalDevice;
    visibility.sidechain = !traits.isDrumGrid && supportsSidechainRoutingMenu(device);
    visibility.multiOut = device.multiOut.isMultiOut;
    visibility.ui = !isInternalDevice || traits.hasAnalyzerPopout;
    visibility.exportClip = false;
    visibility.preset = true;
    return visibility;
}

std::vector<HeaderControlSpec> buildHeaderControlSpecs(const DeviceSlotTraits& traits,
                                                       const magda::DeviceInfo& device,
                                                       bool isInternalDevice,
                                                       HeaderControlComponents controls) {
    const auto visibility = getHeaderControlVisibility(traits, device, isInternalDevice);

    // {id, side, component, expandedOrder, collapsedOrder}. The collapsed strip
    // is a single vertical stack under the delete and power buttons, so its
    // order is independent of the expanded header's left/right split. It runs
    // signal path and routing first (Delta, Sidechain, MultiOut, then UI and
    // ExportClip), then the modulation and sequencer controls.
    std::vector<HeaderControlSpec> specs = {
        {HeaderControlId::Macro, HeaderControlSide::Left, controls.macroButton, 10, 20},
        {HeaderControlId::Mod, HeaderControlSide::Left, controls.modButton, 20, 30},
        {HeaderControlId::AI, HeaderControlSide::Left, controls.aiButton, 30, 40},
        {HeaderControlId::Random, HeaderControlSide::Left, controls.randomButton, 40, 50},
        {HeaderControlId::StepRecord, HeaderControlSide::Left, controls.stepRecordButton, 50, 60},
        {HeaderControlId::MidiThru, HeaderControlSide::Left, controls.midiThruButton, 60, 70},
        {HeaderControlId::Sidechain, HeaderControlSide::Left, controls.sidechainButton, 62, 7},
        {HeaderControlId::MultiOut, HeaderControlSide::Left, controls.multiOutButton, 64, 8},
        {HeaderControlId::Learn, HeaderControlSide::Right, controls.learnButton, 80, 0},
        {HeaderControlId::UI, HeaderControlSide::Right, controls.uiButton, 90, 10},
        {HeaderControlId::Expand, HeaderControlSide::Right, controls.expandButton, 95, 13},

        {HeaderControlId::ExportClip, HeaderControlSide::Right, controls.exportClipButton, 120, 12},
        {HeaderControlId::Delta, HeaderControlSide::Right, controls.deltaButton, 130, 5},
    };

    for (auto& spec : specs) {
        spec.expandedVisible = getExpandedVisibility(spec.id, visibility);
        spec.collapsedVisible =
            getCollapsedVisibility(spec.id, visibility, traits, device, isInternalDevice);
    }

    return specs;
}

}  // namespace magda::daw::ui
