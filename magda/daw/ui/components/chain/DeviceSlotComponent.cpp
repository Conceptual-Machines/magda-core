// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DeviceSlotComponent.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <utility>

#include "ai/AIPanelComponent.hpp"
#include "audio/DeviceMeters.hpp"
#include "audio/DeviceParameterList.hpp"
#include "audio/io/AudioIOControl.hpp"
#include "audio/plugins/InternalPluginRegistry.hpp"
#include "audio/plugins/MagdaSamplerPlugin.hpp"
#include "audio/plugins/PolyStepSequencerPlugin.hpp"
#include "core/MacroInfo.hpp"
#include "core/ModInfo.hpp"
#include "core/ParameterUtils.hpp"
#include "core/PluginCapabilities.hpp"
#include "core/PluginParameterConfigStore.hpp"
#include "core/PluginPresetScanner.hpp"
#include "core/PresetDrops.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackAvailability.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "custom_ui/AnalyzerWindow.hpp"
#include "custom_ui/FaustCustomUIRegistry.hpp"
#include "custom_ui/FaustMeterPanel.hpp"
#include "custom_ui/FaustUI.hpp"
#include "custom_ui/PolyStepSequencerUI.hpp"
#include "custom_ui/SamplerUI.hpp"
#include "custom_ui/StepSequencerUI.hpp"
#include "drum_grid/DeviceSlotDrumGridBridge.hpp"
#include "drum_grid/DrumGridUI.hpp"
#include "engine/AudioEngine.hpp"
#include "layout/DeviceShellPainter.hpp"
#include "layout/DeviceSlotHeaderLayout.hpp"
#include "layout/FaceplateBelowGeometry.hpp"
#include "layout/NodeHeaderStyles.hpp"
#include "layout/StandardDeviceLayout.hpp"
#include "layout/VoiceModeParam.hpp"
#include "modulation/DeviceLinkCallbacks.hpp"
#include "modulation/MacroPanelComponent.hpp"
#include "modulation/ModsPanelComponent.hpp"
#include "modulation/ModulatorTriggerSourceMenu.hpp"
#include "params/ParamHostComponent.hpp"
#include "params/ParamSlotComponent.hpp"
#include "params/ParamWidgetSetup.hpp"
#include "slot/DevicePresetMenu.hpp"
#include "slot/DeviceSlotAnalyzerContextActions.hpp"
#include "slot/DeviceSlotAutomationControls.hpp"
#include "slot/DeviceSlotContentLayout.hpp"
#include "slot/DeviceSlotContentPainter.hpp"
#include "slot/DeviceSlotGainMeterControls.hpp"
#include "slot/DeviceSlotHeaderControls.hpp"
#include "slot/DeviceSlotHeaderSpec.hpp"
#include "slot/DeviceSlotInlineUiFactory.hpp"
#include "slot/DeviceSlotMidiActivity.hpp"
#include "slot/DeviceSlotModMacroCommands.hpp"
#include "slot/DeviceSlotModulationContext.hpp"
#include "slot/DeviceSlotMultiOutControls.hpp"
#include "slot/DeviceSlotParamLayoutFactory.hpp"
#include "slot/DeviceSlotParameterPaging.hpp"
#include "slot/DeviceSlotSelectionHandling.hpp"
#include "slot/DeviceSlotSidechainControls.hpp"
#include "slot/DeviceSlotTraits.hpp"
#include "slot/SequencerDeviceControls.hpp"
#include "ui/components/common/InternalFileDrag.hpp"
#include "ui/components/mixer/LevelMeterScale.hpp"
#include "ui/state/ExpandedFaceplate.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/themes/SmallButtonLookAndFeel.hpp"

namespace magda::daw::ui {

namespace {

using node_header::applyHeaderIconStyle;
using node_header::GainSliderWithMeterTooltip;

}  // namespace

template <typename LinkTarget>
void DeviceSlotComponent::wireSharedModMacroLinkCallbacks(LinkTarget& target,
                                                          bool expandMacroPanelOnDirectLink) {
    juce::Component::SafePointer<DeviceSlotComponent> safeThis(this);

    DeviceLinkCallbackContext context;
    context.getNodePath = [safeThis]() {
        const auto& self = safeThis;
        return self ? self->nodePath_ : magda::ChainNodePath{};
    };
    context.onMacroTargetChanged = [safeThis](int macroIndex, magda::ControlTarget target) {
        if (const auto& self = safeThis)
            self->onMacroTargetChangedInternal(macroIndex, std::move(target));
    };
    context.updateParamModulation = [safeThis]() {
        if (const auto& self = safeThis)
            self->updateParamModulation();
    };
    context.updateModsPanel = [safeThis]() {
        if (const auto& self = safeThis)
            self->updateModsPanel();
    };
    context.updateMacroPanel = [safeThis]() {
        if (const auto& self = safeThis)
            self->updateMacroPanel();
    };
    context.expandModPanelForDirectLink = [safeThis]() {
        const auto& self = safeThis;
        if (!self || self->modPanelVisible_)
            return;

        self->modButton_->setToggleState(true, juce::dontSendNotification);
        self->modButton_->setActive(true);
        self->setModPanelVisible(true);
    };
    context.expandMacroPanelForDirectLink = [safeThis]() {
        const auto& self = safeThis;
        if (!self || self->paramPanelVisible_)
            return;

        self->macroButton_->setToggleState(true, juce::dontSendNotification);
        self->macroButton_->setActive(true);
        self->setParamPanelVisible(true);
    };
    context.selectModForDirectLink = [safeThis](const magda::ChainNodePath& nodePath,
                                                int modIndex) {
        if (safeThis)
            magda::SelectionManager::getInstance().selectMod(nodePath, modIndex);
    };
    context.expandMacroPanelOnDirectLink = expandMacroPanelOnDirectLink;

    wireDeviceModMacroLinkCallbacks(target, std::move(context));
}

void DeviceSlotComponent::setupGainMeterControls() {
    setupDeviceSlotGainMeterControls(*this, gainLabel_, levelMeter_, gainSlider_, mixKnob_, device_,
                                     [this]() { return nodePath_; });
    if (nativeMixSlot() < 0)
        return;
    // A native effect's own mix slot, across its range, in place of the wrapper crossfade.
    mixKnob_->setTooltip("Dry / Wet Mix");
    mixKnob_->onValueChange = [this]() {
        const int slot = nativeMixSlot();
        const auto* param = device_.findParameterByIndex(slot);
        if (param == nullptr)
            return;
        const double position = juce::jlimit(0.0, 1.0, mixKnob_->getValue());
        applyDeviceSlotParameterValue(
            device_, nodePath_, *paramGrid_, compiledPanel_.get(), traits_,
            {.reloadParameterSlots = [this]() { updateParameterSlots(); },
             .updateParamModulation = [this]() { updateParamModulation(); }},
            slot, param->minValue + position * (param->maxValue - param->minValue));
    };
}

int DeviceSlotComponent::nativeMixSlot() const {
    return traits_.mixSlot >= 0 && device_.findParameterByIndex(traits_.mixSlot) ? traits_.mixSlot
                                                                                 : -1;
}

double DeviceSlotComponent::nativeMixPosition() const {
    const auto* param = device_.findParameterByIndex(nativeMixSlot());
    if (param == nullptr || param->maxValue <= param->minValue)
        return 1.0;
    return juce::jlimit(0.0, 1.0,
                        static_cast<double>((param->currentValue - param->minValue) /
                                            (param->maxValue - param->minValue)));
}

void DeviceSlotComponent::syncGainControlsFromDevice() {
    syncDeviceSlotGainControlsFromDevice(gainLabel_, gainSlider_.get(), device_);
}

DeviceSlotModMacroCommandCallbacks DeviceSlotComponent::modMacroCommandCallbacks() {
    return {.updateParamModulation = [this]() { updateParamModulation(); },
            .updateModsPanel = [this]() { updateModsPanel(); },
            .updateMacroPanel = [this]() { updateMacroPanel(); },
            .refreshPanels = [this]() { refreshPanels(); }};
}

void DeviceSlotComponent::refreshMixKnobFromDevice(bool relayoutOnVisibilityChange) {
    if (mixKnob_ != nullptr && nativeMixSlot() >= 0) {
        const bool wasVisible = mixKnob_->isVisible();
        mixKnob_->setVisible(true);
        mixKnob_->setValue(nativeMixPosition(), juce::dontSendNotification);
        if (relayoutOnVisibilityChange && !wasVisible)
            resized();
        return;
    }
    refreshDeviceSlotMixKnobFromDevice(mixKnob_.get(), device_, relayoutOnVisibilityChange,
                                       [this]() { resized(); });
}

namespace {

/// The slot's own copy, marked when this build does not have the device (#3101).
magda::DeviceInfo shownDevice(const magda::DeviceInfo& device) {
    auto shown = device;
    if (magda::isUnregisteredDevice(device))
        shown.loadState = magda::DeviceLoadState::Unavailable;
    return shown;
}

juce::Component* findDescendant(juce::Component& root, const juce::String& id) {
    if (id.isEmpty())
        return nullptr;
    for (auto* child : root.getChildren()) {
        if (child->getComponentID() == id)
            return child;
        if (auto* found = findDescendant(*child, id))
            return found;
    }
    return nullptr;
}

}  // namespace

DeviceSlotComponent::DeviceSlotComponent(const magda::DeviceInfo& device)
    : device_(shownDevice(device)) {
    // Register as TrackManager listener for parameter updates from plugin
    magda::TrackManager::getInstance().addListener(this);

    // Register for automation value updates so param slot knobs follow curve
    // edits and playback without polling.
    magda::AutomationManager::getInstance().addListener(this);

    // Register for gain-staging state so the slot can draw its staging overlay.
    magda::GainStagingManager::getInstance().addListener(this);

    // Register for AI Sound Designer exposure toggles from the plugin browser.
    magda::PluginPreferences::getInstance().addListener(this);

    // Note: BindingRegistry / ControllerRegistry listening is done by
    // NodeComponent (the base class) — it owns the controller-indicator
    // dots and the refresh logic.

    refreshDeviceTraits(device);

    applyTitle();
    setBypassed(device.bypassed);

    // Restore panel visibility from device state
    modPanelVisible_ = device.modPanelOpen;
    paramPanelVisible_ = device.paramPanelOpen;
    aiPanelVisible_ = device.aiPanelOpen;

    // Hide built-in bypass button - we'll add our own in the header
    setBypassButtonVisible(false);

    // Add level meter and MIDI note strip (only one visible at a time)
    addAndMakeVisible(levelMeter_);
    addAndMakeVisible(midiNoteStrip_);

    // Set up NodeComponent callbacks
    onModPanelToggled = [this](bool visible) {
        if (auto* dev = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
            dev->modPanelOpen = visible;
        }
        if (onDeviceLayoutChanged) {
            onDeviceLayoutChanged();
        }
    };

    onParamPanelToggled = [this](bool visible) {
        if (auto* dev = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
            dev->paramPanelOpen = visible;
        }
        if (onDeviceLayoutChanged) {
            onDeviceLayoutChanged();
        }
    };

    onCollapsedChanged = [this](bool collapsed) {
        if (auto* dev = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
            dev->expanded = !collapsed;
        }
    };

    onLayoutChanged = [this]() {
        if (onDeviceLayoutChanged) {
            onDeviceLayoutChanged();
        }
    };

    // Mod button (toggle mod panel) - bare sine icon
    modButton_ = std::make_unique<magda::SvgButton>("Mod", BinaryData::iconmodsboldm_svg,
                                                    BinaryData::iconmodsboldm_svgSize);
    applyHeaderIconStyle(*modButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
    modButton_->setToggleState(modPanelVisible_, juce::dontSendNotification);
    modButton_->setActive(modPanelVisible_);
    modButton_->onClick = [this]() {
        if (!exposesDeviceModulation())
            return;
        modButton_->setActive(modButton_->getToggleState());
        setModPanelVisible(modButton_->getToggleState());
    };
    addAndMakeVisible(*modButton_);

    // Macro button (toggle macro panel) - knob icon
    macroButton_ =
        std::make_unique<magda::SvgButton>("Macro", BinaryData::knob_svg, BinaryData::knob_svgSize);
    applyHeaderIconStyle(*macroButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION));
    macroButton_->setToggleState(paramPanelVisible_, juce::dontSendNotification);
    macroButton_->setActive(paramPanelVisible_);
    macroButton_->onClick = [this]() {
        if (!exposesDeviceModulation())
            return;
        macroButton_->setActive(macroButton_->getToggleState());
        setParamPanelVisible(macroButton_->getToggleState());
    };
    addAndMakeVisible(*macroButton_);

    // AI button (toggle AI sound-design panel). Visibility is gated on
    // whether the device's pluginId has a registered SoundDesignAgent —
    // updated in the resizedHeaderExtra path so it tracks device changes.
    aiButton_ = std::make_unique<magda::SvgButton>("AI", BinaryData::aisounddesigner_svg,
                                                   BinaryData::aisounddesigner_svgSize);
    applyHeaderIconStyle(*aiButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    aiButton_->setToggleState(aiPanelVisible_, juce::dontSendNotification);
    aiButton_->setActive(aiPanelVisible_);
    aiButton_->onClick = [this]() {
        aiButton_->setActive(aiButton_->getToggleState());
        setAIPanelVisible(aiButton_->getToggleState());
    };
    addAndMakeVisible(*aiButton_);

    // Initialize mods/macros panels from base class. The AI panel is also
    // created here; setNodePath() binds it to the device path once it's
    // resolved (the path isn't valid yet at construction time).
    initializeModsMacrosPanels();

    onAIPanelToggled = [this](bool visible) {
        if (auto* dev = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
            dev->aiPanelOpen = visible;
        if (onDeviceLayoutChanged)
            onDeviceLayoutChanged();
    };

    setupGainMeterControls();

    const auto headerButton = DeviceSlotComponent::getHeaderButtonSize();
    presetSelector_ = std::make_unique<PresetSelector>(headerButton.y, headerButton.x);
    presetSelector_->onOpenMenu = [this]() { showPresetMenu(); };
    // A plug-in's narrow header has no room for the arrows (#3827).
    if (isInternalDevice())
        presetSelector_->onStep = [this](int step) {
            magda::daw::ui::stepDevicePreset(device_, nodePath_, true, step, presetMenuCallbacks());
        };
    presetSelector_->onSave = [this]() { showSavePresetDialog(); };
    presetSelector_->setPresetName(device_.presetName);
    addAndMakeVisible(*presetSelector_);

    // Sidechain button (only visible when plugin supports sidechain)
    scButton_ = std::make_unique<magda::SvgButton>("Sidechain", BinaryData::sidechain_svg,
                                                   BinaryData::sidechain_svgSize);
    scButton_->setTooltip("Sidechain source");
    scButton_->setIconPadding(3.5f);  // glyph slightly larger than the 4px default
    // When a sidechain is active, fill the button background orange (white glyph),
    // matching the old SC button.
    scButton_->setActiveBackgroundColor(
        ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION).darker(0.3f));
    scButton_->setActiveColor(juce::Colours::white);
    scButton_->onClick = [this]() { showSidechainMenu(); };
    scButton_->setVisible(!traits_.isDrumGrid && supportsSidechainRoutingMenu(device_));
    addAndMakeVisible(*scButton_);
    updateScButtonState();

    // Multi-output routing button (only visible for multi-out plugins)
    multiOutButton_ = std::make_unique<magda::SvgButton>("MultiOut", BinaryData::multiout_svg,
                                                         BinaryData::multiout_svgSize);
    applyHeaderIconStyle(*multiOutButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY),
                         /*toggling*/ false);
    multiOutButton_->onClick = [this]() { showMultiOutMenu(); };
    multiOutButton_->setVisible(device_.multiOut.isMultiOut);
    addAndMakeVisible(*multiOutButton_);

    // UI button (toggle plugin window) - open in new icon
    uiButton_ = std::make_unique<magda::SvgButton>("UI", BinaryData::open_in_new_svg,
                                                   BinaryData::open_in_new_svgSize);
    applyHeaderIconStyle(*uiButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
    uiButton_->onClick = [this]() {
        // Analysis devices have no native editor; pop their UI into a floating window.
        if (audio::isInternalAnalysisPlugin(device_.pluginId)) {
            toggleAnalyzerWindow();
            return;
        }
        // Asked of whichever engine is rendering: the window opens onto the
        // instance that makes the sound (#2580).
        auto* audioEngine = magda::TrackManager::getInstance().getAudioEngine();
        if (audioEngine == nullptr)
            return;

        const bool isOpen = audioEngine->toggleDeviceEditor(nodePath_);
        uiButton_->setToggleState(isOpen, juce::dontSendNotification);
        uiButton_->setActive(isOpen);
        learnButton_->setEnabled(isOpen);
        if (!isOpen && learnButton_->getToggleState()) {
            learnButton_->setToggleState(false, juce::dontSendNotification);
            learnButton_->setActive(false);
            paramGrid_->setLearnMode(false);
        }
    };
    addAndMakeVisible(*uiButton_);

    // Learn button (parameter pick mode)
    learnButton_ = std::make_unique<magda::SvgButton>("Locate", BinaryData::locate_svg,
                                                      BinaryData::locate_svgSize);
    learnButton_->setTooltip(
        "Locate: move a control in the plug-in window to find its parameter, or add it as a knob");
    applyHeaderIconStyle(*learnButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION));
    learnButton_->setEnabled(false);
    learnButton_->onClick = [this]() {
        bool active = learnButton_->getToggleState();
        learnButton_->setActive(active);
        paramGrid_->setLearnMode(active);
        // Fresh learn session — clear any stale lock/baselines so the first
        // touched param wins cleanly.
        learnHighlight_.reset();
    };
    addAndMakeVisible(*learnButton_);

    // Bypass/On button (power icon)
    onButton_ = std::make_unique<magda::SvgButton>("Power", BinaryData::power_svg,
                                                   BinaryData::power_svgSize);
    onButton_->setClickingTogglesState(true);
    onButton_->setToggleState(!device.bypassed, juce::dontSendNotification);
    onButton_->setActive(!device.bypassed);
    onButton_->onClick = [this]() {
        bool active = onButton_->getToggleState();
        onButton_->setActive(active);
        setBypassed(!active);
        if (!active) {
            device_.deltaSolo = false;
            deltaButton_->setToggleState(false, juce::dontSendNotification);
        }
        magda::TrackManager::getInstance().setDeviceInChainBypassedByPath(nodePath_, !active);
        if (onDeviceBypassChanged) {
            onDeviceBypassChanged(!active);
        }
    };
    addAndMakeVisible(*onButton_);

    deltaButton_ = std::make_unique<juce::TextButton>(juce::String::fromUTF8("\xce\x94"));
    deltaButton_->setClickingTogglesState(true);
    deltaButton_->setToggleState(device.deltaSolo, juce::dontSendNotification);
    deltaButton_->setTooltip("Delta Solo: processed signal minus dry input");
    deltaButton_->setLookAndFeel(&node_header::getDeltaSoloButtonLookAndFeel());
    device_shell::styleDeltaButton(*deltaButton_);
    deltaButton_->onClick = [this]() {
        const bool enabled = deltaButton_->getToggleState();
        device_.deltaSolo = enabled;
        if (enabled) {
            device_.bypassed = false;
            setBypassed(false);
            onButton_->setToggleState(true, juce::dontSendNotification);
            onButton_->setActive(true);
        }
        magda::TrackManager::getInstance().setDeviceDeltaSoloByPath(nodePath_, enabled);
    };
    addAndMakeVisible(*deltaButton_);

    // Export as MIDI clip button
    if (traits_.isStepSequencer || traits_.isPolyStepSequencer || traits_.showsAllControls) {
        exportClipButton_ = std::make_unique<magda::SvgButton>("ExportClip", BinaryData::copy_svg,
                                                               BinaryData::copy_svgSize);
        applyHeaderIconStyle(*exportClipButton_,
                             ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE),
                             /*toggling*/ false);
        exportClipButton_->setTooltip("Click to copy pattern, drag to timeline");
        exportClipButton_->addMouseListener(this, false);
        exportClipButton_->onClick = [this]() {
            customUI_.copySequencerPatternToClipboard(traits_.isPolyStepSequencer);
        };
        addAndMakeVisible(*exportClipButton_);
    }

    // Randomize-pattern button in the header (next to the AI button). Lives at
    // the slot level so it sits in the header chrome rather than the step
    // sequencer's body. Shared by the mono and poly step sequencers.
    if (traits_.isStepSequencer || traits_.isPolyStepSequencer || traits_.showsAllControls) {
        randomButton_ = std::make_unique<magda::SvgButton>("Random", BinaryData::random_svg,
                                                           BinaryData::random_svgSize);
        applyHeaderIconStyle(*randomButton_, ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY),
                             /*toggling*/ false);
        randomButton_->setTooltip("Randomize pattern");
        randomButton_->onClick = [this]() { randomizeSequencerPattern(traits_, customUI_); };
        addAndMakeVisible(*randomButton_);

        // Step-record toggle (moved out of the sequencer body into the header).
        stepRecordButton_ = std::make_unique<magda::SvgButton>(
            "StepRecord", BinaryData::record_circle_svg, BinaryData::record_circle_svgSize);
        stepRecordButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
        stepRecordButton_->setNormalColor(ActiveTheme::getColour(ActiveTheme::STEP_RECORD));
        stepRecordButton_->setTooltip("Step record: play notes to fill steps");
        stepRecordButton_->setToggleable(true);
        stepRecordButton_->onClick = [this]() {
            if (auto enabled = toggleSequencerStepRecording(traits_, customUI_))
                stepRecordButton_->setActive(*enabled);
        };
        addAndMakeVisible(*stepRecordButton_);
    }

    // "MIDI in thru" toggle for devices that can both receive and output MIDI.
    // The plugin's own MIDI output always flows downstream; this controls
    // whether the raw input is merged through as well. Always built: a hosted
    // plug-in reports its MIDI output only once its instance loads, so the
    // header layout decides visibility each pass.
    {
        midiThruButton_ = std::make_unique<magda::SvgButton>("MidiThru", BinaryData::midi_thru_svg,
                                                             BinaryData::midi_thru_svgSize);
        midiThruButton_->setOriginalColor(juce::Colour(0xFFB3B3B3));
        midiThruButton_->setNormalColor(juce::Colour(0xFFB3B3B3));
        midiThruButton_->setActiveColor(ActiveTheme::getColour(ActiveTheme::ACCENT_POSITIVE));
        midiThruButton_->setTooltip("MIDI thru: merge raw input with this device's MIDI output");
        midiThruButton_->setToggleable(true);
        midiThruButton_->setActive(device.midiInThru);
        midiThruButton_->onClick = [this]() {
            const bool enabled = !midiThruButton_->isActive();
            device_.midiInThru = enabled;
            midiThruButton_->setActive(enabled);
            magda::TrackManager::getInstance().setDeviceInChainMidiInThruByPath(nodePath_, enabled);
        };
        addChildComponent(*midiThruButton_);
    }

    paramsToggle_ = std::make_unique<magda::SvgButton>("Parameters", BinaryData::deviceparams_svg,
                                                       BinaryData::deviceparams_svgSize);
    paramsToggle_->setTooltip("Show the parameters");
    paramsToggle_->onClick = [this]() {
        if (hidesControls())
            toggleControls();
        else
            toggleDeviceView(false);
    };
    addChildComponent(*paramsToggle_);
    faceplateToggle_ = std::make_unique<magda::SvgButton>(
        "Faceplate", BinaryData::devicefaceplate_svg, BinaryData::devicefaceplate_svgSize);
    faceplateToggle_->setTooltip("Show the faceplate");
    faceplateToggle_->onClick = [this]() { toggleDeviceView(true); };
    addChildComponent(*faceplateToggle_);
    timeBendToggle_ = std::make_unique<magda::SvgButton>("TimeBend", BinaryData::devicetimebend_svg,
                                                         BinaryData::devicetimebend_svgSize);
    timeBendToggle_->setTooltip("Show the time bend");
    timeBendToggle_->onClick = [this]() { toggleTimeBend(); };
    addChildComponent(*timeBendToggle_);
    zonesToggle_ = std::make_unique<magda::SvgButton>("Zones", BinaryData::mbbands_svg,
                                                      BinaryData::mbbands_svgSize);
    zonesToggle_->setTooltip("Show the zones");
    zonesToggle_->onClick = [this]() { toggleZones(); };
    addChildComponent(*zonesToggle_);
    // A wave in a circle, a signal source: the bare sine is the Mods button's.
    oscPanelToggle_ = std::make_unique<magda::SvgButton>("Operators", BinaryData::iconoscboldm_svg,
                                                         BinaryData::iconoscboldm_svgSize);
    oscPanelToggle_->setTooltip("Show the operators");
    oscPanelToggle_->onClick = [this]() {
        toggleFaceplatePanel(&magda::DeviceInfo::oscPanelShown);
    };
    addChildComponent(*oscPanelToggle_);
    matrixToggle_ = std::make_unique<magda::SvgButton>("Matrix", BinaryData::drum_grid_svg,
                                                       BinaryData::drum_grid_svgSize);
    matrixToggle_->setTooltip("Show the matrix");
    matrixToggle_->onClick = [this]() { toggleFaceplatePanel(&magda::DeviceInfo::matrixShown); };
    addChildComponent(*matrixToggle_);
    filterPanelToggle_ = std::make_unique<magda::SvgButton>(
        "FilterPanel", BinaryData::fadfilterlowpass_svg, BinaryData::fadfilterlowpass_svgSize);
    filterPanelToggle_->setTooltip("Show the filter");
    filterPanelToggle_->onClick = [this]() {
        toggleFaceplatePanel(&magda::DeviceInfo::filterPanelShown);
    };
    addChildComponent(*filterPanelToggle_);
    envelopePanelToggle_ = std::make_unique<magda::SvgButton>(
        "EnvelopePanel", BinaryData::envelope_svg, BinaryData::envelope_svgSize);
    envelopePanelToggle_->setTooltip("Show the envelopes");
    envelopePanelToggle_->onClick = [this]() {
        toggleFaceplatePanel(&magda::DeviceInfo::envelopePanelShown);
    };
    addChildComponent(*envelopePanelToggle_);
    vizToggle_ = std::make_unique<magda::SvgButton>("Spectrum", BinaryData::iconspectrumboldm_svg,
                                                    BinaryData::iconspectrumboldm_svgSize);
    vizToggle_->setTooltip("Show the resonator spectrum");
    vizToggle_->onClick = [this]() { toggleViz(); };
    addChildComponent(*vizToggle_);
    outputToggle_ = std::make_unique<magda::SvgButton>("Output", BinaryData::Output_svg,
                                                       BinaryData::Output_svgSize);
    outputToggle_->setTooltip("Show the output");
    outputToggle_->onClick = [this]() { toggleFaceplatePanel(&magda::DeviceInfo::outputShown); };
    addChildComponent(*outputToggle_);
    padPanelToggle_ = std::make_unique<magda::SvgButton>(
        "PadPanel", BinaryData::iconpadpanelboldm_svg, BinaryData::iconpadpanelboldm_svgSize);
    padPanelToggle_->setTooltip("Show the pad panel");
    padPanelToggle_->onClick = [this]() { togglePadView(true); };
    addChildComponent(*padPanelToggle_);
    padChainToggle_ = std::make_unique<magda::SvgButton>(
        "PadChain", BinaryData::iconpadchainboldm_svg, BinaryData::iconpadchainboldm_svgSize);
    padChainToggle_->setTooltip("Show the pad's chain");
    padChainToggle_->onClick = [this]() { togglePadView(false); };
    addChildComponent(*padChainToggle_);
    leftPanelToggle_ = std::make_unique<magda::SvgButton>(
        "LeftPanel", BinaryData::iconpadpanelboldm_svg, BinaryData::iconpadpanelboldm_svgSize);
    leftPanelToggle_->setTooltip("Show the band");
    leftPanelToggle_->onClick = [this]() { toggleSidePanel(true); };
    addChildComponent(*leftPanelToggle_);
    rightPanelToggle_ = std::make_unique<magda::SvgButton>(
        "RightPanel", BinaryData::iconpadchainboldm_svg, BinaryData::iconpadchainboldm_svgSize);
    rightPanelToggle_->setTooltip("Show the global controls");
    rightPanelToggle_->onClick = [this]() { toggleSidePanel(false); };
    addChildComponent(*rightPanelToggle_);
    expandToggle_ = std::make_unique<magda::SvgButton>("Expand", BinaryData::enter_fs_svg,
                                                       BinaryData::enter_fs_svgSize);
    expandToggle_->setTooltip("Expand the faceplate into the arrangement");
    expandToggle_->onClick = [this]() { toggleFaceplateExpanded(); };
    addChildComponent(*expandToggle_);
    lentNote_.setText("Expanded in the arrangement", juce::dontSendNotification);
    lentNote_.setJustificationType(juce::Justification::centred);
    lentNote_.setFont(FontManager::getInstance().getUIFont(12.0f));
    lentNote_.setColour(juce::Label::textColourId, ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
    addChildComponent(lentNote_);

    styleDeviceHeaderButtons();

    // Create parameter grid (owns slots + pagination).
    faceplateStripSlots_ = resolveFaceplateStripSlots();
    auto gridExcluded = faceplateStripSlots_;
    if (const int mix = nativeMixSlot(); mix >= 0)
        gridExcluded.push_back(mix);
    paramGrid_ = std::make_unique<ParamHostComponent>(
        createDeviceSlotParamLayout(traits_, isInternalDevice(), gridExcluded));
    paramGrid_->setFooterPagination(true);

    pagePrevButton_ = std::make_unique<PageArrowButton>("Previous page", true);
    pagePrevButton_->onClick = [this]() {
        if (auto* drumGrid = customUI_.getDrumGridUI())
            drumGrid->goToPrevPage();
        else
            goToPrevPage();
    };
    addChildComponent(*pagePrevButton_);
    pageNextButton_ = std::make_unique<PageArrowButton>("Next page", false);
    pageNextButton_->onClick = [this]() {
        if (auto* drumGrid = customUI_.getDrumGridUI())
            drumGrid->goToNextPage();
        else
            goToNextPage();
    };
    addChildComponent(*pageNextButton_);
    pageLabel_.setJustificationType(juce::Justification::centred);
    pageLabel_.setInterceptsMouseClicks(false, false);
    addChildComponent(pageLabel_);
    voiceModeChoice_.setOptions({"Poly", "Mono", "Legato"});
    voiceModeChoice_.onChange = [this](int mode) {
        if (voiceModeParam_ >= 0)
            magda::TrackManager::getInstance().setDeviceParameterValue(nodePath_, voiceModeParam_,
                                                                       static_cast<float>(mode));
    };
    addChildComponent(voiceModeChoice_);
    refreshVoiceModeChoice();
    paramGrid_->onPrevPage = [this]() { goToPrevPage(); };
    paramGrid_->onNextPage = [this]() { goToNextPage(); };
    paramGrid_->onPageSelected = [this](int pageIndex) {
        goToDeviceSlotParameterPage(device_, *paramGrid_, pageIndex,
                                    {.reloadParameterSlots = [this]() { updateParameterSlots(); },
                                     .updateParamModulation = [this]() { updateParamModulation(); },
                                     .repaint =
                                         [this]() {
                                             refreshPageControls();
                                             repaint();
                                         }});
        keepParameterPage();
    };
    addAndMakeVisible(*paramGrid_);

    paramGrid_->onShapeChanged = [this]() {
        updateParameterPagination();
        updateParameterSlots();
        updateParamModulation();  // a grown grid shows cells that missed earlier updates
        resized();
        // A curated grid's columns set the slot's width.
        if (onDeviceLayoutChanged)
            onDeviceLayoutChanged();
    };

    // Wire up mod/macro linking callbacks on each slot
    for (int i = 0; i < paramGrid_->getAllocatedSlotCount(); ++i) {
        auto* paramSlot = paramGrid_->getSlot(i);
        if (paramSlot == nullptr)
            continue;
        paramSlot->setDeviceId(device.id);

        // Wire up mod/macro linking callbacks
        paramSlot->onModLinked = [safeThis = juce::Component::SafePointer(this)](
                                     int modIndex, const magda::ControlTarget& target) {
            const auto& self = safeThis;
            if (!self)
                return;
            self->onModTargetChangedInternal(modIndex, target);
            if (self)
                self->updateParamModulation();
        };
        wireSharedModMacroLinkCallbacks(*paramSlot, true);
        paramSlot->onMacroValueChanged = [safeThis = juce::Component::SafePointer(this)](
                                             int macroIndex, float value) {
            const auto& self = safeThis;
            if (!self)
                return;
            magda::TrackManager::getInstance().setMacroValue(self->nodePath_, macroIndex, value);
            if (self)
                self->updateParamModulation();
        };
        paramSlot->onShowAutomationLane = [safeThis = juce::Component::SafePointer(this), i]() {
            if (const auto& self = safeThis)
                if (auto* slot = self->paramGrid_->getSlot(i))
                    self->showAutomationLaneForParam(slot->getParamIndex());
        };
        if (!isInternalDevice())
            paramSlot->onUnitChosen = [safeThis = juce::Component::SafePointer(this),
                                       i](const juce::String& unit) {
                if (const auto& self = safeThis)
                    if (auto* slot = self->paramGrid_->getSlot(i))
                        magda::PluginParameterConfigStore::setUnit(self->deviceWithLiveKnobs(),
                                                                   slot->getParamIndex(), unit);
            };
    }

    // Before the slots load, so that refit has no layout to redo while the slot is half built.
    if (!isInternalDevice())
        paramGrid_->fitColumnsToControls(device_, true);
    updateParameterPagination();

    // Load parameters for current page
    updateParameterSlots();

    // Set initial mod/macro data for param slots
    updateParamModulation();

    createFaceplateSlotControls();

    // Create custom UI for internal devices
    if (isInternalDevice()) {
        createCustomUI();
        setupCustomUILinking();
    }

    // Populate macro panel with parameter names
    updateMacroPanel();

    // Restore collapsed state AFTER all child components are created, because
    // setCollapsed triggers resized() which accesses onButton_, uiButton_, etc.
    setCollapsed(!device.expanded);

    // First-load mix knob visibility — device_ already carries the wrapper
    // pair when the processor populated it before the slot was constructed.
    // updateFromDevice() only fires on preset load, so without this the knob
    // stays hidden on initial paint even when it should be on.
    refreshMixKnobFromDevice(false);

    // Start timer for UI button state sync and meter updates (~30 FPS)
    startTimerHz(30);
}

void DeviceSlotComponent::paintNodeFrame(juce::Graphics& g, juce::Rectangle<int> bounds,
                                         int headerHeight) {
    device_shell::paintFrame(g, bounds, headerHeight,
                             {.headerSeparatorLeft = headerSeparators_.left,
                              .headerSeparatorRouting = headerSeparators_.routing,
                              .headerSeparatorPreset = headerSeparators_.preset,
                              .sidebar = sidebarArea_,
                              .sideStrip = sideStripArea_,
                              .midiLed = midiLedArea_,
                              .headerLeft = headerLeft_,
                              .headerRight = drumGridHeaderRight_},
                             {}, midiLed_.isLit());
    if (!sidebarRule_.isEmpty()) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_LINE));
        g.fillRect(sidebarRule_);
    }
}

bool DeviceSlotComponent::hasMeterStrip() const {
    const auto* track = magda::TrackManager::getInstance().getTrack(nodePath_.trackId);
    const bool onChordTrack = track != nullptr && track->type == magda::TrackType::Chord;
    if (stripsAnalysisChrome() || onChordTrack)
        return false;
    // MIDI devices emit no audio; only the ones with a note strip keep a meter.
    const bool midiDevice = device_.deviceType == magda::DeviceType::MIDI || traits_.isChordEngine;
    return !midiDevice || showsMidiNoteStrip(traits_);
}

int DeviceSlotComponent::sideStripWidth() const {
    // Without a meter the strip still carries power, narrower.
    if (hasMeterStrip())
        return SIDE_STRIP_WIDTH;
    return stripsAnalysisChrome() ? 0 : POWER_STRIP_WIDTH;
}

// Mix box on top, Δ at the foot, the 12px fader over the meter between them.
void DeviceSlotComponent::layoutSideStrip(juce::Rectangle<int> strip) {
    if (strip.isEmpty())
        return;
    if (!hasMeterStrip()) {
        for (juce::Component* c : {static_cast<juce::Component*>(mixKnob_.get()),
                                   static_cast<juce::Component*>(gainSlider_.get()),
                                   static_cast<juce::Component*>(&levelMeter_),
                                   static_cast<juce::Component*>(&midiNoteStrip_)})
            if (c != nullptr)
                c->setVisible(false);
        return;
    }

    auto area = strip.reduced(5, 6);
    const bool utility = showsMidiNoteStrip(traits_);
    // Dry/wet only means something on an audio effect.
    const bool mix =
        traits_.showsAllControls || (!utility && device_.deviceType == magda::DeviceType::Effect &&
                                     (hasWrapperMixPair() || nativeMixSlot() >= 0));
    if (mixKnob_) {
        mixKnob_->setVisible(mix);
        if (mix) {
            mixKnob_->setBounds(area.removeFromTop(30));
            area.removeFromTop(6);
        }
    }
    if (deltaButton_ && deltaButton_->isVisible()) {
        deltaButton_->setBounds(area.removeFromBottom(26));
        area.removeFromBottom(6);
    }

    const auto fader = area.withSizeKeepingCentre(12, area.getHeight());
    if (utility) {
        midiNoteStrip_.setBounds(fader);
        midiNoteStrip_.setVisible(true);
        levelMeter_.setVisible(false);
        if (gainSlider_)
            gainSlider_->setVisible(false);
        return;
    }
    midiNoteStrip_.setVisible(false);
    levelMeter_.setBounds(fader);
    levelMeter_.setVisible(true);
    if (gainSlider_) {
        const auto* spec = traits_.compiledPresentation;
        gainSlider_->setBounds(fader);
        gainSlider_->setVisible(spec == nullptr || !spec->ownsOutputGain);
        gainSlider_->toFront(false);
    }
}

// [name] ... [MIDI LED], then the header's own buttons.
juce::Rectangle<int> DeviceSlotComponent::layoutHeaderControls(juce::Rectangle<int> area) {
    midiLedArea_ = {};
    if (area.isEmpty())
        return area;

    expandToggle_->setToggleState(expandableLent(), juce::dontSendNotification);
    expandToggle_->setEnabled(expandableUI() != nullptr);
    midiLedArea_ = area.removeFromRight(7).withSizeKeepingCentre(7, 7);
    area.removeFromRight(getHeaderButtonGap());

    // An analyzer's gear and overlay picker sit before the light rather than in rows of their own.
    for (auto* control : customUI_.getHeaderControls()) {
        const bool button = dynamic_cast<juce::Button*>(control) != nullptr;
        const auto size =
            button ? getHeaderButtonSize() : juce::Point<int>{150, getHeaderButtonSize().y + 4};
        if (auto* owner = control->getParentComponent(); owner != this) {
            addChildComponent(*control);
            if (owner != nullptr)
                owner->resized();
            if (auto* svg = dynamic_cast<magda::SvgButton*>(control))
                node_header::applyDeviceIconStyle(
                    *svg, node_header::DeviceIcon::Toggle, juce::Colour(0xFFB3B3B3),
                    ActiveTheme::DEVICE_BLUE, static_cast<float>(getHeaderButtonSize().y));
        }
        const bool shown = !collapsed_ && area.getWidth() > size.x + 80;
        control->setVisible(shown);
        if (shown) {
            control->setBounds(area.removeFromRight(size.x).withSizeKeepingCentre(size.x, size.y));
            area.removeFromRight(getHeaderButtonGap() * (button ? 1 : 2));
        }
    }

    // The voice switch follows the modulation group on the left, in the header rather than a
    // footer, so the body keeps its height (#3144). Left out when the name would have no room.
    const int width = voiceModeChoice_.getPreferredWidth();
    const bool voice = voiceModeParam_ >= 0 && area.getWidth() > width + 80;
    voiceModeChoice_.setVisible(voice);
    if (voice) {
        voiceModeChoice_.setBounds(
            area.removeFromLeft(width).withSizeKeepingCentre(width, getHeaderButtonSize().y));
        area.removeFromLeft(getHeaderButtonGap() * 2);
    }
    return area;
}

DeviceSlotHeaderControls DeviceSlotComponent::headerControls() const {
    return {.macroButton = exposesDeviceModulation() ? macroButton_.get() : nullptr,
            .modButton = exposesDeviceModulation() ? modButton_.get() : nullptr,
            .aiButton = aiButton_.get(),
            .learnButton = learnButton_.get(),
            .sidechainButton = scButton_.get(),
            .multiOutButton = multiOutButton_.get(),
            .uiButton = uiButton_.get(),
            .expandButton = expandToggle_.get(),
            .deltaButton = deltaButton_.get(),
            .powerButton = stripsAnalysisChrome() ? nullptr : onButton_.get(),
            .presetButton = stripsAnalysisChrome() ? nullptr : presetSelector_.get(),
            .exportClipButton = exportClipButton_.get(),
            .randomButton = randomButton_.get(),
            .stepRecordButton = stepRecordButton_.get(),
            .midiThruButton = midiThruButton_.get()};
}

std::vector<juce::Component*> DeviceSlotComponent::sidebarButtons() const {
    auto buttons = sidebarHeaderButtons(traits_, device_, isInternalDevice(), headerControls());
    if (!isInternalDevice())
        return buttons;

    const auto add = [this, &buttons](juce::Component* button, bool shown) {
        if (button != nullptr && (shown || traits_.showsAllControls))
            buttons.push_back(button);
    };
    add(paramsToggle_.get(), hasFaceplate() || hidesControls());
    // The Arpeggiator's faceplate is its time bend, so the time bend toggle shows it.
    add(faceplateToggle_.get(), hasFaceplate() && !traits_.isArpeggiator);
    add(timeBendToggle_.get(), isSequencerDevice(traits_) || traits_.isArpeggiator);
    add(zonesToggle_.get(), customUI_.hasSamplerUI());
    add(oscPanelToggle_.get(),
        customUI_.hasFMUI() || customUI_.hasPolySynthUI() || customUI_.hasMateriaUI());
    add(matrixToggle_.get(), customUI_.hasFMUI());
    add(filterPanelToggle_.get(),
        customUI_.hasPolySynthUI() || customUI_.hasFMUI() || customUI_.hasImpulseResponseUI());
    add(envelopePanelToggle_.get(), customUI_.hasPolySynthUI());
    add(vizToggle_.get(), customUI_.hasHaloUI() || customUI_.hasNimbusUI() ||
                              customUI_.hasMateriaUI() || customUI_.hasStruckUI() ||
                              customUI_.hasSamplerUI() || faustCustomView_ != nullptr ||
                              (traits_.compiledPresentation != nullptr &&
                               traits_.compiledPresentation->vizSlotWidth > 0));
    add(outputToggle_.get(), customUI_.hasImpulseResponseUI());
    add(padPanelToggle_.get(), customUI_.getDrumGridUI() != nullptr);
    add(padChainToggle_.get(), customUI_.getDrumGridUI() != nullptr);
    const auto* spec = traits_.compiledPresentation;
    add(leftPanelToggle_.get(), spec != nullptr && spec->leftPanelWidth > 0);
    add(rightPanelToggle_.get(), spec != nullptr && spec->rightPanelWidth > 0);
    return buttons;
}

bool DeviceSlotComponent::sidebarPaged() const {
    // A Drum Grid's arrows turn its pads' pages (#3201).
    if (customUI_.getDrumGridUI() != nullptr)
        return true;
    // A custom faceplate takes the body in place of the grid, so its pages have nothing to turn.
    const bool gridHidden = isInternalDevice() && customUI_.hasAnyUI();
    return paramGrid_ != nullptr && paramGrid_->paginates() && !paramGrid_->showsOwnPagination() &&
           paramsShown() && !faceplateUnderGrid() && !gridHidden;
}

int DeviceSlotComponent::sidebarWidth() const {
    if (collapsed_)
        return 0;
    // A plug-in's strip always shows, so its width never moves (#3827).
    return !isInternalDevice() || sidebarPaged() || !sidebarButtons().empty() ? SIDEBAR_WIDTH : 0;
}

void DeviceSlotComponent::layoutSidebar(juce::Rectangle<int> bar) {
    const bool shown = !bar.isEmpty();
    sidebarRule_ = {};
    for (auto* toggle :
         {paramsToggle_.get(), faceplateToggle_.get(), timeBendToggle_.get(), zonesToggle_.get(),
          oscPanelToggle_.get(), matrixToggle_.get(), filterPanelToggle_.get(),
          envelopePanelToggle_.get(), vizToggle_.get(), outputToggle_.get(), padPanelToggle_.get(),
          padChainToggle_.get(), leftPanelToggle_.get(), rightPanelToggle_.get()})
        toggle->setVisible(false);
    const bool paged = shown && sidebarPaged();
    for (auto* arrow : {pagePrevButton_.get(), pageNextButton_.get()})
        if (arrow != nullptr)
            arrow->setVisible(paged);
    const auto* drumGrid = customUI_.getDrumGridUI();
    pageLabel_.setVisible(paged && drumGrid == nullptr);
    if (!shown)
        return;

    paramsToggle_->setToggleState(paramsShown(), juce::dontSendNotification);
    faceplateToggle_->setToggleState(faceplateShown(), juce::dontSendNotification);
    timeBendToggle_->setToggleState(device_.timeBendShown, juce::dontSendNotification);
    zonesToggle_->setToggleState(device_.zonesShown, juce::dontSendNotification);
    oscPanelToggle_->setToggleState(device_.oscPanelShown, juce::dontSendNotification);
    oscPanelToggle_->setTooltip(customUI_.hasFMUI()        ? "Show the operators"
                                : customUI_.hasMateriaUI() ? "Show the voice"
                                                           : "Show the oscillators");
    matrixToggle_->setToggleState(device_.matrixShown, juce::dontSendNotification);
    filterPanelToggle_->setToggleState(device_.filterPanelShown, juce::dontSendNotification);
    envelopePanelToggle_->setToggleState(device_.envelopePanelShown, juce::dontSendNotification);
    vizToggle_->setToggleState(device_.vizShown, juce::dontSendNotification);
    outputToggle_->setToggleState(device_.outputShown, juce::dontSendNotification);
    const auto* spec = traits_.compiledPresentation;
    const bool specNamesViz = spec != nullptr && spec->vizTooltip != nullptr;
    vizToggle_->setTooltip(customUI_.hasHaloUI()         ? "Show the resonator spectrum"
                           : customUI_.hasNimbusUI()     ? "Show the grain cloud"
                           : customUI_.hasMateriaUI()    ? "Show the modal response"
                           : customUI_.hasStruckUI()     ? "Show the body"
                           : customUI_.hasSamplerUI()    ? "Show the sample"
                           : faustCustomView_ != nullptr ? "Show the patch's view"
                           : specNamesViz                ? spec->vizTooltip
                                                         : "Show the visualisation");
    padPanelToggle_->setToggleState(device_.padPanelShown, juce::dontSendNotification);
    padChainToggle_->setToggleState(device_.padChainShown, juce::dontSendNotification);
    leftPanelToggle_->setToggleState(device_.paramsShown, juce::dontSendNotification);
    rightPanelToggle_->setToggleState(device_.outputShown, juce::dontSendNotification);

    auto area = bar.reduced(0, 6);
    if (paged) {
        // The page before over the page after, each arrow as wide as the strip.
        constexpr int kArrowHeight = 12, kLabelHeight = 14;
        pageNextButton_->setBounds(area.removeFromBottom(kArrowHeight));
        if (drumGrid == nullptr)
            pageLabel_.setBounds(area.removeFromBottom(kLabelHeight));
        pagePrevButton_->setBounds(area.removeFromBottom(kArrowHeight));
    }
    const auto modulation =
        sidebarHeaderButtons(traits_, device_, isInternalDevice(), headerControls()).size();
    const auto buttons = sidebarButtons();
    constexpr int kRuleHeight = 9;
    const bool ruled = modulation > 0 && buttons.size() > modulation;
    // A full strip tightens its buttons rather than running into the page arrows.
    const int room = area.getHeight() - (ruled ? kRuleHeight : 0);
    const int pitch =
        juce::jmin(getHeaderButtonSize().y + getHeaderButtonGap(),
                   juce::jmax(1, room / juce::jmax(1, static_cast<int>(buttons.size()))));
    const auto size = getHeaderButtonSize().withY(juce::jmin(getHeaderButtonSize().y, pitch));
    for (std::size_t placed = 0; auto* button : buttons) {
        if (ruled && placed++ == modulation)
            sidebarRule_ =
                area.removeFromTop(kRuleHeight).withSizeKeepingCentre(bar.getWidth() - 12, 1);
        button->setBounds(
            area.removeFromTop(pitch).withHeight(size.y).withSizeKeepingCentre(size.x, size.y));
        button->setVisible(true);
    }
    if (paged && drumGrid != nullptr) {
        pagePrevButton_->setEnabled(drumGrid->getCurrentPage() > 0);
        pageNextButton_->setEnabled(drumGrid->getCurrentPage() < DrumGridUI::kNumPages - 1);
    }
}

bool DeviceSlotComponent::hasFaceplate() const {
    return compiledPanel_ != nullptr && !compiledPanel_->wantsFullBody() && !faceplateUnderGrid();
}

bool DeviceSlotComponent::faceplateUnderGrid() const {
    return traits_.compiledPresentation != nullptr &&
           traits_.compiledPresentation->createLayout != nullptr;
}

bool DeviceSlotComponent::faceplateShown() const {
    return !hasFaceplate() || faceplateState();
}

bool& DeviceSlotComponent::faceplateState() {
    return traits_.isArpeggiator ? device_.timeBendShown : device_.faceplateShown;
}

bool DeviceSlotComponent::faceplateState() const {
    return traits_.isArpeggiator ? device_.timeBendShown : device_.faceplateShown;
}

bool DeviceSlotComponent::paramsShown() const {
    if (hidesControls())
        return device_.paramsShown || !device_.vizShown;
    return !hasFaceplate() || device_.paramsShown || !faceplateState();
}

bool DeviceSlotComponent::hidesControls() const {
    return customUI_.hasStruckUI() || faustCustomView_ != nullptr ||
           (traits_.compiledPresentation != nullptr &&
            traits_.compiledPresentation->controlsSlotWidth > 0);
}

void DeviceSlotComponent::toggleControls() {
    if (device_.paramsShown && !device_.vizShown)
        return;  // One of the two always shows.
    device_.paramsShown = !device_.paramsShown;
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        live->paramsShown = device_.paramsShown;
    if (compiledPanel_ != nullptr)
        compiledPanel_->updateFromDevice(device_);
    customUI_.setFaceplatePanelsShown(device_);
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

std::vector<int> DeviceSlotComponent::resolveFaceplateStripSlots() const {
    const auto* spec = traits_.compiledPresentation;
    if (spec == nullptr || spec->createPanel == nullptr || spec->columnMajorGrid ||
        spec->createLayout != nullptr || spec->keepsSlotsInGrid)
        return {};
    // The spec's list, else every control the grid would draw as a dropdown.
    std::vector<int> candidates(spec->faceplateSlots.begin(), spec->faceplateSlots.end());
    if (candidates.empty())
        for (int slot = 0; slot < spec->layoutCellCount; ++slot) {
            const auto* param = device_.findParameterByIndex(slot);
            if (param != nullptr && !param->hidden &&
                param->scale == magda::ParameterScale::Discrete && !param->choices.empty() &&
                !wantsSegmentedChoices(*param))
                candidates.push_back(slot);
        }

    // As many as fit across the faceplate; the rest stay in the grid.
    std::vector<int> slots;
    int room = faceplateWidth() - 14;  // Beside the knobs only its right edge is inset.
    for (const int slot : candidates) {
        const auto* param = device_.findParameterByIndex(slot);
        if (param == nullptr)
            continue;
        const int width = faceplateSlotWidthFor(*param);
        if (width > room)
            break;
        room -= width + 8;
        slots.push_back(slot);
    }
    return slots;
}

void DeviceSlotComponent::createFaceplateSlotControls() {
    const auto* spec = traits_.compiledPresentation;
    if (spec == nullptr)
        return;
    for (const int slot : faceplateStripSlots_) {
        const auto* param = device_.findParameterByIndex(slot);
        FaceplateSlotControl control;
        control.slot = slot;
        if (param != nullptr && static_cast<int>(param->choices.size()) <= kMaxSegmentedChoices) {
            control.segments = std::make_unique<magda::SegmentedChoice>();
            control.segments->onChange = [this, slot](int index) {
                writeFaceplateSlot(slot, index);
            };
        } else {
            control.dropdown = std::make_unique<juce::ComboBox>();
        }
        addChildComponent(*control.component());
        if (spec->captionsFaceplateSlots && param != nullptr) {
            control.caption = std::make_unique<juce::Label>(juce::String(), param->name);
            control.caption->setFont(FontManager::getInstance().getUIFont(10.5f));
            control.caption->setBorderSize({});
            addChildComponent(*control.caption);
        }
        faceplateSlotControls_.push_back(std::move(control));
    }
    refreshFaceplateSlotControls();
}

void DeviceSlotComponent::refreshFaceplateSlotControls() {
    for (auto& control : faceplateSlotControls_) {
        const auto* param = device_.findParameterByIndex(control.slot);
        if (!faceplateSlotShown(control))
            continue;
        if (control.segments != nullptr && isOffOnChoice(*param)) {
            // An Off / On choice is one toggle under its own name, not two nameless segments.
            control.segments->setToggle(param->name);
            control.segments->setSelectedIndex(magda::ParameterUtils::choiceIndexForModelValue(
                magda::ParameterModelValue{param->currentValue}, *param));
        } else if (control.segments != nullptr) {
            juce::StringArray options;
            for (const auto& choice : param->choices)
                options.add(choice);
            control.segments->setOptions(options);
            control.segments->setSelectedIndex(magda::ParameterUtils::choiceIndexForModelValue(
                magda::ParameterModelValue{param->currentValue}, *param));
        } else {
            const int slot = control.slot;
            configureDiscreteCombo(*control.dropdown, *param, [this, slot](double index) {
                writeFaceplateSlot(slot, static_cast<int>(index));
            });
        }
    }
}

void DeviceSlotComponent::writeFaceplateSlot(int slot, int choiceIndex) {
    const auto* param = device_.findParameterByIndex(slot);
    if (param == nullptr)
        return;
    const auto model = magda::ParameterUtils::modelValueForChoiceIndex(choiceIndex, *param);
    applyDeviceSlotParameterValue(device_, nodePath_, *paramGrid_, compiledPanel_.get(), traits_,
                                  {.reloadParameterSlots = [this]() { updateParameterSlots(); },
                                   .updateParamModulation = [this]() { updateParamModulation(); }},
                                  slot, model.value);
    refreshFaceplateSlotControls();
    resized();
}

bool DeviceSlotComponent::faceplateSlotShown(const FaceplateSlotControl& control) const {
    // One choice is no choice: an engine that offers a single mode hides the control.
    const auto* param = device_.findParameterByIndex(control.slot);
    return param != nullptr && param->choices.size() > 1;
}

int DeviceSlotComponent::faceplateSlotControlWidth(const FaceplateSlotControl& control) const {
    return control.segments != nullptr ? control.segments->getPreferredWidth() : kDropdownWidth;
}

int DeviceSlotComponent::faceplateSlotWidthFor(const magda::ParameterInfo& param) {
    if (isOffOnChoice(param))
        return magda::SegmentedChoice::preferredWidthFor(juce::StringArray(param.name));
    if (static_cast<int>(param.choices.size()) > kMaxSegmentedChoices)
        return kDropdownWidth;
    juce::StringArray options;
    for (const auto& choice : param.choices)
        options.add(choice);
    return magda::SegmentedChoice::preferredWidthFor(options);
}

void DeviceSlotComponent::layoutFaceplateSlotControls() {
    constexpr int kStripHeight = 30;
    const bool faceplateUp = compiledPanel_ != nullptr && !collapsed_ && faceplateShown() &&
                             compiledPanel_->component().isVisible();
    auto strip = juce::Rectangle<int>();
    for (const auto& control : faceplateSlotControls_) {
        auto* component = control.component();
        component->setVisible(faceplateUp && faceplateSlotShown(control));
        if (control.caption != nullptr)
            control.caption->setVisible(component->isVisible());
        if (!component->isVisible())
            continue;
        if (strip.isEmpty()) {
            auto panel = compiledPanel_->component().getBounds();
            strip = panel.removeFromTop(kStripHeight);
            compiledPanel_->component().setBounds(panel.withTrimmedTop(4));
        }
        if (control.caption != nullptr) {
            control.caption->setColour(juce::Label::textColourId,
                                       ActiveTheme::getColour(ActiveTheme::DEVICE_DIM));
            strip.removeFromLeft(8);
            control.caption->setBounds(
                strip.removeFromLeft(juce::GlyphArrangement::getStringWidthInt(
                                         control.caption->getFont(), control.caption->getText()) +
                                     8));
        }
        const int width = faceplateSlotControlWidth(control);
        component->setBounds(strip.removeFromLeft(width).withSizeKeepingCentre(width, 24));
        strip.removeFromLeft(8);
    }
}

float DeviceSlotComponent::faceplateStackedFraction() const {
    const auto* spec = traits_.compiledPresentation;
    if (spec == nullptr || !spec->faceplateStacked || spec->visualMinFractionDenominator <= 0)
        return 0.0f;
    return static_cast<float>(spec->visualMinFractionNumerator) /
           static_cast<float>(spec->visualMinFractionDenominator);
}

int DeviceSlotComponent::faceplateBandRows() const {
    const auto* spec = traits_.compiledPresentation;
    return spec != nullptr && !spec->bandSlots.empty() ? 1 : 0;
}

int DeviceSlotComponent::faceplateWidth() const {
    const auto* spec = traits_.compiledPresentation;
    return spec != nullptr && spec->faceplateWidth > 0 ? spec->faceplateWidth : FACEPLATE_WIDTH;
}

void DeviceSlotComponent::toggleDeviceView(bool faceplate) {
    auto& shown = faceplate ? faceplateState() : device_.paramsShown;
    const bool other = faceplate ? device_.paramsShown : faceplateState();
    if (!(shown && !other))  // One of the two always shows.
        shown = !shown;
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
        live->faceplateShown = device_.faceplateShown;
        live->timeBendShown = device_.timeBendShown;
        live->paramsShown = device_.paramsShown;
    }
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::toggleTimeBend() {
    if (traits_.isArpeggiator) {
        toggleDeviceView(true);
        return;
    }
    device_.timeBendShown = !device_.timeBendShown;
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        live->timeBendShown = device_.timeBendShown;
    customUI_.setSequencerTimeBendShown(device_.timeBendShown);
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::applyShownPanels() {
    customUI_.setSequencerTimeBendShown(device_.timeBendShown);
    customUI_.setSamplerZonesShown(device_.zonesShown);
    customUI_.setFaceplatePanelsShown(device_);
    customUI_.setDrumGridViewsShown(device_.padPanelShown, device_.padChainShown);
}

void DeviceSlotComponent::toggleZones() {
    device_.zonesShown = !device_.zonesShown;
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        live->zonesShown = device_.zonesShown;
    customUI_.setSamplerZonesShown(device_.zonesShown);
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::toggleFaceplatePanel(bool magda::DeviceInfo::*shown) {
    device_.*shown = !(device_.*shown);
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        live->*shown = device_.*shown;
    customUI_.setFaceplatePanelsShown(device_);
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::toggleSidePanel(bool left) {
    auto& shown = left ? device_.paramsShown : device_.outputShown;
    shown = !shown;
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
        live->paramsShown = device_.paramsShown;
        live->outputShown = device_.outputShown;
    }
    if (compiledPanel_ != nullptr)
        compiledPanel_->updateFromDevice(device_);
    updateParameterSlots();
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::toggleViz() {
    if (hidesControls() && device_.vizShown && !device_.paramsShown)
        return;  // One of the two always shows.
    device_.vizShown = !device_.vizShown;
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        live->vizShown = device_.vizShown;
    customUI_.setFaceplatePanelsShown(device_);
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::togglePadView(bool panel) {
    auto& shown = panel ? device_.padPanelShown : device_.padChainShown;
    shown = !shown;
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
        live->padPanelShown = device_.padPanelShown;
        live->padChainShown = device_.padChainShown;
    }
    customUI_.setDrumGridViewsShown(device_.padPanelShown, device_.padChainShown);
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

bool DeviceSlotComponent::faceplateLent() const {
    const auto* faceplate = customUI_.getActiveUI();
    return faceplate != nullptr && magda::ExpandedFaceplate::getInstance().holds(*faceplate);
}

juce::Component* DeviceSlotComponent::expandableUI() const {
    if (auto* custom = customUI_.getExpandableUI())
        return custom;
    if (compiledPanel_ == nullptr)
        return nullptr;
    auto* lent = compiledPanel_->lentPart();
    return lent != nullptr ? lent : compiledPanel_->expandablePart();
}

bool DeviceSlotComponent::expandableLent() const {
    const auto* expandable = expandableUI();
    return expandable != nullptr && magda::ExpandedFaceplate::getInstance().holds(*expandable);
}

void DeviceSlotComponent::toggleFaceplateExpanded(juce::Component* part) {
    auto& expanded = magda::ExpandedFaceplate::getInstance();
    if (part != nullptr ? expanded.holds(*part) : expandableLent())
        expanded.collapse();
    else
        lendFaceplate(part);
}

void DeviceSlotComponent::lendFaceplate(juce::Component* part) {
    auto* faceplate = part != nullptr ? part : expandableUI();
    if (faceplate == nullptr)
        return;
    auto title = device_.name;
    if (const auto* track = magda::TrackManager::getInstance().getTrack(nodePath_.trackId))
        title = track->name + juce::String::fromUTF8(" \xc2\xb7 ") + title;
    magda::ExpandedFaceplate::getInstance().expand(
        nodePath_, *faceplate, title,
        [safe = juce::Component::SafePointer<DeviceSlotComponent>(this)] {
            if (safe != nullptr)
                safe->faceplateReturned();
        });
    // A part lent out leaves the rest of the faceplate to lay itself out without it.
    if (auto* active = customUI_.getActiveUI(); active != nullptr && active != faceplate) {
        active->resized();
        active->repaint();
    }
    if (compiledPanel_ != nullptr) {
        compiledPanel_->component().resized();
        compiledPanel_->component().repaint();
    }
    resized();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::faceplateReturned() {
    if (compiledPanel_ != nullptr && compiledPanel_->lentPart() == nullptr)
        compiledPanel_->expandablePartReturned();
    if (auto* faceplate = customUI_.getActiveUI();
        faceplate != nullptr && !customUI_.expandablePartReturned())
        addChildComponent(*faceplate);
    resized();
    repaint();
    if (onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::reclaimExpandedFaceplate() {
    const auto& expanded = magda::ExpandedFaceplate::getInstance();
    if (!nodePath_.isValid() || !expanded.isPendingFor(nodePath_) || expandableLent())
        return;
    auto* part = findDescendant(*this, expanded.pendingPart());
    if (part != nullptr || expandableUI() != nullptr)
        lendFaceplate(part);
}

void DeviceSlotComponent::refreshVoiceModeChoice() {
    const auto* param = isInternalDevice() && !faceplateShowsVoiceMode(device_.pluginId)
                            ? findVoiceModeParameter(device_)
                            : nullptr;
    const int index = param != nullptr ? param->paramIndex : -1;
    if (param != nullptr)
        voiceModeChoice_.setSelectedIndex(juce::roundToInt(param->currentValue));
    if (index != voiceModeParam_) {
        voiceModeParam_ = index;
        resized();
    }
}

void DeviceSlotComponent::refreshPageControls() {
    if (paramGrid_ == nullptr)
        return;
    pageLabel_.setFont(FontManager::getInstance().getMonoFont(11.0f));
    pageLabel_.setColour(juce::Label::textColourId,
                         ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
    const int page = paramGrid_->getCurrentPage();
    const int total = paramGrid_->getTotalPages();
    pageLabel_.setText(juce::String(page + 1) + "/" + juce::String(total),
                       juce::dontSendNotification);
    if (pagePrevButton_)
        pagePrevButton_->setEnabled(page > 0);
    if (pageNextButton_)
        pageNextButton_->setEnabled(page < total - 1);
    resized();
}

void DeviceSlotComponent::styleDeviceHeaderButtons() {
    using node_header::DeviceIcon;
    const juce::Colour key(0xFFB3B3B3);
    // Each toggle lights in the accent it always had; the glyph carries it.
    const auto height = static_cast<float>(getHeaderButtonSize().y);
    const auto style = [&](magda::SvgButton* button, DeviceIcon kind, ColourRole active) {
        if (button != nullptr)
            applyDeviceIconStyle(*button, kind, key, active, height);
    };
    style(macroButton_.get(), DeviceIcon::Toggle, ActiveTheme::ACCENT_MODULATION);
    style(modButton_.get(), DeviceIcon::Toggle, ActiveTheme::ACCENT_ATTENTION);
    style(aiButton_.get(), DeviceIcon::Toggle, ActiveTheme::ACCENT_PRIMARY);
    style(learnButton_.get(), DeviceIcon::Toggle, ActiveTheme::ACCENT_ATTENTION);
    const auto stylePresetAction = [&style](magda::SvgButton& button) {
        style(&button, DeviceIcon::Action, ActiveTheme::PRESET_INDIGO);
        button.setHoverColor(ActiveTheme::PRESET_INDIGO);
        button.setIconPadding(4.0f);  // these glyphs sit well inside their viewBoxes
    };
    if (presetSelector_) {
        stylePresetAction(presetSelector_->getSaveButton());
        for (auto* arrow :
             {&presetSelector_->getPreviousButton(), &presetSelector_->getNextButton()}) {
            stylePresetAction(*arrow);
            arrow->setIconPadding(2.0f);
        }
    }
    if (faustEditButton_)
        stylePresetAction(*faustEditButton_);
    style(multiOutButton_.get(), DeviceIcon::Action, ActiveTheme::ACCENT_PRIMARY);
    style(randomButton_.get(), DeviceIcon::Action, ActiveTheme::ACCENT_PRIMARY);
    style(exportClipButton_.get(), DeviceIcon::Action, ActiveTheme::ACCENT_POSITIVE);
    style(midiThruButton_.get(), DeviceIcon::Action, ActiveTheme::ACCENT_POSITIVE);
    style(stepRecordButton_.get(), DeviceIcon::Action, ActiveTheme::STEP_RECORD);
    style(paramsToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(faceplateToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(timeBendToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(zonesToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(oscPanelToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(matrixToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(envelopePanelToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    if (filterPanelToggle_)
        applyDeviceIconStyle(*filterPanelToggle_, DeviceIcon::Toggle, juce::Colour(0xFF000000),
                             ActiveTheme::DEVICE_BLUE, height);
    style(vizToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(outputToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(padPanelToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(padChainToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(leftPanelToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(rightPanelToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    style(expandToggle_.get(), DeviceIcon::Toggle, ActiveTheme::DEVICE_BLUE);
    if (stepRecordButton_)
        stepRecordButton_->setNormalColor(ActiveTheme::STEP_RECORD);
    if (scButton_)
        applyDeviceIconStyle(*scButton_, DeviceIcon::Action, juce::Colour(0xFF000000),
                             ActiveTheme::ACCENT_ATTENTION, height);
    style(uiButton_.get(), DeviceIcon::Window, ActiveTheme::ACCENT_PRIMARY);
    if (onButton_)
        applyDeviceIconStyle(*onButton_, DeviceIcon::Power, juce::Colour(0xFFE6E6E6),
                             ActiveTheme::DEVICE_BLUE, height);

    auto& title = getNameLabel();
    title.setFont(FontManager::getInstance().getHeadingFont(13.5f));
    title.setColour(juce::Label::textColourId, ActiveTheme::getColour(ActiveTheme::DEVICE_TITLE));
}

void DeviceSlotComponent::lookAndFeelChanged() {
    NodeComponent::lookAndFeelChanged();

    styleDeviceHeaderButtons();

    if (deltaButton_) {
        device_shell::styleDeltaButton(*deltaButton_);
    }

    repaint();
}

DeviceSlotComponent::~DeviceSlotComponent() {
    if (const auto* faceplate = expandableUI())
        magda::ExpandedFaceplate::getInstance().release(*faceplate);
    magda::TrackManager::getInstance().removeListener(this);
    magda::AutomationManager::getInstance().removeListener(this);
    magda::GainStagingManager::getInstance().removeListener(this);
    magda::PluginPreferences::getInstance().removeListener(this);
    stopTimer();
    detachInlineUiFromLivePlugin();
}

void DeviceSlotComponent::aiSoundDesignerPreferenceChanged(const juce::String& pluginIdentifier) {
    // Only re-lay-out if the toggle was for this slot's device.
    if (pluginIdentifier != magda::PluginPreferences::identifierForDevice(device_))
        return;
    resized();
    repaint();
}

void DeviceSlotComponent::timerCallback() {
    auto* engine = magda::TrackManager::getInstance().getAudioEngine();
    if (!engine)
        return;

    // The header LED holds for a few frames after MIDI leaves the device (#3798).
    if (midiLed_.update(engine->deviceMeters().deviceMidiOut(nodePath_), true))
        repaint(midiLedArea_.expanded(4));

    // A faceplate bound to anything but the device rendering now rebinds here:
    // the slot is built before the plan that holds it, and a session remade for
    // a new sample rate rebuilds every device without the model moving (#2585).
    if (compiledPanel_ != nullptr || traits_.isAnalysis || customUI_.needsDeviceRebind())
        refreshInlinePluginBindings();
    // A patch load rebuilds a Faust device under the native engine (#2659).
    if (faustUI_ != nullptr)
        bindFaustHeader();

    // Update UI button state to match the actual window state.
    if (uiButton_) {
        // Analysis devices use the popout AnalyzerWindow, not a native plugin window.
        const bool isOpen = audio::isInternalAnalysisPlugin(device_.pluginId)
                                ? (analyzerWindow_ != nullptr && analyzerWindow_->isVisible())
                                : engine->isDeviceEditorOpen(nodePath_);
        bool currentState = uiButton_->getToggleState();

        // Only update if state changed to avoid unnecessary repaints
        if (isOpen != currentState) {
            uiButton_->setToggleState(isOpen, juce::dontSendNotification);
            uiButton_->setActive(isOpen);
            learnButton_->setEnabled(isOpen);
            if (!isOpen && learnButton_->getToggleState()) {
                learnButton_->setToggleState(false, juce::dontSendNotification);
                learnButton_->setActive(false);
                paramGrid_->setLearnMode(false);
            }
        }
    }

    if (showsMidiNoteStrip(traits_)) {
        refreshDeviceSlotMidiActivity(traits_, customUI_, midiNoteStrip_, lastMidiNote_,
                                      lastChordNotes_, lastChordCount_, lastSentNotes_);

        // Keep the step-record header toggle in sync with plugin state.
        if (stepRecordButton_ != nullptr) {
            const auto sequencerState = getSequencerDeviceHeaderState(traits_, customUI_);
            if (sequencerState.available) {
                const bool recChanged = stepRecordButton_ != nullptr &&
                                        stepRecordButton_->isActive() != sequencerState.recording;
                if (recChanged)
                    stepRecordButton_->setActive(sequencerState.recording);
                if (sequencerState.recording || recChanged)
                    repaint();
            }
        }
    } else {
        // Poll device peak levels for right-side meter strip (#2570).
        magda::DeviceMeters::Levels levels;
        if (engine->deviceMeters().devicePeak(nodePath_, levels))
            levelMeter_.setLevels(levels.peakL, levels.peakR);
    }
}

void DeviceSlotComponent::deviceParameterObserved(const magda::ChainNodePath& devicePath,
                                                  int paramIndex, float normalised,
                                                  magda::ObservationSource source) {
    if (devicePath != nodePath_)
        return;

    // Only a confirmed editor gesture: readback includes echoes of host writes,
    // which would hold the lock and starve a real touch.
    if (source == magda::ObservationSource::EditorGesture) {
        addTouchedKnob(paramIndex);
        applyLearnModeParameterHighlight(device_, *paramGrid_, paramIndex, normalised,
                                         learnHighlight_, [this]() {
                                             updateParameterSlots();
                                             updateParamModulation();
                                         });
    }

    // A slot the document holds draws its base, which deviceParameterChanged
    // carries; what the plugin reports there is the effective value.
    const auto* held = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_);
    if (held != nullptr && held->findParameterByIndex(paramIndex) != nullptr)
        return;

    // The cache first: the grid rebuilds from it on a page change, so a widget
    // updated on its own loses the value as soon as the page turns, and a
    // parameter on another page never records one at all.
    updateCachedParameterValue(device_, paramIndex, normalised);

    if (auto* slot = currentPageParameterSlot(device_, *paramGrid_, paramIndex))
        slot->setObservedValue(normalised);
}

void DeviceSlotComponent::devicePropertyChanged(const magda::ChainNodePath& devicePath) {
    if (devicePath != nodePath_)
        return;

    // This also fires per tick of a gain drag, so only a changed insert reloads the slot (#3212).
    const auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_);
    if (live == nullptr || live->insert == device_.insert)
        return;

    auto device = *live;
    device.currentParameterPage = device_.currentParameterPage;  // A learn jump moves only ours.
    updateFromDevice(device);
}

void DeviceSlotComponent::deviceParameterChanged(const magda::ChainNodePath& devicePath,
                                                 int paramIndex, float newValue) {
    if (devicePath != nodePath_)
        return;

    updateCachedParameterValue(device_, paramIndex, newValue);
    if (paramIndex == voiceModeParam_)
        refreshVoiceModeChoice();

    if (traits_.compiledPresentation &&
        refreshEngineAwareCompiledSlots(device_, nodePath_, paramIndex, *paramGrid_)) {
        updateParameterSlots();
        updateParamModulation();
    }

    refreshDeviceSlotInlineUiParameterValues(device_, compiledPanel_.get(), customUI_);

    applyLearnModeParameterHighlight(device_, *paramGrid_, paramIndex, newValue, learnHighlight_,
                                     [this]() {
                                         updateParameterSlots();
                                         updateParamModulation();
                                         refreshPageControls();
                                     });

    // In the units the slot is drawn against, not the model's: a hosted
    // plugin's value is a position whatever its range reads in, and a slider
    // ranged in Hz clamps one to the bottom of the range.
    updateCurrentPageParameterSlotValue(device_, *paramGrid_, paramIndex, newValue);
    paramGrid_->refreshEnabledStates(device_, paramGrid_->getCurrentPage());
}

void DeviceSlotComponent::addTouchedKnob(int paramIndex) {
    if (isInternalDevice() || !paramGrid_->isLearnMode() ||
        std::ranges::contains(device_.visibleParameters, paramIndex))
        return;

    // Off the listener callback, since the save notifies every track listener again.
    juce::MessageManager::callAsync([safeThis = juce::Component::SafePointer(this), paramIndex] {
        if (const auto& self = safeThis)
            magda::PluginParameterConfigStore::addKnob(self->deviceWithLiveKnobs(), paramIndex);
    });
}

magda::DeviceInfo DeviceSlotComponent::deviceWithLiveKnobs() const {
    auto device = device_;
    if (const auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        device.visibleParameters = live->visibleParameters;
    return device;
}

void DeviceSlotComponent::showAutomationLaneForParam(int paramIndex) {
    showDeviceSlotAutomationLaneForParam(nodePath_, paramIndex);
}

void DeviceSlotComponent::automationValueChanged(magda::AutomationLaneId laneId,
                                                 double normalizedValue) {
    applyDeviceSlotAutomationValueChange(device_, paramGrid_.get(), compiledPanel_.get(), customUI_,
                                         laneId, normalizedValue);
}

bool DeviceSlotComponent::stripsAnalysisChrome() const {
    // Post-FX analysis devices are managed by the TrackChain header toggle, and
    // bypass/presets don't apply to a transparent tap, so drop that chrome.
    return audio::isInternalAnalysisPlugin(device_.pluginId) && nodePath_.isPostFx();
}

bool DeviceSlotComponent::exposesDeviceModulation() const {
    return !nodePath_.isPostFx();
}

void DeviceSlotComponent::syncModMacroControlsAvailability() {
    if (exposesDeviceModulation()) {
        return;
    }

    setModPanelVisible(false);
    setParamPanelVisible(false);

    if (modButton_) {
        modButton_->setToggleState(false, juce::dontSendNotification);
        modButton_->setActive(false);
        modButton_->setVisible(false);
    }
    if (macroButton_) {
        macroButton_->setToggleState(false, juce::dontSendNotification);
        macroButton_->setActive(false);
        macroButton_->setVisible(false);
    }
}

void DeviceSlotComponent::adoptParameterList() {
    device_.parameters = magda::deviceParameterList(device_, nodePath_);
}

void DeviceSlotComponent::setNodePath(const magda::ChainNodePath& path) {
    NodeComponent::setNodePath(path);

    // The path is what reaches the plugin (#2634).
    adoptParameterList();
    refreshVoiceModeChoice();

    customUI_.setDevicePath(path);
    updateDeviceSlotInlineUi(device_, compiledPanel_.get(), customUI_);

    refreshDeviceTraits(device_);

    // Hide power / preset for post-FX analysis devices (the getters return
    // nullptr too, so the header layout skips placing them).
    const bool strip = stripsAnalysisChrome();
    onButton_->setVisible(!strip);
    presetSelector_->setVisible(!strip);
    levelMeter_.setVisible(!strip);  // peak meter is redundant on an analyzer

    syncModMacroControlsAvailability();

    // Now that nodePath_ is valid, update param slots with the device path
    updateParamModulation();

    // Bind the AI panel here: in the constructor nodePath_ is not yet set.
    if (aiPanel_) {
        aiPanel_->setDevicePath(nodePath_);
        aiPanel_->setDevicePluginId(device_.pluginId);
    }
    // Same story for FaustUI: createCustomUI ran before nodePath_ was
    // valid, so resolve the device again once the path is known.
    bindFaustHeader();

    // Initial compute for the controller indicator dots — listeners only fire
    // on change, so a slot built after the binding was added wouldn't otherwise
    // pick up the current state.
    refreshControllerIndicators();

    refreshInlinePluginBindings();
    reclaimExpandedFaceplate();
}

void DeviceSlotComponent::setAvailableWidth(int width) {
    // A Drum Grid fits its pad chain to the width left, scrolling through it like a rack.
    if (auto* drumGrid = customUI_.getDrumGridUI())
        drumGrid->setMaxContentWidth(
            width > 0 ? juce::jmax(1, width - getTotalWidth(0) - sideStripWidth() - sidebarWidth())
                      : 0);
}

int DeviceSlotComponent::getMinimumWidth() const {
    const auto* drumGrid = customUI_.getDrumGridUI();
    if (drumGrid == nullptr || collapsed_)
        return 0;
    return getTotalWidth(drumGrid->fixedContentWidth() + drumGrid->minimumChainWidth()) +
           sideStripWidth() + sidebarWidth();
}

int DeviceSlotComponent::getIdealHeight() const {
    const int contentHeight = customUI_.getPreferredContentHeight();
    if (collapsed_ || expandableLent() || contentHeight <= 0)
        return 0;
    // What the slot puts around its custom UI, measured once it has been laid out.
    const auto* ui = customUI_.getActiveUI();
    const int chrome = ui != nullptr && ui->getHeight() > 0 ? getHeight() - ui->getHeight()
                                                            : HEADER_BAR_HEIGHT + 4;
    return chrome + contentHeight;
}

int DeviceSlotComponent::getPreferredWidth() const {
    // Side strip and sidebar are added to content width (not via getMeterWidth since they are
    // content-area only)
    const int meterExtra = sideStripWidth() + sidebarWidth();

    if (collapsed_) {
        return getLeftPanelsWidth() + COLLAPSED_WIDTH + METER_STRIP_WIDTH + 2 +
               getRightPanelsWidth();
    }
    const auto customWidth = customUI_.getPreferredContentWidth(
        drum_grid_slot::getPreferredContentWidth(traits_.isDrumGrid, customUI_.getDrumGridUI()));
    if (customWidth > 0)
        return getTotalWidth(faceplateLent() ? kLentFaceplateWidth : customWidth) + meterExtra;
    int contentWidth = getDynamicSlotWidth();
    if (hasFaceplate() && faceplateBandRows() > 0)
        contentWidth = !paramsShown()     ? faceplateWidth()
                       : faceplateShown() ? FaceplateBelowGeometry::kColumnWidth + faceplateWidth()
                                          : FaceplateBelowGeometry::kColumnWidth * 4;
    else if (hasFaceplate() && faceplateStackedFraction() <= 0.0f)
        contentWidth =
            (paramsShown() ? contentWidth : 0) + (faceplateShown() ? faceplateWidth() : 0);
    // Keeps the preset box at full width, with room for a short name beside the header's buttons.
    constexpr int kHeaderMinWidth = 410;
    if (faustCustomView_ != nullptr)
        contentWidth = juce::jmax(
            kHeaderMinWidth, (paramsShown() ? contentWidth : 0) +
                                 (device_.vizShown ? faustCustomView_->getPreferredWidth() : 0));
    else if (!isInternalDevice())
        contentWidth =
            (paramGrid_->getLayout().slotColumns() > StandardDeviceLayout::kNarrowCellsPerRow
                 ? WIDE_PLUGIN_SLOT_WIDTH
                 : PLUGIN_SLOT_WIDTH) -
            meterExtra;
    return getTotalWidth(contentWidth) + meterExtra;
}

magda::daw::ui::DevicePresetMenuCallbacks DeviceSlotComponent::presetMenuCallbacks() {
    juce::Component::SafePointer<DeviceSlotComponent> self(this);
    return {
        .onPresetLoaded =
            [self](const magda::DeviceInfo& liveDevice) {
                if (self != nullptr)
                    self->updateFromDevice(liveDevice);
            },
        .onNameChanged =
            [self]() {
                if (self != nullptr)
                    self->refreshPresetLabel();
            },
        .onDismissed =
            [self]() {
                if (self != nullptr)
                    self->presetSelector_->setMenuOpen(false);
            },
    };
}

void DeviceSlotComponent::showPresetMenu() {
    juce::Component::SafePointer<DeviceSlotComponent> self(this);
    presetSelector_->setMenuOpen(true);
    auto callbacks = presetMenuCallbacks();
    if (faustUI_ != nullptr)
        callbacks.addDeviceItems = [self](juce::PopupMenu& menu) {
            if (self != nullptr && self->faustUI_ != nullptr)
                self->faustUI_->addPatchItems(menu);
        };
    magda::daw::ui::showDevicePresetMenu(&presetSelector_->getBox(), device_, nodePath_,
                                         isInternalDevice(), std::move(callbacks));
}

juce::File DeviceSlotComponent::fittingPresetIn(const juce::StringArray& files) const {
    // The live device, since a VST3 reports its class id only once it has loaded.
    const auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_);
    const auto& device = live != nullptr ? *live : device_;
    for (const auto& path : files) {
        const juce::File file(path);
        if (magda::PluginPresetScanner::presetFitsDevice(file, device) ||
            magda::magdaPresetFitsDevice(file, device))
            return file;
    }
    return {};
}

bool DeviceSlotComponent::isInterestedInFileDrag(const juce::StringArray& files) {
    return fittingPresetIn(files) != juce::File();
}

void DeviceSlotComponent::fileDragEnter(const juce::StringArray&, int, int) {
    presetDropHover_ = true;
    repaint();
}

void DeviceSlotComponent::fileDragExit(const juce::StringArray&) {
    presetDropHover_ = false;
    repaint();
}

void DeviceSlotComponent::filesDropped(const juce::StringArray& files, int, int) {
    presetDropHover_ = false;
    repaint();
    const auto file = fittingPresetIn(files);
    if (file == juce::File())
        return;

    if (magda::magdaPresetFitsDevice(file, device_)) {
        magda::daw::ui::loadMagdaPresetFile(file, device_.name, nodePath_,
                                            presetMenuCallbacks().onPresetLoaded);
        return;
    }

    juce::Component::SafePointer<DeviceSlotComponent> self(this);
    magda::daw::ui::loadPluginPresetFile(nodePath_, file, [self]() {
        if (self != nullptr)
            self->refreshPresetLabel();
    });
}

bool DeviceSlotComponent::isInterestedInDragSource(const SourceDetails& details) {
    return magda::dnd::acceptsFilesDrag(*this, details);
}

void DeviceSlotComponent::itemDragEnter(const SourceDetails& details) {
    magda::dnd::forwardFilesDragEnter(*this, details);
}

void DeviceSlotComponent::itemDragExit(const SourceDetails& details) {
    magda::dnd::forwardFilesDragExit(*this, details);
}

void DeviceSlotComponent::itemDropped(const SourceDetails& details) {
    magda::dnd::forwardFilesDrop(*this, details);
}

void DeviceSlotComponent::showSavePresetDialog() {
    juce::Component::SafePointer<DeviceSlotComponent> self(this);
    // A Faust preset holds its patch, so with no preset loaded it starts under the patch's name.
    auto device = device_;
    if (device.presetName.isEmpty())
        device.presetName = faustTitle_;
    magda::daw::ui::showSaveMagdaPresetDialog(device, nodePath_, [self]() {
        if (self != nullptr)
            self->refreshPresetLabel();
    });
}

void DeviceSlotComponent::refreshPresetLabel() {
    if (const auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        device_.presetName = live->presetName;
    presetSelector_->setPresetName(device_.presetName);
}

void DeviceSlotComponent::refreshDeviceTraits(const magda::DeviceInfo& device) {
    traits_ = makeDeviceSlotTraits(device);
}

void DeviceSlotComponent::updateFromDevice(const magda::DeviceInfo& device) {
    // Detect plugin replacement BEFORE assignment so we can drop a stale
    // MAGDA preset reference (a preset is tied to one plugin).
    if (device.pluginId != device_.pluginId) {
        // AI panel output + conversation are plugin-specific too — wipe so we
        // don't show stale results or carry history onto a different plugin.
        if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
            live->presetName.clear();
            live->aiPanelOutput.clear();
            live->aiConversation.clear();
        }
    }

    // The body is shown or hidden by layout, which a same-size slot never reruns (#3150).
    auto shown = shownDevice(device);
    const bool loadStateChanged = shown.loadState != device_.loadState;

    device_ = std::move(shown);
    adoptParameterList();
    refreshDeviceTraits(device);
    syncModMacroControlsAvailability();
    applyTitle();
    setBypassed(device.bypassed);
    onButton_->setToggleState(!device.bypassed, juce::dontSendNotification);
    onButton_->setActive(!device.bypassed);
    deltaButton_->setToggleState(device.deltaSolo, juce::dontSendNotification);
    syncGainControlsFromDevice();
    if (midiThruButton_ != nullptr && midiThruButton_->isActive() != device.midiInThru)
        midiThruButton_->setActive(device.midiInThru);
    refreshMixKnobFromDevice(true);
    refreshVoiceModeChoice();

    refreshPresetLabel();

    // Update sidechain button visibility and state
    if (scButton_) {
        scButton_->setVisible(!traits_.isDrumGrid && supportsSidechainRoutingMenu(device_));
        updateScButtonState();
    }

    // Update multi-out button visibility
    if (multiOutButton_)
        multiOutButton_->setVisible(device_.multiOut.isMultiOut);

    // Update pagination based on visible parameter count, then clamp current page
    updateParameterPagination();

    // Create custom UI if this is an internal device and we don't have one yet
    if (isInternalDevice() && !customUI_.hasAnyUI() && !faustUI_ && !compiledPanel_) {
        createCustomUI();
        setupCustomUILinking();
    }

    // Update custom UI if available
    if (customUI_.hasAnyUI() || faustUI_ || compiledPanel_) {
        updateDeviceSlotInlineUi(device_, compiledPanel_.get(), customUI_);
        applyShownPanels();
        reclaimExpandedFaceplate();
    }

    // Update parameter slots with current parameter data for current page
    updateParameterSlots();
    refreshFaceplateSlotControls();

    updateParamModulation();
    if (loadStateChanged)
        resized();
    repaint();
}

ParamLinkContext DeviceSlotComponent::resolveCurveLinkContext() const {
    const auto context = resolveDeviceSlotModulationContext(
        nodePath_, getModsData(), getMacrosData(), selectedModIndex_, selectedMacroIndex_);
    return {device_.id,
            -1,
            nodePath_,
            context.deviceMods,
            context.rackMods,
            context.deviceMacros,
            context.rackMacros,
            context.trackMods,
            context.trackMacros,
            context.selectedModIndex,
            context.selectedMacroIndex};
}

void DeviceSlotComponent::updateParamModulation() {
    const auto context = resolveDeviceSlotModulationContext(
        nodePath_, getModsData(), getMacrosData(), selectedModIndex_, selectedMacroIndex_);

    // Update each param slot with current mod/macro data
    paramGrid_->updateParamModulation(context.deviceMods, context.deviceMacros, context.rackMods,
                                      context.rackMacros, context.trackMods, context.trackMacros,
                                      device_.id, nodePath_, context.selectedModIndex,
                                      context.selectedMacroIndex);

    if (compiledPanel_) {
        if (auto* audioEngine = magda::TrackManager::getInstance().getAudioEngine())
            compiledPanel_->bindDevice(audioEngine->renderedDevice(nodePath_));
        const auto curveLinkContext = resolveCurveLinkContext();
        compiledPanel_->updateFromDevice(device_, &curveLinkContext);
    }

    // Also update custom UI linkable sliders
    setupCustomUILinking();
}

void DeviceSlotComponent::paint(juce::Graphics& g) {
    NodeComponent::paint(g);
}

void DeviceSlotComponent::deviceGainStageChanged(const magda::ChainNodePath& devicePath,
                                                 const magda::DeviceGainStageInfo& info) {
    if (devicePath != nodePath_)
        return;

    // The gain controls don't refresh on programmatic gain changes, so when a
    // pass moves this device's gain, pull the new value onto the slider/label.
    if (const auto* dev = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
        device_.gainDb = dev->gainDb;
        device_.gainValue = dev->gainValue;
        syncGainControlsFromDevice();
    }

    // Surface the move in the gain slider's tooltip. While collecting we show
    // the live capture; otherwise we show the persistent applied move.
    if (auto* gs = dynamic_cast<GainSliderWithMeterTooltip*>(gainSlider_.get())) {
        auto& gsm = magda::GainStagingManager::getInstance();
        const bool collecting = info.state == magda::DeviceGainStageState::Collecting;
        const float* applied = gsm.getAppliedDelta(nodePath_);
        juce::String line;
        if (collecting) {
            line = "Gain staging: capturing";
            if (info.capturedPeakDb > magda::kGainStageSilenceDb + 0.5f)
                line += juce::String::formatted(" (peak %+.1f dB)", info.capturedPeakDb);
        } else if (applied != nullptr) {
            const char* verb = *applied < -0.05f ? "lowered" : *applied > 0.05f ? "raised" : "set";
            line = juce::String("Gain staging: ") + verb +
                   juce::String::formatted(" %+.1f dB", *applied);
        }
        gs->setStagingInfo(line);
    }

    repaint();
}

void DeviceSlotComponent::paintOverChildren(juce::Graphics& g) {
    // Base draws controller-indicator dots, bypass dim, and the selection
    // border; we add the gain-staging mark on top.
    NodeComponent::paintOverChildren(g);

    if (presetDropHover_) {
        const auto bounds = getLocalBounds().toFloat().reduced(1.0f);
        const auto colour = ActiveTheme::getColour(ActiveTheme::DEVICE_BLUE);
        g.setColour(colour.withAlpha(0.08f));
        g.fillRoundedRectangle(bounds, 4.0f);
        g.setColour(colour);
        g.drawRoundedRectangle(bounds, 4.0f, 2.0f);
    }

    auto& gsm = magda::GainStagingManager::getInstance();
    const auto* info = gsm.getDeviceInfo(nodePath_);
    const bool collecting =
        info != nullptr && info->state == magda::DeviceGainStageState::Collecting;
    // Persistent record of the move staging left on this device — outlives the
    // pass so the user can see which devices were touched.
    const float* applied = gsm.getAppliedDelta(nodePath_);

    if (collecting) {
        // During analysis: highlight the WHOLE device and read out the live
        // captured peak, sitting to the left of the device's gain control.
        const auto colour = ActiveTheme::getColour(ActiveTheme::STATUS_DANGER);
        auto bounds = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(colour.withAlpha(0.10f));
        g.fillRoundedRectangle(bounds, 4.0f);
        g.setColour(colour.withAlpha(0.9f));
        g.drawRoundedRectangle(bounds, 4.0f, 2.0f);

        const juce::String badge = info->capturedPeakDb > magda::kGainStageSilenceDb + 0.5f
                                       ? juce::String(info->capturedPeakDb, 1) + " dB"
                                       : juce::String("...");
        constexpr int badgeW = 52;
        constexpr int badgeH = 16;
        juce::Rectangle<int> badgeArea;
        if (gainLabel_.isVisible() && !gainLabel_.getBounds().isEmpty()) {
            auto gb = gainLabel_.getBounds();
            badgeArea = {juce::jmax(2, gb.getX() - badgeW - 2), gb.getY(), badgeW, gb.getHeight()};
        } else {
            badgeArea = {6, juce::jmax(2, getHeaderHeight() + 4), badgeW, badgeH};
        }
        g.setColour(colour.withAlpha(0.92f));
        g.fillRoundedRectangle(badgeArea.toFloat(), 3.0f);
        g.setColour(juce::Colours::white);
        g.setFont(FontManager::getInstance().getUIFontBold(10.0f));
        g.drawText(badge, badgeArea, juce::Justification::centred);
        return;
    }

    if (applied == nullptr)
        return;

    // After applying: highlight ONLY the fader (volume slider over the meter).
    // The exact move stays in the slider's tooltip.
    juce::Rectangle<int> meterArea;
    if (gainSlider_ != nullptr && gainSlider_->isVisible() && !gainSlider_->getBounds().isEmpty())
        meterArea = gainSlider_->getBounds();
    else if (levelMeter_.isVisible() && !levelMeter_.getBounds().isEmpty())
        meterArea = levelMeter_.getBounds();
    else
        return;

    // Staging only trims, so applied is normally negative (amber); a cooler hue
    // covers the rare non-negative case.
    const auto colour = *applied < -0.05f ? ActiveTheme::getColour(ActiveTheme::STATUS_WARNING)
                                          : ActiveTheme::getColour(ActiveTheme::ACCENT_INFO);
    auto r = meterArea.toFloat().expanded(1.0f);
    g.setColour(colour.withAlpha(0.16f));
    g.fillRoundedRectangle(r, 2.0f);
    g.setColour(colour.withAlpha(0.95f));
    g.drawRoundedRectangle(r, 2.0f, 1.5f);
}

void DeviceSlotComponent::paintContent(juce::Graphics& g, juce::Rectangle<int> contentArea) {
    const auto stepRecording = getSequencerDeviceHeaderState(traits_, customUI_).stepRecording;

    const DeviceSlotContentPaintState state{
        .traits = traits_,
        .loadState = device_.loadState,
        .collapsed = collapsed_,
        .bypassed = isBypassed(),
        .internalDevice = isInternalDevice(),
        .hasCustomUI = customUI_.hasAnyUI(),
        .stepRecording = stepRecording,
        .deviceName = device_.name.isNotEmpty() ? device_.name : device_.pluginId};
    const auto subtitle = deviceSlotSubtitle(state);
    if (subtitle.text.isEmpty() && daw::audio::internalPluginHasTag(device_.pluginId, "sidechain"))
        setHeaderSubtitle(curveTriggerText(nodePath_, 0));
    else
        setHeaderSubtitle(subtitle.text, subtitle.colour);
    paintDeviceSlotContent(g, contentArea, state, 0, paginationRowHeight(), 0);
    if (faustUI_ != nullptr && paramGrid_ != nullptr && paramGrid_->isVisible())
        faustUI_->paintWatermark(g, paramGrid_->getBounds().toFloat());
}

int DeviceSlotComponent::paginationRowHeight() const {
    // 0 when the grid fits one page: it reserves no row then, so the painter
    // has nothing to rule off.
    return paramGrid_ != nullptr && paramGrid_->showsOwnPagination() ? PAGINATION_HEIGHT : 0;
}

int DeviceSlotComponent::faustHeaderHeight() const {
    // Only a compile error takes a strip, over the foot of the body.
    return faustUI_ != nullptr ? faustUI_->errorHeight() : 0;
}

void DeviceSlotComponent::resizedContent(juce::Rectangle<int> contentArea) {
    // A faceplate out in the arrangement is laid out there; its slot shows a note instead.
    const bool lent = faceplateLent();
    auto* activeCustomUI = lent ? nullptr : customUI_.getActiveUI();
    lentNote_.setVisible(false);
    auto* compiledPanelComponent =
        compiledPanel_ != nullptr ? &compiledPanel_->component() : nullptr;
    // Chord-track devices emit no audio yet, so they show no output meter.
    const auto* slotTrack = magda::TrackManager::getInstance().getTrack(nodePath_.trackId);
    const bool onChordTrack = slotTrack && slotTrack->type == magda::TrackType::Chord;
    // The base hands the strip over before this pass, but not when there is none.
    if (getShellStripWidth() == 0)
        sideStripArea_ = {};
    if (getShellLeadingWidth() == 0)
        sidebarArea_ = contentArea.removeFromLeft(sidebarWidth());
    if (collapsed_) {
        layoutHeaderControls({});
        voiceModeChoice_.setVisible(false);
    }
    layoutSidebar(sidebarArea_);

    if (!prepareDeviceSlotContentFrame(
            contentArea, traits_, device_, collapsed_, isInternalDevice(),
            {.levelMeter = &levelMeter_,
             .midiNoteStrip = &midiNoteStrip_,
             .gainSlider = gainSlider_.get(),
             .paramGrid = paramGrid_.get(),
             .gainLabel = &gainLabel_,
             .magdaPresetButton = stripsAnalysisChrome() ? nullptr : presetSelector_.get(),
             .activeCustomUI = activeCustomUI,
             .compiledPanel = compiledPanelComponent,
             .faustHeader = faustUI_.get(),
             .faustCustomView = faustCustomView_.get(),
             .faustMeterPanel = faustMeterPanel_.get(),
             .modButton = exposesDeviceModulation() ? modButton_.get() : nullptr,
             .macroButton = exposesDeviceModulation() ? macroButton_.get() : nullptr,
             .uiButton = uiButton_.get(),
             .powerButton = stripsAnalysisChrome() ? nullptr : onButton_.get(),
             .mixKnob = mixKnob_.get()},
            0, 0)) {
        return;
    }
    juce::ignoreUnused(onChordTrack);
    layoutSideStrip(sideStripArea_.withTrimmedTop(getHeaderHeight()));
    if (lent) {
        lentNote_.setBounds(contentArea);
        lentNote_.setVisible(true);
    }

    // (Second header carve + programs combo placement happen in the
    //  `if (!collapsed_)` block above so the dropdown can sit flush right.)
    auto* compiledBodyPanel = compiledPanel_ != nullptr ? &compiledPanel_->component() : nullptr;
    layoutDeviceSlotContentBody(
        contentArea, traits_, isInternalDevice(), customUI_.hasAnyUI(),
        {.faustHeader = faustUI_.get(),
         .faustCustomView = faustCustomView_.get(),
         .faustCustomViewWidth =
             faustCustomView_ != nullptr ? faustCustomView_->getPreferredWidth() : 0,
         .faustCustomViewShown = device_.vizShown,
         .faustMeterPanel = faustMeterPanel_.get(),
         .faustMeterPanelPreferredHeight =
             (faustMeterPanel_ != nullptr && !faustMeterPanel_->isEmpty())
                 ? FaustMeterPanel::kPreferredHeight
                 : 0,
         .compiledPanel = compiledBodyPanel,
         .compiledPanelWidth = faceplateWidth(),
         .compiledPanelBandRows = faceplateBandRows(),
         .compiledPanelStackedFraction = faceplateStackedFraction(),
         .compiledPanelUnderGrid = faceplateUnderGrid(),
         .compiledPanelOverlayOpen = compiledPanel_ == nullptr || compiledPanel_->overlayOpen(),
         .compiledPanelShown = faceplateShown(),
         .paramGridShown = paramsShown(),
         .compiledPanelWantsFullBody = compiledPanel_ != nullptr && compiledPanel_->wantsFullBody(),
         .drumGridUI = customUI_.getDrumGridUI(),
         .activeCustomUI = activeCustomUI,
         .paramGrid = paramGrid_.get()},
        faustHeaderHeight());
    layoutDrumGridChainColumn();
    layoutFaceplateSlotControls();
}

// The pad chain takes the slot's full height inside its frame, and the header stops where it
// starts; a changed header width lays the slot out once more.
void DeviceSlotComponent::layoutDrumGridChainColumn() {
    auto* drumGrid = customUI_.getDrumGridUI();
    int headerRight = 0;
    if (drumGrid != nullptr && drumGrid->isVisible() && !collapsed_) {
        const auto body = drumGrid->getBounds();
        drumGrid->setHeaderInset(body.getY() - 1);
        drumGrid->setBounds(body.withTop(1));
        if (drumGrid->getChainX() < drumGrid->getWidth())
            headerRight = drumGrid->getX() + drumGrid->getChainX();
    }
    if (headerRight != drumGridHeaderRight_) {
        drumGridHeaderRight_ = headerRight;
        resized();
        repaint();
    }
}

void DeviceSlotComponent::resizedHeaderExtra(juce::Rectangle<int>& headerArea) {
    auto controls = headerControls();
    controls.gainLabel = &gainLabel_;
    headerSeparators_ = layoutExpandedDeviceSlotHeader(
        headerArea, traits_, device_, isInternalDevice(), controls, DeviceSlotHeaderMetrics{});
    headerArea = layoutHeaderControls(headerArea);
    constexpr int kPluginNameRoom = 60;
    if (presetSelector_->isVisible())
        headerSeparators_.preset = layoutDeviceSlotHeaderPreset(
            headerArea, *presetSelector_, presetSelector_->getPreferredWidth(),
            isInternalDevice() ? headerArea.getWidth() / 2
                               : headerArea.getWidth() - kPluginNameRoom,
            DeviceSlotHeaderMetrics{});
}

juce::String DeviceSlotComponent::getTooltip() {
    // The name label lets the mouse through, so the slot answers for it.
    const auto& label = getNameLabel();
    if (!label.isVisible() || !label.getBounds().contains(getMouseXYRelative()))
        return {};
    const auto textWidth =
        juce::GlyphArrangement::getStringWidth(label.getFont(), label.getText()) +
        static_cast<float>(label.getBorderSize().getLeftAndRight());
    return textWidth > static_cast<float>(label.getWidth()) ? label.getText() : juce::String();
}

void DeviceSlotComponent::mouseDrag(const juce::MouseEvent& e) {
    if (isSequencerDevice(traits_) &&
        customUI_.handleSequencerPatternExternalDrag(traits_.isPolyStepSequencer,
                                                     exportClipButton_.get(), this, e)) {
        return;
    }

    // Fall through to parent for drag-to-reorder
    NodeComponent::mouseDrag(e);
}

void DeviceSlotComponent::resizedCollapsed(juce::Rectangle<int>& area) {
    for (const auto& control : faceplateSlotControls_) {
        control.component()->setVisible(false);
        if (control.caption != nullptr)
            control.caption->setVisible(false);
    }
    layoutCollapsedDeviceSlotControls(
        area, collapsedMeterArea_, traits_, device_, isInternalDevice(),
        {.levelMeter = stripsAnalysisChrome() ? nullptr : &levelMeter_,
         .midiNoteStrip = &midiNoteStrip_,
         // Learn is expanded-only, but it still has to be handed over so the
         // collapsed pass hides it — otherwise it lingers at its stale header
         // bounds over the collapsed strip.
         .headerControls = {.macroButton = exposesDeviceModulation() ? macroButton_.get() : nullptr,
                            .modButton = exposesDeviceModulation() ? modButton_.get() : nullptr,
                            .aiButton = aiButton_.get(),
                            .learnButton = learnButton_.get(),
                            .sidechainButton = scButton_.get(),
                            .multiOutButton = multiOutButton_.get(),
                            .uiButton = uiButton_.get(),
                            .expandButton = expandToggle_.get(),
                            .deltaButton = deltaButton_.get(),
                            .powerButton = stripsAnalysisChrome() ? nullptr : onButton_.get(),
                            .exportClipButton = exportClipButton_.get(),
                            .randomButton = randomButton_.get(),
                            .stepRecordButton = stepRecordButton_.get(),
                            .midiThruButton = midiThruButton_.get()}},
        BUTTON_SIZE);
}

juce::String DeviceSlotComponent::getCollapsedName() const {
    return drum_grid_slot::getCollapsedName(traits_.isDrumGrid, device_.name,
                                            NodeComponent::getCollapsedName());
}

int DeviceSlotComponent::getModPanelWidth() const {
    return exposesDeviceModulation() && isModPanelLaidOut() ? DEFAULT_PANEL_WIDTH : 0;
}

int DeviceSlotComponent::getParamPanelWidth() const {
    return exposesDeviceModulation() && isParamPanelLaidOut() ? DEFAULT_PANEL_WIDTH : 0;
}

const magda::ModArray* DeviceSlotComponent::getModsData() const {
    if (!exposesDeviceModulation())
        return nullptr;
    if (auto* dev = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
        return &dev->mods;
    }
    return nullptr;
}

const magda::MacroArray* DeviceSlotComponent::getMacrosData() const {
    if (!exposesDeviceModulation())
        return nullptr;
    if (auto* dev = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_)) {
        if (audio::isInternalAnalysisPlugin(dev->pluginId))
            return nullptr;  // analysis devices expose no macros
        return &dev->macros;
    }
    return nullptr;
}

std::vector<std::pair<magda::DeviceId, juce::String>> DeviceSlotComponent::getAvailableDevices()
    const {
    std::vector<std::pair<magda::DeviceId, juce::String>> result = {{device_.id, device_.name}};
    drum_grid_slot::appendAvailableDevices(
        magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_), result);
    return result;
}

std::map<magda::DeviceId, std::vector<juce::String>> DeviceSlotComponent::getDeviceParamNames()
    const {
    std::map<magda::DeviceId, std::vector<juce::String>> result = {
        {device_.id, device_.paramNamesByIndex()}};
    drum_grid_slot::appendDeviceParamNames(
        magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_), result);
    return result;
}

void DeviceSlotComponent::onModTargetChangedInternal(int modIndex, magda::ControlTarget target) {
    setDeviceSlotModTarget(nodePath_, modIndex, target);
    // Note: caller must check SafePointer before calling updateParamModulation()
    // because setControlTarget may trigger notifyTrackDevicesChanged which rebuilds UI
}

void DeviceSlotComponent::onModNameChangedInternal(int modIndex, const juce::String& name) {
    renameDeviceSlotMod(nodePath_, modIndex, name);
}

void DeviceSlotComponent::onModTypeChangedInternal(int modIndex, magda::ModType type) {
    setDeviceSlotModType(nodePath_, modIndex, type);
}

void DeviceSlotComponent::onModWaveformChangedInternal(int modIndex, magda::LFOWaveform waveform) {
    setDeviceSlotModWaveform(nodePath_, modIndex, waveform);
}

void DeviceSlotComponent::onModRateChangedInternal(int modIndex, float rate) {
    setDeviceSlotModRate(nodePath_, modIndex, rate);
}

void DeviceSlotComponent::onModPhaseOffsetChangedInternal(int modIndex, float phaseOffset) {
    setDeviceSlotModPhaseOffset(nodePath_, modIndex, phaseOffset);
}

void DeviceSlotComponent::onModTempoSyncChangedInternal(int modIndex, bool tempoSync) {
    setDeviceSlotModTempoSync(nodePath_, modIndex, tempoSync);
}

void DeviceSlotComponent::onModSyncDivisionChangedInternal(int modIndex,
                                                           magda::SyncDivision division) {
    setDeviceSlotModSyncDivision(nodePath_, modIndex, division);
}

void DeviceSlotComponent::onModTriggerModeChangedInternal(int modIndex,
                                                          magda::LFOTriggerMode mode) {
    setDeviceSlotModTriggerMode(nodePath_, modIndex, mode);
}

void DeviceSlotComponent::onModAudioAttackChangedInternal(int modIndex, float ms) {
    setDeviceSlotModAudioAttack(nodePath_, modIndex, ms);
}

void DeviceSlotComponent::onModAudioReleaseChangedInternal(int modIndex, float ms) {
    setDeviceSlotModAudioRelease(nodePath_, modIndex, ms);
}

void DeviceSlotComponent::onModStartDelayChangedInternal(int modIndex,
                                                         const magda::ChainNoteDelay& delay) {
    magda::TrackManager::getInstance().setModStartDelay(nodePath_, modIndex, delay);
}

void DeviceSlotComponent::onModVelocityDepthChangedInternal(int modIndex, float depth) {
    magda::TrackManager::getInstance().setModVelocityDepth(nodePath_, modIndex, depth);
}

void DeviceSlotComponent::onModVelocityCurveChangedInternal(int modIndex, float curve) {
    magda::TrackManager::getInstance().setModVelocityCurve(nodePath_, modIndex, curve);
}

void DeviceSlotComponent::onModEnvelopeChangedInternal(int modIndex, const magda::ModInfo& mod) {
    setDeviceSlotModEnvelope(nodePath_, modIndex, mod);
}

void DeviceSlotComponent::onModRandomChangedInternal(int modIndex, const magda::ModInfo& mod) {
    setDeviceSlotModRandom(nodePath_, modIndex, mod);
}

void DeviceSlotComponent::onModFollowerChangedInternal(int modIndex, const magda::ModInfo& mod) {
    setDeviceSlotModFollower(nodePath_, modIndex, mod);
}

void DeviceSlotComponent::onModCurveChangedInternal(int /*modIndex*/) {
    notifyDeviceSlotModCurveChanged(nodePath_);
}

void DeviceSlotComponent::onMacroValueChangedInternal(int macroIndex, float value) {
    setDeviceSlotMacroValue(nodePath_, macroIndex, value, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onMacroTargetChangedInternal(int macroIndex,
                                                       magda::ControlTarget target) {
    setDeviceSlotMacroTarget(nodePath_, macroIndex, target, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onMacroNameChangedInternal(int macroIndex, const juce::String& name) {
    renameDeviceSlotMacro(nodePath_, macroIndex, name);
}

void DeviceSlotComponent::onMacroAllLinksClearedInternal(int macroIndex) {
    clearAllDeviceSlotMacroLinks(nodePath_, macroIndex, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onMacroLinkAmountChangedInternal(int macroIndex,
                                                           magda::ControlTarget target,
                                                           float amount) {
    setDeviceSlotMacroLinkAmount(nodePath_, macroIndex, target, amount, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onMacroNewLinkCreatedInternal(int macroIndex, magda::ControlTarget target,
                                                        float amount) {
    createDeviceSlotMacroLink(nodePath_, macroIndex, target, amount, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onMacroLinkRemovedInternal(int macroIndex, magda::ControlTarget target) {
    removeDeviceSlotMacroLink(nodePath_, macroIndex, target, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onMacroLinkBipolarChangedInternal(int macroIndex,
                                                            magda::ControlTarget target,
                                                            bool bipolar) {
    setDeviceSlotMacroLinkBipolar(nodePath_, macroIndex, target, bipolar,
                                  modMacroCommandCallbacks());
}

void DeviceSlotComponent::onModClickedInternal(int modIndex) {
    selectDeviceSlotMod(nodePath_, modIndex);
}

void DeviceSlotComponent::onMacroClickedInternal(int macroIndex) {
    selectDeviceSlotMacro(nodePath_, macroIndex);
}

void DeviceSlotComponent::onModLinkAmountChangedInternal(int modIndex, magda::ControlTarget target,
                                                         float amount) {
    setDeviceSlotModLinkAmount(nodePath_, modIndex, target, amount, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onModLinkEnabledChangedInternal(int modIndex, magda::ControlTarget target,
                                                          bool enabled) {
    setDeviceSlotModLinkEnabled(nodePath_, modIndex, target, enabled, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onModNewLinkCreatedInternal(int modIndex, magda::ControlTarget target,
                                                      float amount) {
    createDeviceSlotModLink(nodePath_, modIndex, target, amount, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onModLinkRemovedInternal(int modIndex, magda::ControlTarget target) {
    removeDeviceSlotModLink(nodePath_, modIndex, target, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onModAllLinksClearedInternal(int modIndex) {
    clearAllDeviceSlotModLinks(nodePath_, modIndex, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onAddModRequestedInternal(int slotIndex, magda::ModType type,
                                                    magda::LFOWaveform waveform,
                                                    const juce::String& extensionType) {
    addDeviceSlotMod(nodePath_, slotIndex, type, waveform, extensionType,
                     modMacroCommandCallbacks());
}

void DeviceSlotComponent::onModRemoveRequestedInternal(int modIndex) {
    removeDeviceSlotMod(nodePath_, modIndex, modMacroCommandCallbacks());
}

void DeviceSlotComponent::onModEnableToggledInternal(int modIndex, bool enabled) {
    setDeviceSlotModEnabled(nodePath_, modIndex, enabled);
}

void DeviceSlotComponent::onModPageAddRequested(int /*itemsToAdd*/) {
    // Page management is now handled entirely in ModsPanelComponent UI
    // No need to modify data model - pages are just UI slots for adding mods
}

void DeviceSlotComponent::onModPageRemoveRequested(int /*itemsToRemove*/) {
    // Page management is now handled entirely in ModsPanelComponent UI
    // No need to modify data model - pages are just UI slots for adding mods
}

void DeviceSlotComponent::onMacroPageAddRequested(int /*itemsToAdd*/) {
    addDeviceSlotMacroPage(nodePath_);
}

void DeviceSlotComponent::onMacroPageRemoveRequested(int /*itemsToRemove*/) {
    removeDeviceSlotMacroPage(nodePath_);
}

void DeviceSlotComponent::updateParameterSlots() {
    // Beside a custom view the grid takes only the columns its controls fill (#3213); a hosted
    // plug-in's grows once its narrow page is full.
    const bool hosted = !isInternalDevice();
    const bool refitted =
        (hosted || faustUI_ != nullptr) &&
        paramGrid_->fitColumnsToControls(device_, hosted || faustCustomView_ != nullptr);
    if (refitted)
        updateParameterPagination();
    updateDeviceSlotParameterSlots(
        device_, nodePath_, *paramGrid_, compiledPanel_.get(), traits_,
        {.reloadParameterSlots = [this]() { updateParameterSlots(); },
         .updateParamModulation = [this]() { updateParamModulation(); }});
    refreshFaustMeterPanel();
    if (refitted) {
        resized();
        if (onDeviceLayoutChanged)
            onDeviceLayoutChanged();
    }
}

void DeviceSlotComponent::refreshFaustMeterPanel() {
    if (device_.meters.empty()) {
        // A patch that declares no bargraph gets no strip, and the grid keeps
        // the whole body. Recompiling one away therefore gives the space back.
        if (faustMeterPanel_ != nullptr) {
            faustMeterPanel_->setMeters({});
            faustMeterPanel_->setVisible(false);
        }
        return;
    }

    if (faustMeterPanel_ == nullptr) {
        faustMeterPanel_ = std::make_unique<FaustMeterPanel>();
        addAndMakeVisible(*faustMeterPanel_);
    }
    faustMeterPanel_->setMeters(device_.meters);
    resized();
}

void DeviceSlotComponent::updateParameterValues() {
    updateDeviceSlotParameterValues(device_, *paramGrid_);
}

void DeviceSlotComponent::updateParameterPagination() {
    updateDeviceSlotParameterPagination(device_, paramGrid_.get());
    refreshPageControls();
}

void DeviceSlotComponent::goToPrevPage() {
    goToPreviousDeviceSlotParameterPage(
        device_, *paramGrid_,
        {.reloadParameterSlots = [this]() { updateParameterSlots(); },
         .updateParamModulation = [this]() { updateParamModulation(); },
         .repaint =
             [this]() {
                 refreshPageControls();
                 repaint();
             }});
    keepParameterPage();
}

void DeviceSlotComponent::keepParameterPage() {
    if (auto* live = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath_))
        live->currentParameterPage = device_.currentParameterPage;
}

void DeviceSlotComponent::goToNextPage() {
    goToNextDeviceSlotParameterPage(device_, *paramGrid_,
                                    {.reloadParameterSlots = [this]() { updateParameterSlots(); },
                                     .updateParamModulation = [this]() { updateParamModulation(); },
                                     .repaint =
                                         [this]() {
                                             refreshPageControls();
                                             repaint();
                                         }});
    keepParameterPage();
}

// ============================================================================
// SelectionManagerListener
// ============================================================================

void DeviceSlotComponent::selectionTypeChanged(magda::SelectionType newType) {
    // Call base class first (handles node deselection)
    NodeComponent::selectionTypeChanged(newType);

    applyDeviceSlotSelectionTypeChange(
        newType, *paramGrid_, {.updateParamModulation = [this]() { updateParamModulation(); }});
}

void DeviceSlotComponent::modSelectionChanged(const magda::ModSelection& selection) {
    applyDeviceSlotModSelectionChange(
        nodePath_, selection, modsPanel_.get(),
        {.updateParamModulation = [this]() { updateParamModulation(); }});
}

void DeviceSlotComponent::macroSelectionChanged(const magda::MacroSelection& selection) {
    applyDeviceSlotMacroSelectionChange(
        nodePath_, selection, macroPanel_.get(),
        {.updateParamModulation = [this]() { updateParamModulation(); }});
}

void DeviceSlotComponent::paramSelectionChanged(const magda::ParamSelection& selection) {
    applyDeviceSlotParamSelectionChange(nodePath_, selection, *paramGrid_,
                                        {.updateModsPanel = [this]() { updateModsPanel(); },
                                         .updateMacroPanel = [this]() { updateMacroPanel(); }});
}

// Controller-indicator refresh is now done by NodeComponent::
// refreshControllerIndicators(), which the base wires up to BindingRegistry,
// ControllerRegistry, and chain-node selection changes.

void DeviceSlotComponent::toggleAnalyzerWindow() {
    toggleDeviceSlotAnalyzerWindow(analyzerWindow_, device_, nodePath_, uiButton_.get());
}

// =============================================================================
// Mouse Handling
// =============================================================================

void DeviceSlotComponent::mouseDown(const juce::MouseEvent& e) {
    // Right-click context menu
    if (e.mods.isPopupMenu()) {
        showContextMenu();
        return;
    }

    NodeComponent::mouseDown(e);
}

void DeviceSlotComponent::showMultiOutMenu() {
    auto safeThis = juce::Component::SafePointer<DeviceSlotComponent>(this);
    showDeviceSlotMultiOutMenu(nodePath_, device_.id, multiOutButton_.get(), [safeThis]() {
        if (safeThis)
            safeThis->showMultiOutMenu();
    });
}

// =============================================================================
// Context Menu
// =============================================================================

void DeviceSlotComponent::showContextMenu() {
    showDeviceSlotContextMenu(*this, nodePath_, onDeviceDeleted);
}

// =============================================================================
// Custom UI for Internal Devices
// =============================================================================

void DeviceSlotComponent::createCustomUI() {
    auto callbacks = makeDeviceSlotInlineUiCallbacks({
        .getNodePath = [this]() { return nodePath_; },
        .onLayoutChanged =
            [this]() {
                // Force this slot to re-lay out its internal body even when the
                // parent chain doesn't change the slot's outer bounds. The EQ's
                // "collapse knobs" toggle, in particular, swaps between curve-only
                // and curve-plus-grid without resizing the slot itself, so JUCE's
                // bounds-based resized() would otherwise stay silent.
                resized();
                if (onDeviceLayoutChanged)
                    onDeviceLayoutChanged();
            },
        .onParamModulationChanged = [this]() { updateParamModulation(); },
        .onUpdateModsPanel = [this]() { updateModsPanel(); },
        .onUpdateMacroPanel = [this]() { updateMacroPanel(); },
        .onShowDeviceModPanel =
            [this]() {
                if (!modPanelVisible_) {
                    modButton_->setToggleState(true, juce::dontSendNotification);
                    modButton_->setActive(true);
                    setModPanelVisible(true);
                }
            },
        .onShowDeviceMacroPanel =
            [this]() {
                if (!paramPanelVisible_) {
                    macroButton_->setToggleState(true, juce::dontSendNotification);
                    macroButton_->setActive(true);
                    setParamPanelVisible(true);
                }
            },
        .onShowAutomationLane = [this](int paramIndex) { showAutomationLaneForParam(paramIndex); },
    });
    callbacks.setMeterSource = [this](std::function<float(int)> source) {
        if (faustMeterPanel_ == nullptr) {
            // The supplier can resolve before the device snapshot has told us
            // there are any meters, so hold it on a panel built empty rather
            // than dropping it and waiting for another refresh.
            faustMeterPanel_ = std::make_unique<FaustMeterPanel>();
            addChildComponent(*faustMeterPanel_);
        }
        faustMeterPanel_->setMeterSource(std::move(source));
    };

    const auto createdKind = createDeviceSlotInlineUi(device_, traits_, nodePath_, *this,
                                                      {.compiledPanel = compiledPanel_,
                                                       .faustUI = faustUI_,
                                                       .faustCustomView = faustCustomView_,
                                                       .customUI = customUI_},
                                                      std::move(callbacks));

    if (createdKind == DeviceSlotInlineUiKind::Custom) {
        updateDeviceSlotInlineUi(device_, compiledPanel_.get(), customUI_);
        applyShownPanels();
        if (customUI_.hasSamplerUI())
            vizToggle_->updateSvgData(BinaryData::iconwaveformboldm_svg,
                                      BinaryData::iconwaveformboldm_svgSize);
    }
    if (faustUI_ != nullptr) {
        faustUI_->setOnIdentityChanged(
            [this](const juce::String& name, const juce::String& credits) {
                faustTitle_ = name;
                getNameLabel().setTooltip(credits);
                applyTitle();
                refreshPresetLabel();
            });
        faustEditButton_ = std::make_unique<magda::SvgButton>(
            "Edit Source", BinaryData::code_blocks_svg, BinaryData::code_blocks_svgSize);
        faustEditButton_->setTooltip("Edit the patch's source");
        faustEditButton_->onClick = [this]() { faustUI_->showCodeEditor(); };
        presetSelector_->setTrailingButton(faustEditButton_.get());
        styleDeviceHeaderButtons();
    }

    const auto expand = [this](juce::Component& part) { toggleFaceplateExpanded(&part); };
    if (auto* sequencer = customUI_.getStepSequencerUI())
        sequencer->onExpandClicked = expand;
    if (auto* sequencer = customUI_.getPolyStepSequencerUI())
        sequencer->onExpandClicked = expand;
    if (auto* sampler = customUI_.getSamplerUI())
        sampler->onExpandClicked = expand;

    applyMidiOnlyDeviceHeaderVisibility(traits_, device_, modButton_.get(), macroButton_.get());
}

void DeviceSlotComponent::detachInlineUiFromLivePlugin() {
    if (compiledPanel_ != nullptr)
        compiledPanel_->bindDevice(nullptr);
    if (faustUI_ != nullptr)
        faustUI_->setDevice(nullptr);
    // The meter supplier holds a reference to the plugin so its pool cannot
    // vanish mid-poll; dropping it here is what lets the plugin go.
    if (faustMeterPanel_ != nullptr)
        faustMeterPanel_->setMeterSource(nullptr);
    customUI_.detachFromLivePlugin();
}

void DeviceSlotComponent::applyTitle() {
    drum_grid_slot::applySlotName(*this, traits_.isDrumGrid,
                                  faustTitle_.isNotEmpty() ? faustTitle_ : device_.name);
}

void DeviceSlotComponent::bindFaustHeader() {
    const bool hadView = faustCustomView_ != nullptr;
    const auto rebound =
        bindDeviceSlotFaustInlineUi(nodePath_, faustUI_.get(), faustCustomView_, *this,
                                    [this](std::function<float(int)> source) {
                                        if (faustMeterPanel_ == nullptr) {
                                            faustMeterPanel_ = std::make_unique<FaustMeterPanel>();
                                            addChildComponent(*faustMeterPanel_);
                                        }
                                        faustMeterPanel_->setMeterSource(std::move(source));
                                    });
    if (!rebound)
        return;
    updateParameterSlots();
    resized();
    // A view widens the slot and brings its sidebar toggles.
    if ((faustCustomView_ != nullptr) != hadView && onDeviceLayoutChanged)
        onDeviceLayoutChanged();
}

void DeviceSlotComponent::refreshInlinePluginBindings() {
    refreshDeviceSlotInlineUiPluginBindings(nodePath_, compiledPanel_.get(), customUI_);
}

void DeviceSlotComponent::setupCustomUILinking() {
    if (compiledPanel_ != nullptr) {
        compiledPanel_->setLinkContextProvider(
            [this]() { return std::optional{resolveCurveLinkContext()}; });
        compiledPanel_->setOnExpandRequested(
            [this](juce::Component& part) { toggleFaceplateExpanded(&part); });
        compiledPanel_->setOnAudition([this](const juce::MidiMessage& message) {
            auto* engine = magda::TrackManager::getInstance().getAudioEngine();
            if (engine != nullptr && nodePath_.isValid())
                engine->audition(nodePath_.trackId, message);
        });
        compiledPanel_->setOnPageRequested([this](int page) {
            if (paramGrid_ != nullptr && paramGrid_->onPageSelected)
                paramGrid_->onPageSelected(page);
            if (compiledPanel_ != nullptr)
                compiledPanel_->updateFromDevice(device_);
        });
    }

    auto sliders = customUI_.getLinkableSliders();
    if (sliders.empty())
        return;

    const auto context = resolveDeviceSlotModulationContext(
        nodePath_, getModsData(), getMacrosData(), selectedModIndex_, selectedMacroIndex_);

    configureDeviceSlotLinkableSliders(
        sliders, device_, nodePath_, context,
        [safeThis = juce::Component::SafePointer(this)](LinkableTextSlider& slider) {
            const auto& self = safeThis;
            if (!self)
                return;

            self->wireSharedModMacroLinkCallbacks(slider, false);
            auto* sliderPtr = &slider;
            slider.onShowAutomationLane = [safeThis, sliderPtr]() {
                const auto& self = safeThis;
                if (!self || sliderPtr == nullptr)
                    return;
                self->showAutomationLaneForParam(sliderPtr->getParamIndex());
            };
        });
}

// =============================================================================
// Dynamic Layout Helpers
// =============================================================================

int DeviceSlotComponent::getVisibleParamCount() const {
    return device_.showsEveryParameter() ? static_cast<int>(device_.parameters.size())
                                         : static_cast<int>(device_.visibleParameters.size());
}

int DeviceSlotComponent::getDynamicSlotWidth() const {
    // Compiled plugins can request a wider host slot via their presentation
    // spec — used by surfaces like the 8-band EQ where the default 8-column
    // grid at PARAM_CELL_WIDTH truncates labels.
    if (traits_.compiledPresentation != nullptr &&
        traits_.compiledPresentation->preferredSlotWidth > 0)
        return traits_.compiledPresentation->preferredSlotWidth -
               (paramsShown() ? 0 : traits_.compiledPresentation->controlsSlotWidth) +
               (device_.vizShown ? traits_.compiledPresentation->vizSlotWidth : 0) -
               (device_.paramsShown ? 0 : traits_.compiledPresentation->leftPanelWidth) -
               (device_.outputShown ? 0 : traits_.compiledPresentation->rightPanelWidth);
    // 64px cells with the grid's 6px gaps and 10px padding: a grid's own columns beside its
    // faceplate or Faust view, else the layout's; a faceplate that takes the whole body keeps them.
    constexpr int kCell = 64;
    const bool ownColumns = hasFaceplate() || faustCustomView_ != nullptr;
    const int columns = ownColumns && paramGrid_ != nullptr && paramGrid_->getCellsPerRow() > 0
                            ? paramGrid_->getCellsPerRow()
                        : paramGrid_ != nullptr ? paramGrid_->getLayout().slotColumns()
                                                : PARAMS_PER_ROW;
    // The debug device's header carries every button, so it gets room for its name too.
    const int debugExtra = traits_.showsAllControls ? 100 : 0;
    return kCell * columns + 6 * (columns - 1) + 2 * 10 + debugExtra;
}

// =============================================================================
// Sidechain Menu
// =============================================================================

void DeviceSlotComponent::showSidechainMenu() {
    auto safeThis = juce::Component::SafePointer(this);
    const auto sourceChanged = [safeThis]() {
        if (safeThis == nullptr)
            return;

        if (auto* dev =
                magda::TrackManager::getInstance().getDeviceInChainByPath(safeThis->nodePath_)) {
            safeThis->device_.sidechain = dev->sidechain;
        }
        safeThis->updateScButtonState();
        safeThis->repaint();
    };
    // A device moved by its own curve chooses what starts it, as its modulator does.
    if (daw::audio::internalPluginHasTag(device_.pluginId, "sidechain"))
        showCurveTriggerMenu(nodePath_, 0, sourceChanged);
    else
        showDeviceSlotSidechainPanel(device_, nodePath_, scButton_.get(), sourceChanged);
}

void DeviceSlotComponent::updateScButtonState() {
    updateDeviceSlotSidechainButtonState(scButton_.get(), device_.sidechain);
}

bool DeviceSlotComponent::hasWrapperMixPair() const {
    return magda::daw::ui::hasWrapperMixPair(device_);
}

double DeviceSlotComponent::currentMixPosition() const {
    return magda::daw::ui::currentMixPosition(device_);
}

void DeviceSlotComponent::syncMixKnobFromDevice() {
    if (mixKnob_ != nullptr && nativeMixSlot() >= 0)
        mixKnob_->setValue(nativeMixPosition(), juce::dontSendNotification);
    else
        syncDeviceSlotMixKnobFromDevice(mixKnob_.get(), device_);
}

}  // namespace magda::daw::ui
