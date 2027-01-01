// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

// Full component regression check. Run with run_chain_interaction_check.py.
#include <algorithm>
#include <array>
#include <functional>
#include <iostream>
#include <map>
#include <numeric>
#include <stdexcept>
#include <typeinfo>

#include "../DeviceTestBlock.hpp"
#include "../TestDeviceMidiBuffer.hpp"
#include "audio/AudioThumbnailManager.hpp"
#include "audio/plugins/FaustPlugin.hpp"
#include "audio/plugins/compiled/MagdaFilterCompiledPlugin.hpp"
#include "audio/plugins/compiled/MagdaPianoforteCompiledPlugin.hpp"
#include "core/AppPaths.hpp"
#include "core/ClipManager.hpp"
#include "core/Config.hpp"
#include "core/ModulatorEngine.hpp"
#include "core/PresetManager.hpp"
#include "core/ProcessExit.hpp"
#include "core/StringTable.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "devices/keys/KeysModel.hpp"
#include "ui/components/chain/ChainPanel.hpp"
#include "ui/components/chain/DeviceSlotComponent.hpp"
#include "ui/components/chain/RackComponent.hpp"
#include "ui/components/chain/compiled/CompiledEqBandLayout.hpp"
#include "ui/components/chain/compiled/CompiledEqCurveView.hpp"
#include "ui/components/chain/compiled/CompiledFilterCurveView.hpp"
#include "ui/components/chain/compiled/CompiledMultibandBandLayout.hpp"
#include "ui/components/chain/custom_ui/FMUI.hpp"
#include "ui/components/chain/custom_ui/FaustMeterPanel.hpp"
#include "ui/components/chain/custom_ui/FaustUI.hpp"
#include "ui/components/chain/custom_ui/HaloUI.hpp"
#include "ui/components/chain/custom_ui/ImpulseResponseUI.hpp"
#include "ui/components/chain/custom_ui/MateriaUI.hpp"
#include "ui/components/chain/custom_ui/NimbusUI.hpp"
#include "ui/components/chain/custom_ui/PianoKeyboardPanel.hpp"
#include "ui/components/chain/custom_ui/PolyStepSequencerUI.hpp"
#include "ui/components/chain/custom_ui/PolySynthUI.hpp"
#include "ui/components/chain/custom_ui/SamplerUI.hpp"
#include "ui/components/chain/custom_ui/SpectralFxUI.hpp"
#include "ui/components/chain/custom_ui/StepSequencerUI.hpp"
#include "ui/components/chain/custom_ui/StruckInstrumentUI.hpp"
#include "ui/components/chain/layout/CompiledFaustDeviceLayout.hpp"
#include "ui/components/chain/layout/FaceplateBelowGeometry.hpp"
#include "ui/components/chain/layout/FaustDeviceLayout.hpp"
#include "ui/components/chain/layout/StandardDeviceLayout.hpp"
#include "ui/components/chain/modulation/LFOCurveEditorWindow.hpp"
#include "ui/components/chain/modulation/MacroEditorPanel.hpp"
#include "ui/components/chain/modulation/MacroPanelComponent.hpp"
#include "ui/components/chain/modulation/ModsPanelComponent.hpp"
#include "ui/components/chain/modulation/ModulatorEditorPanel.hpp"
#include "ui/components/chain/params/ParamControlStyle.hpp"
#include "ui/components/chain/params/ParamHostComponent.hpp"
#include "ui/components/chain/slot/DevicePresetMenu.hpp"
#include "ui/components/chain/slot/DeviceSlotContentLayout.hpp"
#include "ui/components/chain/slot/DeviceSlotSelectionHandling.hpp"
#include "ui/components/chain/slot/ExternalInsertLayout.hpp"
#include "ui/components/chord/ChordBlockComponent.hpp"
#include "ui/components/common/BarsBeatsTicksLabel.hpp"
#include "ui/components/common/EditToolPalette.hpp"
#include "ui/components/common/MidiActivityLed.hpp"
#include "ui/components/common/SegmentedChoice.hpp"
#include "ui/components/mixer/LevelMeter.hpp"
#include "ui/components/mixer/RoutingSelector.hpp"
#include "ui/components/pianoroll/NoteComponent.hpp"
#include "ui/components/tracks/TrackHeadersPanel.hpp"
#include "ui/dialogs/ExportAudioDialog.hpp"
#include "ui/dialogs/ExportMidiDialog.hpp"
#include "ui/dialogs/GainStagingDialog.hpp"
#include "ui/dialogs/ParameterConfigDialog.hpp"
#include "ui/dialogs/settings/SettingsSections.hpp"
#include "ui/panels/BottomPanel.hpp"
#include "ui/panels/content/AIChatConsoleContent.hpp"
#include "ui/panels/content/AutomationClipEditorContent.hpp"
#include "ui/panels/content/ChordPanelContent.hpp"
#include "ui/panels/content/DrumGridClipContent.hpp"
#include "ui/panels/content/MediaExplorerContent.hpp"
#include "ui/panels/content/PianoRollContent.hpp"
#include "ui/panels/content/PluginBrowserContent.hpp"
#include "ui/panels/content/PostFxPanelContent.hpp"
#include "ui/panels/content/TrackChainContent.hpp"
#include "ui/panels/content/VersionsContent.hpp"
#include "ui/panels/content/WaveformEditorContent.hpp"
#include "ui/panels/content/inspector/AutomationClipInspector.hpp"
#include "ui/panels/content/inspector/AutomationPointInspector.hpp"
#include "ui/panels/content/inspector/ClipInspector.hpp"
#include "ui/panels/content/inspector/InspectorContainer.hpp"
#include "ui/panels/content/inspector/MasterInspectorView.hpp"
#include "ui/panels/content/inspector/NoteInspector.hpp"
#include "ui/panels/content/inspector/TrackInspector.hpp"
#include "ui/state/ExpandedFaceplate.hpp"
#include "ui/themes/FontManager.hpp"
#include "ui/views/ExpandedFaceplateHost.hpp"
#include "ui/views/MainView.hpp"
#include "ui/views/MixerView.hpp"
#include "ui/views/SessionView.hpp"

using namespace magda;
using namespace magda::daw::ui;
namespace {
void check(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
void click(juce::Component& node, float y = 8, int modifiers = 0, int count = 1) {
    const auto now = juce::Time::getCurrentTime();
    const juce::MouseEvent event(
        juce::Desktop::getInstance().getMainMouseSource(), {50, y},
        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier | modifiers), 1, 0, 0, 0, 0,
        &node, &node, now, {50, y}, now, count, false);
    node.mouseDown(event);
    node.mouseUp(event);
}
juce::Button& button(juce::Component& node, const juce::String& name) {
    for (auto* child : node.getChildren())
        if (auto* candidate = dynamic_cast<juce::Button*>(child))
            if (candidate->getComponentID() == name || candidate->getButtonText() == name)
                return *candidate;
    throw std::runtime_error("missing explicit layout button");
}
void press(juce::Button& target) {
    check(target.isVisible() && !target.getBounds().isEmpty(), "layout button is not reachable");
    check(target.getParentComponent()->getComponentAt(target.getBounds().getCentre()) == &target,
          "layout button is obscured by another component");
    if (target.getClickingTogglesState())
        target.setToggleState(!target.getToggleState(), juce::dontSendNotification);
    target.onClick();
}
template <typename UI> UI* findUI(juce::Component& root) {
    for (auto* child : root.getChildren()) {
        if (auto* found = dynamic_cast<UI*>(child))
            return found;
        if (auto* nested = findUI<UI>(*child))
            return nested;
    }
    return nullptr;
}
// Writes what the component paints to MAGDA_UI_SNAPSHOTS, when set, for a look by eye.
void snapshot(juce::Component& component, const juce::String& name) {
    const auto folder = juce::SystemStats::getEnvironmentVariable("MAGDA_UI_SNAPSHOTS", {});
    if (folder.isEmpty())
        return;
    static int count = 0;
    juce::FileOutputStream out(
        juce::File(folder).getChildFile(name + juce::String(++count).paddedLeft('0', 2) + ".png"));
    juce::PNGImageFormat().writeImageToStream(
        component.createComponentSnapshot(component.getLocalBounds(), true, 2.0f), out);
}
int visibleValuesWithHelp(juce::Component& parent) {
    int values = 0;
    for (auto* child : parent.getChildren()) {
        if (auto* value = dynamic_cast<LinkableTextSlider*>(child)) {
            // A hidden slider backs a choice, which has its own help.
            if (value->isVisible()) {
                check(value->getTooltip().isNotEmpty(), "a faceplate value has no help text");
                ++values;
            }
        } else {
            values += visibleValuesWithHelp(*child);
        }
    }
    return values;
}
/// Every value a device faceplate shows has help for the info line (#3650).
template <typename Faceplate, typename... Args> void checkHelpText(Args&&... args) {
    Faceplate faceplate(std::forward<Args>(args)...);
    faceplate.setSize(960, 320);
    int values = visibleValuesWithHelp(faceplate);
    // A choice can be the faceplate's tabs, each with values of its own.
    for (auto* child : faceplate.getChildren())
        if (auto* choice = dynamic_cast<SegmentedChoice*>(child); choice && choice->onChange)
            for (int option = 0; option < 4; ++option) {
                choice->onChange(option);
                values += visibleValuesWithHelp(faceplate);
            }
    check(values > 0, "a faceplate shows no values");
}
/// Lists the controls under @p parent, hidden ones too, that have no help. Returns how many have
/// it.
int controlsWithHelp(juce::Component& parent, juce::StringArray& missing) {
    int found = 0;
    for (auto* child : parent.getChildren()) {
        if (dynamic_cast<juce::ScrollBar*>(child))
            continue;
        const auto* beats = dynamic_cast<BarsBeatsTicksLabel*>(child);
        const bool control =
            beats || dynamic_cast<DraggableValueLabel*>(child) ||
            dynamic_cast<TextSlider*>(child) || dynamic_cast<RoutingSelector*>(child) ||
            dynamic_cast<SegmentedChoice*>(child) || dynamic_cast<juce::Button*>(child) ||
            dynamic_cast<juce::ComboBox*>(child);
        if (!control) {
            found += controlsWithHelp(*child, missing);
            continue;
        }
        // A button that takes no clicks is an icon.
        bool clicks = false, childClicks = false;
        child->getInterceptsMouseClicks(clicks, childClicks);
        if (!clicks && !childClicks)
            continue;
        auto* client = dynamic_cast<juce::TooltipClient*>(child);
        const auto help = beats               ? (beats->tooltip ? beats->tooltip() : juce::String())
                          : client != nullptr ? client->getTooltip()
                                              : juce::String();
        if (help.isNotEmpty())
            ++found;
        else
            missing.add(juce::String(typeid(*child).name()) + " '" + child->getName() + "' in " +
                        typeid(parent).name());
    }
    return found;
}
/// Every control of @p root has help for the info line (#3650). Adds those without to @p missing.
void checkControlsHaveHelp(juce::Component& root, juce::StringArray& missing) {
    const int found = controlsWithHelp(root, missing);
    check(found > 0, "a view shows no controls");
}
template <typename View> void checkViewHelp(juce::StringArray& missing) {
    View view;
    view.setSize(300, 900);
    checkControlsHaveHelp(view, missing);
}
/// How many components under @p parent have help. Fails on a text key that en.json doesn't have.
int helpTexts(juce::Component& parent) {
    int found = 0;
    for (auto* child : parent.getChildren()) {
        if (auto* client = dynamic_cast<juce::TooltipClient*>(child)) {
            const auto help = client->getTooltip();
            check(!help.endsWith(".tooltip"), "a help text key is missing from en.json");
            found += help.isNotEmpty() ? 1 : 0;
        }
        found += helpTexts(*child);
    }
    return found;
}
/// Settings and dialogs give help only where the label isn't enough, so not every control has it.
void checkDialogsHaveHelp() {
    // The check runs from a temporary folder, so it loads the texts from the source tree.
    const auto tests = juce::File(__FILE__).getParentDirectory().getParentDirectory();
    check(StringTable::getInstance().load(tests.getSiblingFile("lang").getChildFile("en.json")),
          "the English texts are not loaded");
    std::vector<std::unique_ptr<SettingsSection>> sections;
    // The rest need more of the app: an audio engine, the command manager, or for Controllers and
    // Connections the functions in magda_daw_main.cpp, which this check replaces.
    for (auto& section : createPreferencesSections(nullptr, nullptr))
        if (section->getId() != SettingsSectionId::Shortcuts)
            sections.push_back(std::move(section));
    sections.push_back(createPluginsSection());
    sections.push_back(createAISection());
    for (auto& section : sections) {
        int found = 0;
        for (const auto& tab : section->getTabs()) {
            found += helpTexts(*tab.component);
            if (tab.toolbar != nullptr)
                found += helpTexts(*tab.toolbar);
        }
        if (found == 0)
            std::cerr << "no help text: settings " << section->getTitle() << "\n";
        check(found > 0, "a settings section has no help text");
    }
    ExportAudioDialog audio;
    ExportMidiDialog midi;
    GainStagingDialog gainStaging(-6.0f, false);
    ParameterConfigDialog parameters("Test plugin");
    for (juce::Component* dialog :
         {static_cast<juce::Component*>(&audio), static_cast<juce::Component*>(&midi),
          static_cast<juce::Component*>(&gainStaging), static_cast<juce::Component*>(&parameters)})
        check(helpTexts(*dialog) > 0, "a dialog has no help text");
}
// A chord in the scale popup plays while it is pressed.
void checkScalePopupPlaysChords() {
    const auto& scale = music::getAllScalesWithChordsCached().front();
    ScaleChordsPopup popup(scale);
    size_t notes = 0;
    int released = 0;
    popup.onChordPressed = [&](const music::Chord& chord) { notes = chord.notes.size(); };
    popup.onChordReleased = [&] { ++released; };
    click(*popup.getChildComponent(0));
    check(notes == scale.chords.front().notes.size() && notes > 0,
          "a click in the scale popup didn't play the chord");
    check(released == 1, "the chord didn't stop when the click ended");
}
// Presses the panel's Save Preset and answers its dialog; the preset lands in the test's folder.
void checkCurvePresetSaves() {
    check(paths::presetsDirOverriddenByEnv() && paths::dataDirOverriddenByEnv(),
          "the check would write to the user's presets");
    ModInfo mod;
    mod.waveform = LFOWaveform::Custom;
    mod.curvePoints = {{0.0f, 0.25f}, {0.4f, 0.75f}, {1.0f, 0.25f}};
    ModulatorEditorPanel panel;
    panel.setSize(300, 900);
    panel.setSelectedModIndex(0);
    panel.setModInfo(mod, &mod, [&mod] { return &mod; });

    auto* combo = findUI<CurvePresetCombo>(panel);
    check(combo != nullptr && combo->getSelectedId() == 0, "an edited curve shows a preset");
    juce::Button* save = nullptr;
    for (auto* child : combo->getParentComponent()->getChildren())
        if (child->getName() == "Save Preset")
            save = dynamic_cast<juce::Button*>(child);
    check(save != nullptr && save->isVisible(), "the curve panel has no Save Preset button");
    save->onClick();

    auto* dialog = dynamic_cast<juce::AlertWindow*>(juce::Component::getCurrentlyModalComponent());
    check(dialog != nullptr, "Save Preset opens no dialog");
    dialog->getTextEditor("name")->setText("Bump");
    dialog->getTextEditor("category")->setText(" Check / ");
    dialog->exitModalState(1);
    // The dialog's answer arrives as a message.
    for (int i = 0; i < 500 && combo->getText() != "Check/Bump"; ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);

    std::vector<CurvePointData> saved;
    check(PresetManager::getInstance().loadCurvePreset("Check/Bump", saved) && saved.size() == 3 &&
              saved[1].phase == 0.4f,
          "Save Preset didn't save the curve");
    check(combo->getText() == "Check/Bump", "the panel doesn't show the saved preset");

    combo->loadFactoryPreset(CurvePreset::Sine);
    check(combo->getText() == "Sine", "the panel doesn't show the loaded factory preset");
    combo->setText("Check/Bump", juce::sendNotificationSync);
    check(mod.curvePoints.size() == 3 && combo->getText() == "Check/Bump",
          "the panel doesn't load a saved preset");
}
void unchanged(NodeComponent& node) {
    check(!node.isCollapsed(), "selection collapsed the node");
    check(!node.isParamPanelVisible(), "selection opened the controller panel");
    check(!node.isModPanelVisible(), "selection opened the modulation panel");
}
}  // namespace

int runCheck() {
    juce::ScopedJuceInitialiser_GUI gui;
    // Singleton timers must stop before JUCE tears down its message manager.
    struct Shutdown {
        ~Shutdown() {
            ModulatorEngine::getInstance().shutdown();
            ClipManager::getInstance().shutdown();
            AudioThumbnailManager::getInstance().shutdown();
            FontManager::getInstance().shutdown();
            // Stop JUCE timer producers, then release their queued messages before
            // ScopedJuceInitialiser_GUI destroys the message manager.
            juce::DeletedAtShutdown::deleteAll();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
        }
    } shutdown;
    try {
        checkHelpText<SamplerUI>();
        checkHelpText<PolySynthUI>();
        checkHelpText<StepSequencerUI>();
        checkHelpText<PolyStepSequencerUI>();
        checkHelpText<FMUI>();
        checkHelpText<HaloUI>();
        checkHelpText<MateriaUI>();
        checkHelpText<NimbusUI>();
        checkHelpText<SpectralFxUI>();
        checkHelpText<ImpulseResponseUI>();
        for (const auto* id : {"magda_marimba", "magda_djembe", "magda_bell"})
            checkHelpText<StruckInstrumentUI>(juce::String(id));
        for (const auto& descriptor : devices::keys::descriptors())
            check(!descriptor.tooltip.empty(), "a Keys parameter has no help text");

        auto& tracks = TrackManager::getInstance();
        auto& selection = SelectionManager::getInstance();
        const auto track = tracks.createTrack("Chain interaction regression");
        juce::StringArray missing;
        checkViewHelp<TrackInspector>(missing);
        checkViewHelp<MasterInspectorView>(missing);
        checkViewHelp<ClipInspector>(missing);
        checkViewHelp<NoteInspector>(missing);
        checkViewHelp<AutomationClipInspector>(missing);
        checkViewHelp<AutomationPointInspector>(missing);
        {
            MixerView mixer;
            mixer.setSize(800, 600);
            checkControlsHaveHelp(mixer, missing);
        }
        checkViewHelp<MainView>(missing);
        checkViewHelp<SessionView>(missing);
        checkViewHelp<AIChatConsoleContent>(missing);
        checkViewHelp<ChordPanelContent>(missing);
        checkViewHelp<MediaExplorerContent>(missing);
        checkViewHelp<PluginBrowserContent>(missing);
        checkViewHelp<VersionsContent>(missing);
        checkViewHelp<BottomPanel>(missing);
        checkViewHelp<PianoRollContent>(missing);
        checkViewHelp<DrumGridClipContent>(missing);
        checkViewHelp<WaveformEditorContent>(missing);
        checkViewHelp<ModulatorEditorPanel>(missing);
        checkViewHelp<MacroEditorPanel>(missing);
        {
            MacroPanelComponent macros;
            macros.setMacros(createDefaultMacros());
            checkControlsHaveHelp(macros, missing);
            ModsPanelComponent mods;
            mods.setMods(createDefaultMods());
            checkControlsHaveHelp(mods, missing);
            ModInfo mod;
            LFOCurveEditorContent curve(
                &mod, [] {}, [] {});
            checkControlsHaveHelp(curve, missing);
        }
        for (const auto& control : missing)
            std::cerr << "no help text: " << control << "\n";
        check(missing.isEmpty(), "a control has no help text");
        checkDialogsHaveHelp();
        checkScalePopupPlaysChords();
        checkCurvePresetSaves();
        DeviceInfo model;
        model.name = "Test plugin";
        model.format = PluginFormat::VST3;
        model.loadState = DeviceLoadState::Loaded;
        const auto firstId = tracks.addDeviceToTrack(track, model);
        const auto secondId = tracks.addDeviceToTrack(track, model);
        const auto firstPath = ChainNodePath::topLevelDevice(track, firstId);
        const auto secondPath = ChainNodePath::topLevelDevice(track, secondId);
        const auto rackId = tracks.addRackToTrack(track, "Test rack");
        {
            DeviceSlotComponent first(*tracks.getDeviceInChainByPath(firstPath));
            DeviceSlotComponent second(*tracks.getDeviceInChainByPath(secondPath));
            first.setNodePath(firstPath);
            second.setNodePath(secondPath);
            RackComponent rack(track, *tracks.getRack(track, rackId));
            rack.setSize(0, 0);
            rack.setSize(rack.getPreferredWidth(), rack.getPreferredHeight());
            for (auto* child : rack.getChildren())
                if (child->getName() == "Power")
                    check(child->isVisible() && !child->getBounds().isEmpty(),
                          "rack power lost after an empty layout");
            for (auto* node :
                 {static_cast<NodeComponent*>(&first), static_cast<NodeComponent*>(&second),
                  static_cast<NodeComponent*>(&rack)}) {
                node->setVisible(true);
                node->setSize(500, 350);
            }

            for (auto* node :
                 {static_cast<NodeComponent*>(&first), static_cast<NodeComponent*>(&second),
                  static_cast<NodeComponent*>(&rack), static_cast<NodeComponent*>(&first)}) {
                click(*node);
                check(node->isSelected(), "header failed to select the node");
                unchanged(*node);
                click(*node);
                unchanged(*node);
                click(*node, 100);
                unchanged(*node);
                selection.selectChainNode(node->getNodePath());
                unchanged(*node);
            }

            selection.selectChainNode(firstPath);
            click(second, 8, 0, 2);
            unchanged(second);  // A double-click event cannot collapse an unselected node.
            selection.selectChainNode(firstPath);
            const auto eventTime = juce::Time::getCurrentTime();
            auto& child = button(first, "Macro");
            const juce::MouseEvent childDouble(
                juce::Desktop::getInstance().getMainMouseSource(), {5, 5},
                juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1, 0, 0, 0, 0, &child,
                &child, eventTime, {5, 5}, eventTime, 2, false);
            static_cast<juce::Component&>(first).mouseDown(childDouble);
            first.mouseUp(childDouble);
            unchanged(first);  // Forwarded child double-clicks never fold the device.
            click(second, 8, juce::ModifierKeys::commandModifier);
            unchanged(second);
            click(rack, 8, juce::ModifierKeys::shiftModifier);
            unchanged(rack);

            for (auto* node :
                 {static_cast<NodeComponent*>(&first), static_cast<NodeComponent*>(&rack)}) {
                press(button(*node, "Macro"));
                check(node->isParamPanelVisible(), "explicit controller button did not open panel");
                selection.selectChainNode(secondPath);
                selection.selectChainNode(node->getNodePath());
                check(node->isParamPanelVisible(), "selection changed the open panel state");
                press(button(*node, "Macro"));
                unchanged(*node);
                press(button(*node, "Mod"));
                check(node->isModPanelVisible(), "explicit modulation button did not open panel");
                selection.selectChainNode(secondPath);
                selection.selectChainNode(node->getNodePath());
                check(node->isModPanelVisible(), "selection changed the open modulation panel");
                press(button(*node, "Mod"));
                unchanged(*node);
                click(*node, 8, juce::ModifierKeys::shiftModifier, 2);
                unchanged(*node);
                selection.selectChainNode(node->getNodePath());
                const auto selected = selection.getSelectedChainNode();
                click(*node, 8, 0, 2);
                check(node->isCollapsed(), "double-click did not collapse node");
                check(selection.getSelectedChainNode() == selected,
                      "double-click changed selection");
                click(*node);
                check(node->isCollapsed(), "selection expanded collapsed node");
                check(!node->isParamPanelVisible(), "collapsed selection opened panel");
                click(*node, 8, 0, 2);
                unchanged(*node);
            }
            {
                // With the chain list hidden, the header is too narrow for its toggles (#3792).
                // A fresh rack: a closed panel holds its width until its fade ends.
                RackComponent narrow(track, *tracks.getRack(track, rackId));
                narrow.setVisible(true);
                const std::array names{"Macro", "Mod", "ChainList", "Chain"};
                const auto checkFitted = [&] {
                    narrow.setSize(narrow.getPreferredWidth(), 350);
                    snapshot(narrow, "rack");
                    for (std::size_t i = 0; i < names.size(); ++i)
                        for (std::size_t j = i + 1; j < names.size(); ++j)
                            check(!button(narrow, names[i])
                                       .getBounds()
                                       .intersects(button(narrow, names[j]).getBounds()),
                                  "rack toggles overlap with the chain list hidden");
                };
                checkFitted();
                press(button(narrow, "ChainList"));
                checkFitted();
                check(narrow.getWidth() < 150, "the rack did not narrow with its chain list");
                press(button(narrow, "Chain"));
                checkFitted();
                press(button(narrow, "Macro"));
                checkFitted();
                press(button(narrow, "Mod"));
                checkFitted();
                press(button(narrow, "Chain"));
                press(button(narrow, "ChainList"));
                checkFitted();
                press(button(narrow, "Macro"));
                press(button(narrow, "Mod"));
            }
            {
                // At the side panel's narrowest the filters still share one row evenly (#3799).
                MediaExplorerContent browser;
                browser.setVisible(true);
                for (const int width : {200, 240, 420, 700}) {
                    browser.setSize(width, 500);
                    snapshot(browser, "media");
                    const std::array filters{button(browser, "Audio").getBounds(),
                                             button(browser, "MIDI").getBounds(),
                                             button(browser, "Progressions").getBounds(),
                                             button(browser, "Presets").getBounds()};
                    const int pitch = filters[1].getCentreX() - filters[0].getCentreX();
                    for (std::size_t i = 0; i < filters.size(); ++i) {
                        check(filters[i].getWidth() == 22 && filters[i].getHeight() >= 20,
                              "a media filter is squashed");
                        check(i == 0 ||
                                  filters[i].getCentreX() - filters[i - 1].getCentreX() == pitch,
                              "media filters are not evenly spaced");
                    }
                }
            }
            // Parameter identity must survive offset indices, custom ordering and pages.
            ParamHostComponent grid(std::make_unique<StandardDeviceLayout>());
            DeviceInfo parameterModel;
            // Internal, so an empty selection shows every parameter (#3218).
            parameterModel.format = PluginFormat::Internal;
            for (int index = 2; index < 42; ++index) {
                ParameterInfo parameter;
                parameter.paramIndex = index;
                parameter.name = "Parameter " + juce::String(index);
                parameterModel.parameters.push_back(parameter);
            }
            auto selectCell = [&](int cell) {
                const int parameter = grid.getSlot(cell)->getParamIndex();
                applyDeviceSlotParamSelectionChange(firstPath, {firstPath, parameter}, grid, {});
                for (int i = 0; i < grid.getSlotCount(); ++i)
                    check(grid.getSlot(i)->isSelected() == (i == cell),
                          "parameter selection highlighted the wrong grid cell");
            };
            grid.updateParameterSlots(parameterModel, 0, {});
            selectCell(0);  // Parameter 2 is cell 0, not cell 2.
            selectCell(3);
            parameterModel.visibleParameters = {8, 2, 6, 4};
            grid.updateParameterSlots(parameterModel, 0, {});
            selectCell(0);
            selectCell(1);
            applyDeviceSlotParamSelectionChange(firstPath, {secondPath, 2}, grid, {});
            for (int i = 0; i < grid.getSlotCount(); ++i)
                check(!grid.getSlot(i)->isSelected(), "selection leaked between devices");
            parameterModel.visibleParameters.clear();
            grid.updateParameterSlots(parameterModel, 1, {});
            selectCell(0);
            selectCell(7);
            applyDeviceSlotParamSelectionChange(firstPath, {}, grid, {});
            for (int i = 0; i < grid.getSlotCount(); ++i)
                check(!grid.getSlot(i)->isSelected(), "cleared selection left a cell highlighted");

            // As many rows as the body holds, up to 4 in Text and 3 in Knobs (#3201).
            const bool knobs = resolveControlStyle() == ParamControlStyle::Knobs;
            const auto pagesCoverEveryParameter = [&] {
                return grid.getLayout().totalPages(parameterModel) * grid.getSlotCount() >=
                       static_cast<int>(parameterModel.parameters.size());
            };
            const auto layOutAt = [&grid](int height) {
                grid.setSize(560, height);
                const juce::Font font{juce::FontOptions{}};
                grid.layoutContent(font, font);
            };
            layOutAt(320);
            check(grid.getRowCount() == (knobs ? 3 : 4), "tall plug-in grid lost a row");
            check(pagesCoverEveryParameter(), "full plug-in grid pages missed parameters");
            layOutAt(168);
            check(grid.getRowCount() == (knobs ? 2 : 3),
                  "200px device grid kept rows it can't fit");
            check(pagesCoverEveryParameter(), "short plug-in grid pages missed parameters");
            layOutAt(320);
            check(grid.getRowCount() == (knobs ? 3 : 4),
                  "plug-in grid did not return to full rows");
        }
        {
            // A faceplate reads its links afresh: a chain rebuild frees the arrays a
            // kept context named, and the drop that causes it updates the faceplate.
            const auto filterPath = ChainNodePath::topLevelDevice(track, 1000);
            DeviceInfo filter;
            filter.id = 1000;
            filter.pluginId = magda::daw::audio::compiled::MagdaFilterCompiledPlugin::xmlTypeName;
            auto mods = std::make_unique<ModArray>(1);
            (*mods)[0].links.push_back({ControlTarget::pluginParam(filterPath, 0), 0.5f});
            int resolved = 0;
            CompiledFilterCurveView faceplate(filter.pluginId);
            faceplate.setLinkContextProvider([&]() {
                ++resolved;
                ParamLinkContext context;
                context.deviceId = filter.id;
                context.devicePath = filterPath;
                context.deviceMods = mods.get();
                return std::optional{context};
            });
            faceplate.updateFromDevice(filter);
            faceplate.updateFromDevice(filter);
            mods = std::make_unique<ModArray>(*mods);  // The rebuild: old storage freed.
            const int before = resolved;
            faceplate.updateFromDevice(filter);
            check(resolved > before, "the faceplate read its links without resolving them");
        }
        {
            // The Filter faceplate is a handle: across sets cutoff, up sets resonance,
            // scroll sets drive.
            using Filter = magda::daw::audio::compiled::MagdaFilterCompiledPlugin;
            CompiledFilterCurveView faceplate(Filter::xmlTypeName);
            faceplate.setSize(600, 240);
            std::map<int, float> written;
            faceplate.setOnParameterChanged([&](int slot, float value) { written[slot] = value; });
            bool takesClicks = false;
            bool childrenTakeClicks = false;
            faceplate.getInterceptsMouseClicks(takesClicks, childrenTakeClicks);
            check(takesClicks, "an interactive faceplate ignores the mouse");
            const auto event = [&](juce::Point<float> at, juce::Point<float> downAt) {
                return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at, {},
                                        0.0f, 0.0f, 0.0f, 0.0f, 0.0f, &faceplate, &faceplate,
                                        juce::Time::getCurrentTime(), downAt,
                                        juce::Time::getCurrentTime(), 1, false);
            };
            const juce::Point<float> start{200.0f, 150.0f};
            faceplate.mouseDown(event(start, start));
            const float lowCutoff = written[Filter::kCutoffSlot];
            const float startResonance = written[Filter::kResonanceSlot];
            faceplate.mouseDrag(event({400.0f, 90.0f}, start));
            faceplate.mouseUp(event({400.0f, 90.0f}, start));
            check(written[Filter::kCutoffSlot] > lowCutoff, "dragging right did not raise cutoff");
            check(written[Filter::kResonanceSlot] > startResonance,
                  "dragging up did not raise resonance");
            juce::MouseWheelDetails wheel{};
            wheel.deltaY = 0.5f;
            faceplate.mouseWheelMove(event(start, start), wheel);
            check(written[Filter::kDriveSlot] > 0.0f, "scrolling up did not raise drive");
        }
        {
            // Multiband: one band's ten knobs a page, then the whole-device five.
            using MB = magda::daw::audio::compiled::MagdaMultibandCompiledPlugin;
            const CompiledMultibandBandLayout layout;
            DeviceInfo model;
            for (int index = 0; index < 38; ++index) {
                ParameterInfo parameter;
                parameter.paramIndex = index;
                model.parameters.push_back(parameter);
            }
            const auto slotOf = [&](int cell, int page) {
                return model
                    .parameters[static_cast<size_t>(
                        layout.cellFor(model, cell, page).paramArrayIndex)]
                    .paramIndex;
            };
            check(slotOf(0, 1) == MB::kMidUpperThresholdSlot && slotOf(9, 2) == MB::kHighGainSlot &&
                      slotOf(10, 0) == MB::kAmountSlot && slotOf(14, 2) == MB::kOutputSlot,
                  "a multiband page does not show its band's knobs, then the device's");
            const juce::Rectangle<int> body(0, 0, 1040, 300);
            const auto geometry = MultibandEditorGeometry::of(body);
            for (int cell = 0; cell < layout.cellCount(); ++cell) {
                const auto knob = layout.cellBounds(cell, body, true);
                check((geometry.knobs.contains(knob) || geometry.globals.contains(knob)) &&
                          !knob.intersects(geometry.plot) && !knob.intersects(geometry.tabs),
                      "a multiband knob left the editor and the device column");
            }
        }
        {
            // EQ: one band at a time; each page is a band, and its knobs sit in the editor.
            using Eq = magda::daw::audio::compiled::MagdaEqCompiledPlugin;
            const CompiledEqBandLayout layout;
            DeviceInfo model;
            for (int index = 0; index < Eq::kHostSlotCount; ++index) {
                ParameterInfo parameter;
                parameter.paramIndex = index;
                model.parameters.push_back(parameter);
            }
            const auto slotOf = [&](int cell, int page) {
                return model
                    .parameters[static_cast<size_t>(
                        layout.cellFor(model, cell, page).paramArrayIndex)]
                    .paramIndex;
            };
            check(slotOf(0, 4) == Eq::bandSlot(4, Eq::kBandFreqOffset) &&
                      slotOf(1, 4) == Eq::bandSlot(4, Eq::kBandGainOffset) &&
                      slotOf(2, 4) == Eq::bandSlot(4, Eq::kBandQOffset) &&
                      slotOf(3, 4) == Eq::kOutputSlot,
                  "an EQ page does not show its band's freq, gain and Q, then Output");
            const juce::Rectangle<int> body(0, 0, 900, 420);
            const auto geometry = EqBandEditorGeometry::of(body);
            for (int cell = 0; cell < 4; ++cell) {
                const auto knob = layout.cellBounds(cell, body, true);
                check(geometry.editor.contains(knob) && !knob.intersects(geometry.plot) &&
                          !knob.intersects(geometry.chips) && !knob.intersects(geometry.types) &&
                          !knob.intersects(geometry.slope),
                      "an EQ knob left the band editor");
            }
        }
        {
            // The S on a band's chip solos it, one band at a time, and leaves its switch alone
            // (#3301).
            using Eq = magda::daw::audio::compiled::MagdaEqCompiledPlugin;
            const auto eq = std::make_shared<Eq>();
            CompiledEqCurveView view(Eq::xmlTypeName);
            view.setSize(724, 200);
            view.setCompiledPlugin(eq);
            int written = 0;
            view.setOnParameterChanged([&](int, float) { ++written; });
            auto& curve = *view.expandablePart();
            const auto chips =
                EqBandEditorGeometry::of(view.getLocalBounds()).chips - curve.getPosition();
            const auto clickSolo = [&](int band) {
                const auto at = EqBandEditorGeometry::chipSolo(
                                    EqBandEditorGeometry::chip(chips, band, Eq::kBandCount))
                                    .getCentre();
                const auto now = juce::Time::getCurrentTime();
                curve.mouseDown(juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(),
                                                 at, juce::ModifierKeys::leftButtonModifier, 0.0f,
                                                 0.0f, 0.0f, 0.0f, 0.0f, &curve, &curve, now, at,
                                                 now, 1, false));
            };
            clickSolo(3);
            check(eq->soloBand() == 3, "the S on an EQ chip did not solo its band");
            clickSolo(6);
            check(eq->soloBand() == 6, "soloing another EQ band did not move the solo");
            clickSolo(6);
            check(eq->soloBand() == Eq::kNoSolo, "a second click did not end the EQ solo");
            check(written == 0, "soloing an EQ band changed a parameter");
        }
        {
            // External Insert at the chain's 172 px body: its rows stand clear of each other, and
            // the knobs fit in every control style (#3212).
            const juce::Rectangle<int> body(0, 0, 574, 172);
            const auto geometry = ExternalInsertGeometry::of(body);
            check(geometry.routing.getBottom() < geometry.ccHeader.getY() &&
                      geometry.ccHeader.getBottom() <= geometry.cells[0].getY() &&
                      geometry.cells[0].getBottom() <= geometry.status.getY() &&
                      body.contains(geometry.routing) && body.contains(geometry.status),
                  "the External Insert's rows overlap or leave a 172 px body");
            for (const auto style :
                 {ParamControlStyle::Knobs, ParamControlStyle::Sliders, ParamControlStyle::Text})
                check(geometry.cells[0].getHeight() >= ParamSlotComponent::minimumHeight(style),
                      "an External Insert knob is under its style's minimum at 172 px");
            check(body.contains(geometry.cells.back()),
                  "the External Insert's knob row leaves the body");
            check(ExternalInsertGeometry::pickerWidth(geometry.routing.getWidth(), true) >= 100,
                  "the External Instrument's routing pickers are too narrow for a port name");
        }
        {
            // An External Insert's slot follows its edits and undo, on the page it is showing
            // (#3212).
            DeviceInfo insertModel;
            insertModel.name = "External FX";
            insertModel.pluginId = "insert";
            insertModel.format = PluginFormat::Internal;
            insertModel.loadState = DeviceLoadState::Loaded;
            const auto insertPath =
                ChainNodePath::topLevelDevice(track, tracks.addDeviceToTrack(track, insertModel));
            DeviceSlotComponent slot(*tracks.getDeviceInChainByPath(insertPath));
            slot.setNodePath(insertPath);
            slot.setSize(slot.getPreferredWidth(), 200);

            std::function<int(juce::Component&)> shownKnobs = [&shownKnobs](juce::Component& node) {
                int shown = dynamic_cast<ParamSlotComponent*>(&node) != nullptr && node.isVisible();
                for (auto* child : node.getChildren())
                    shown += shownKnobs(*child);
                return shown;
            };
            std::function<juce::Button*(juce::Component&)> nextPage =
                [&nextPage](juce::Component& node) -> juce::Button* {
                for (auto* child : node.getChildren()) {
                    if (child->getName() == "Next page" &&
                        dynamic_cast<juce::ArrowButton*>(child) != nullptr)
                        return static_cast<juce::Button*>(child);
                    if (auto* found = nextPage(*child))
                        return found;
                }
                return nullptr;
            };
            const auto edit = [&insertPath](std::function<void(DeviceInfo&)> change) {
                UndoManager::getInstance().executeCommand(
                    std::make_unique<EditInsertCommand>(insertPath, "Edit", std::move(change)));
            };

            check(shownKnobs(slot) == 0, "a new External Insert shows a knob");
            edit([](DeviceInfo& device) { insert_cc::addKnob(device); });
            check(shownKnobs(slot) == 1, "an added CC knob did not reach the slot");
            UndoManager::getInstance().undo();
            check(shownKnobs(slot) == 0, "an undone CC knob stayed in the slot");

            edit([](DeviceInfo& device) {
                for (int knob = 0; knob < insert_cc::kKnobsPerPage + 1; ++knob)
                    insert_cc::addKnob(device);
            });
            check(shownKnobs(slot) == insert_cc::kKnobsPerPage,
                  "a full page of knobs did not show");
            auto* next = nextPage(slot);
            check(next != nullptr && next->onClick != nullptr, "two pages of knobs have no arrow");
            next->onClick();
            check(shownKnobs(slot) == 1, "the arrow did not turn to the second page of knobs");
            edit([](DeviceInfo& device) {
                insert_cc::setKnobCc(device, device.insert.ccSlots.back().paramIndex, 74);
            });
            check(shownKnobs(slot) == 1, "editing a knob on the second page left that page");
            UndoManager::getInstance().undo();
            UndoManager::getInstance().undo();
            check(shownKnobs(slot) == 0, "undoing every knob left one in the slot");
        }
        {
            // Multiband: whole-device knobs in a left column, band knobs above the faceplate.
            static constexpr int knobs[] = {0, 1, 2, 3, 4, 6, 9, 7, 10, 8, 11};
            const CompiledFaustDeviceLayout layout(12, 3, false, nullptr, knobs, {}, 0, 5);
            const juce::Rectangle<int> content(0, 0, 504, 300);
            const auto faceplate = FaceplateBelowGeometry::of(content, true, 1).faceplate;
            for (int cell = 0; cell < 5; ++cell)
                check(layout.cellBounds(cell, content, true).getRight() <=
                          FaceplateBelowGeometry::kColumnWidth,
                      "a whole-device knob left the left column");
            for (int cell = 5; cell < 11; ++cell) {
                const auto bounds = layout.cellBounds(cell, content, true);
                check(bounds.getBottom() <= faceplate.getY() && !bounds.intersects(faceplate),
                      "a band knob overlaps the faceplate");
            }
            for (int cell = 5; cell < 10; ++cell)
                check(layout.cellBounds(cell, content, true).getRight() <=
                          layout.cellBounds(cell + 1, content, true).getX(),
                      "the band knobs are not one row, low to high");
        }
        {
            // The Compressor's four choices fit across its faceplate, Autogain as one toggle.
            int strip = 0;
            for (const auto& options :
                 {juce::StringArray{"Clean", "Glue"}, juce::StringArray{"Peak", "RMS"},
                  juce::StringArray{"Pre", "Post"}, juce::StringArray{"Autogain"}})
                strip += SegmentedChoice::preferredWidthFor(options) + 8;
            check(strip - 8 <= 420 - 14, "the Compressor's choices overrun its faceplate");
        }
        {
            // A Faust patch's view stands beside the grid in the 172px body (#3213).
            DeviceInfo patch;
            for (int index = 0; index < 3; ++index) {
                ParameterInfo parameter;
                parameter.paramIndex = index;
                parameter.name = "Control " + juce::String(index);
                patch.parameters.push_back(parameter);
            }
            ParamHostComponent grid(std::make_unique<FaustDeviceLayout>());
            grid.updateParameterSlots(patch, 0, {});
            juce::Component view, meters, errorStrip;
            DeviceSlotTraits traits;
            traits.isFaust = true;
            const juce::Rectangle<int> body(0, 0, 750, 172);
            const auto layOut = [&](bool gridShown, bool viewShown, int meterHeight) {
                layoutDeviceSlotContentBody(body, traits, false, false,
                                            {.faustHeader = &errorStrip,
                                             .faustCustomView = &view,
                                             .faustCustomViewWidth = 176,
                                             .faustCustomViewShown = viewShown,
                                             .faustMeterPanel = &meters,
                                             .faustMeterPanelPreferredHeight = meterHeight,
                                             .paramGridShown = gridShown,
                                             .paramGrid = &grid},
                                            0);
            };
            const int minimumRow = ParamSlotComponent::minimumHeight(resolveControlStyle());

            layOut(true, true, 0);
            check(view.isVisible() && view.getHeight() == 148, "the view lost the body's height");
            check(grid.getRight() <= view.getX(), "the view overlaps the grid");
            check(grid.getSlot(0)->getHeight() >= minimumRow, "the view squeezed the grid's rows");

            layOut(true, true, FaustMeterPanel::kPreferredHeight);
            check(meters.isVisible() && meters.getRight() <= view.getX(),
                  "the meters overlap the view");
            check(grid.getSlot(0)->getHeight() >= minimumRow,
                  "the meters squeezed the grid's rows");

            layOut(false, true, FaustMeterPanel::kPreferredHeight);
            check(!grid.isVisible() && !meters.isVisible(), "the hidden grid left its column");
            check(view.getWidth() == body.getWidth() - 28, "the view alone doesn't take the body");

            layOut(true, false, 0);
            check(!view.isVisible() && grid.getWidth() == body.getWidth(),
                  "the hidden view kept its column");

            // Beside a view the grid narrows to its controls and hides the cells it left.
            check(grid.fitColumnsToControls(patch, true), "the grid didn't fit its controls");
            check(grid.getCellsPerRow() == 2 && grid.getSlotCount() == 4,
                  "three controls are not a 2 x 2");
            check(!grid.getSlot(4)->isVisible(), "a cell outside the fitted grid stayed visible");
            check(grid.fitColumnsToControls(patch, false) && grid.getSlotCount() == 16,
                  "the grid didn't go back to its full width");
        }
        {
            // Pianoforte's faceplate carries each of its controls once: a tab's tiles, or the
            // strip.
            using Piano = daw::audio::compiled::MagdaPianoforteCompiledPlugin;
            const auto piano = std::make_shared<Piano>();
            DeviceInfo model;
            model.name = "Pianoforte";
            model.pluginId = Piano::xmlTypeName;
            model.format = PluginFormat::Internal;
            model.loadState = DeviceLoadState::Loaded;
            model.isInstrument = true;
            for (int i = 0; i < piano->hostSlotCount(); ++i) {
                const auto& slot = piano->hostSlotInfo(i);
                check(piano->parameterInfo(i).tooltip.isNotEmpty(),
                      "a Pianoforte control has no help text");
                ParameterInfo info;
                info.paramIndex = i;
                info.name = slot.name;
                info.unit = slot.unit;
                info.minValue = slot.minValue;
                info.maxValue = slot.maxValue;
                info.defaultValue = info.currentValue = slot.defaultValue;
                info.scale = slot.scale;
                info.choices = slot.choices;
                model.parameters.push_back(info);
            }
            const auto* spec = findCompiledPresentation(model.pluginId);
            check(spec != nullptr, "Pianoforte has no faceplate");
            std::vector<int> shown(spec->knobSlots.begin(), spec->knobSlots.end());
            shown.insert(shown.end(), spec->faceplateSlots.begin(), spec->faceplateSlots.end());
            std::ranges::sort(shown);
            std::vector<int> all(static_cast<size_t>(piano->hostSlotCount()));
            std::iota(all.begin(), all.end(), 0);
            check(shown == all, "a Pianoforte control is missing or shown twice");
            check(piano->hostSlotInfo(spec->faceplateSlots[0]).name == "Octave",
                  "the strip over Pianoforte's keyboard isn't Octave");
            check(piano->hostSlotInfo(spec->knobSlots[0]).name == "Hammer" &&
                      piano->hostSlotInfo(spec->knobSlots[14]).name == "Gain",
                  "Pianoforte's tabs don't follow its slots");

            DeviceSlotComponent slot(model);
            slot.setSize(slot.getPreferredWidth(), 260);
            auto* keyboard = findUI<PianoKeyboardPanel>(slot);
            check(keyboard != nullptr && keyboard->isVisible() && !keyboard->getBounds().isEmpty(),
                  "Pianoforte's keyboard is not shown");

            piano->prepare({.sampleRate = 48000.0, .maximumBlockSize = 512});
            test::DeviceMidiBuffer midi;
            midi.events.push_back({juce::MidiMessage::controllerEvent(1, 64, 64), 0});
            for (const int note : {36, 48, 60, 64, 67, 100})
                midi.events.push_back({juce::MidiMessage::noteOn(1, note, 0.9f), 0});
            juce::AudioBuffer<float> audio(2, 512);
            audio.clear();
            test::DeviceTestBlock block(audio, 512);
            block.context.midiIn = &midi;
            piano->process(block.context);
            keyboard->bindDevice(piano);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(100);
            snapshot(slot, "pianoforte");

            // The mouse plays the keys, one at a time, and works the pedal.
            std::vector<juce::MidiMessage> sent;
            keyboard->setOnAudition([&sent](const auto& message) { sent.push_back(message); });
            const auto mouseAt = [keyboard](juce::Point<float> at) {
                const auto now = juce::Time::getCurrentTime();
                return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at,
                                        juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
                                        1, 0, 0, 0, 0, keyboard, keyboard, now, at, now, 1, false);
            };
            const float whiteKey = (static_cast<float>(keyboard->getWidth()) - 16.0f) / 52.0f;
            const float keysFoot = static_cast<float>(keyboard->getHeight()) - 40.0f;
            const juce::Point<float> middleC{8.0f + 23.5f * whiteKey, keysFoot};
            const juce::Point<float> cSharp{8.0f + 24.0f * whiteKey, keysFoot - 45.0f};
            keyboard->mouseDown(mouseAt(middleC));
            keyboard->mouseDrag(mouseAt(middleC));
            keyboard->mouseDrag(mouseAt(cSharp));
            keyboard->mouseUp(mouseAt(cSharp));
            check(sent.size() == 4 && sent[0].isNoteOn() && sent[0].getNoteNumber() == 60 &&
                      sent[1].isNoteOff() && sent[1].getNoteNumber() == 60 && sent[2].isNoteOn() &&
                      sent[2].getNoteNumber() == 61 && sent[3].isNoteOff() &&
                      sent[3].getNoteNumber() == 61,
                  "a drag over the keys didn't play C then C sharp");

            sent.clear();
            const juce::Point<float> pedal{20.0f,
                                           static_cast<float>(keyboard->getHeight()) - 14.0f};
            keyboard->mouseDown(mouseAt(pedal));
            keyboard->mouseUp(mouseAt(pedal));
            check(sent.size() == 1 && sent[0].isControllerOfType(64) &&
                      sent[0].getControllerValue() == 0,
                  "a click didn't lift the pedal");

            sent.clear();
            keyboard->mouseDown(mouseAt(middleC));
            keyboard->bindDevice(nullptr);
            check(sent.size() == 2 && sent[1].isNoteOff(), "an unbound keyboard left a note on");
            keyboard->mouseUp(mouseAt(middleC));
            keyboard->bindDevice(piano);
            slot.setSize(slot.getPreferredWidth(), 180);
            snapshot(slot, "pianoforte-short");
            // Macros and Mods top the strip on MAGDA's own devices too (#3827).
            slot.setSize(slot.getPreferredWidth(), 200);
            check(button(slot, "Macro").getBounds() == juce::Rectangle<int>(6, 7, 24, 20) &&
                      button(slot, "Mod").getBounds() == juce::Rectangle<int>(6, 31, 24, 20),
                  "a device's modulation buttons aren't at the top of its strip");
        }
        for (const auto& [pluginId, panels] :
             std::initializer_list<std::pair<const char*, std::vector<const char*>>>{
                 {"magda_polysynth", {"FilterPanel", "EnvelopePanel", "Operators"}},
                 {"magda_fm", {"FilterPanel", "Matrix", "Operators"}},
                 {"magda_convolution", {"FilterPanel", "Output"}}}) {
            // Every panel hides from the strip, and the header keeps its room (#3827).
            DeviceInfo model;
            model.name = pluginId;
            model.pluginId = pluginId;
            model.format = PluginFormat::Internal;
            model.loadState = DeviceLoadState::Loaded;
            const auto path =
                ChainNodePath::topLevelDevice(track, tracks.addDeviceToTrack(track, model));
            DeviceSlotComponent slot(model);
            slot.setVisible(true);
            slot.setNodePath(path);
            slot.updateFromDevice(model);
            slot.setSize(slot.getPreferredWidth(), 230);
            snapshot(slot, juce::String(pluginId) + "-");
            for (const auto* name : panels) {
                const int before = slot.getPreferredWidth();
                press(button(slot, name));
                // The least width is the header's: 300 beside the two strips.
                check(slot.getPreferredWidth() < before || before == 372,
                      "hiding a panel didn't narrow the device");
                check(slot.getPreferredWidth() >= 300, "a device's header lost its room");
                slot.setSize(slot.getPreferredWidth(), 230);
                snapshot(slot, juce::String(pluginId) + "-");
            }
            check(!tracks.getDeviceInChainByPath(path)->filterPanelShown,
                  "a hidden panel isn't kept with the device");
        }
        {
            // A hosted plug-in has two columns until they're full, then four; its left-hand
            // buttons stand in the sidebar (#3827).
            DeviceInfo plugin;
            plugin.name = "Rhythmia";
            plugin.format = PluginFormat::VST3;
            plugin.deviceType = DeviceType::Instrument;
            plugin.loadState = DeviceLoadState::Loaded;
            plugin.sidechainPort = {.kind = SidechainPort::Kind::Audio, .channels = 2};
            plugin.multiOut.isMultiOut = true;
            const std::array names{"Cutoff", "Resonance", "Drive",   "Env amount", "Attack",
                                   "Decay",  "Sustain",   "Release", "LFO 1 rate", "LFO 1 depth",
                                   "Detune", "Noise",     "Pan",     "Volume"};
            for (const auto* name : names) {
                ParameterInfo parameter;
                parameter.paramIndex = static_cast<int>(plugin.parameters.size());
                parameter.name = name;
                parameter.currentValue = 0.4f;
                plugin.parameters.push_back(parameter);
            }
            // A MIDI plug-in has no meter, so its right strip is narrower.
            auto midiPlugin = plugin;
            midiPlugin.deviceType = DeviceType::MIDI;
            check(DeviceSlotComponent(midiPlugin).getPreferredWidth() == 292,
                  "a MIDI plug-in is another width");
            const auto path =
                ChainNodePath::topLevelDevice(track, tracks.addDeviceToTrack(track, plugin));
            for (const int shownCount : {0, 5, 9, 14}) {
                auto shown = plugin;
                for (int i = 0; i < shownCount; ++i)
                    shown.visibleParameters.push_back(i);
                DeviceSlotComponent slot(shown);
                slot.setVisible(true);
                slot.setNodePath(path);
                slot.updateFromDevice(shown);
                for (const int height : {250, 200}) {
                    slot.setSize(slot.getPreferredWidth(), height);
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
                    slot.setSize(slot.getPreferredWidth(), height);
                    check(slot.getPreferredWidth() == (shownCount > 8 ? 366 : 292),
                          "a plug-in isn't as wide as its columns");
                    int bottom = 0;
                    for (const auto* name : {"Macro", "Mod", "Sidechain", "MultiOut"}) {
                        const auto& control = button(slot, name);
                        const auto bounds = control.getBounds();
                        check(control.isVisible() && bounds.getHeight() == 20,
                              "a sidebar button is hidden or squashed");
                        check(bounds.getRight() <= 34 && bounds.getY() >= bottom,
                              "a sidebar button is out of place");
                        bottom = bounds.getBottom();
                    }
                    snapshot(slot, "plugin-" + juce::String(shownCount) + "-");
                }
                if (shownCount == 9)
                    check(findUI<ParamHostComponent>(slot)->getTotalPages() == 1,
                          "nine parameters don't share a page");
                if (shownCount == 14) {
                    auto* grid = findUI<ParamHostComponent>(slot);
                    check(grid != nullptr && grid->getTotalPages() == 2,
                          "fourteen parameters aren't two pages");
                    const auto arrow = button(slot, "Next page").getBounds();
                    check(arrow.getWidth() == 32 &&
                              arrow.getY() > button(slot, "Previous page").getBottom(),
                          "the page arrows aren't stacked");
                    check(ChainInsertStrip::isOverButton(button(slot, "Previous page")) &&
                              ChainInsertStrip::isOverButton(button(slot, "Macro")) &&
                              !ChainInsertStrip::isOverButton(slot),
                          "the + strip can open under a sidebar button");
                    press(button(slot, "Next page"));
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
                    check(grid->getCurrentPage() == 1, "the next arrow didn't turn the page");
                    snapshot(slot, "plugin-page-2-");
                    press(button(slot, "Previous page"));
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
                    check(grid->getCurrentPage() == 0, "the previous arrow didn't turn the page");

                    // Locate jumps to a touched parameter's page, and the arrows follow it there.
                    grid->setLearnMode(true);
                    static_cast<TrackManagerListener&>(slot).deviceParameterChanged(path, 13, 0.9f);
                    grid->setLearnMode(false);
                    check(grid->getCurrentPage() == 1, "Locate didn't jump to the parameter");
                    check(button(slot, "Previous page").isEnabled() &&
                              !button(slot, "Next page").isEnabled(),
                          "the page arrows missed Locate's jump");
                    press(button(slot, "Previous page"));
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
                    check(grid->getCurrentPage() == 0, "can't page back after Locate's jump");
                }
                // The strip stays at the left edge, so a panel never moves its own button.
                auto& macro = button(slot, "Macro");
                const auto closed = macro.getBounds();
                press(macro);
                slot.setSize(slot.getPreferredWidth(), slot.getHeight());
                check(macro.getBounds() == closed, "the Macros panel moved its button");
                const auto* panel = findUI<MacroPanelComponent>(slot);
                check(panel != nullptr && panel->getY() == 1 &&
                          panel->getBottom() == slot.getHeight() - 1,
                      "the Macros panel isn't the device's full height");
                juce::MessageManager::getInstance()->runDispatchLoopUntil(300);
                snapshot(slot, "plugin-macros-" + juce::String(shownCount) + "-");
                press(macro);
            }
        }
        {
            // A failed load shows in the strip, and the next good one clears it.
            FaustUI faust;
            check(faust.errorHeight() == 0, "the error strip shows with no error");
            faust.setError("line 3: syntax error");
            check(faust.errorHeight() == FaustUI::kErrorHeight, "the error strip stayed away");
            faust.setError({});
            check(faust.errorHeight() == 0, "the error strip didn't clear");

            // Patches load from the preset box.
            juce::PopupMenu menu;
            faust.addPatchItems(menu);
            juce::StringArray items;
            for (juce::PopupMenu::MenuItemIterator item(menu, true); item.next();)
                items.add(item.getItem().text);
            check(items.contains("Patches"), "the preset box lost its Patches submenu");
            check(items.contains("Load .dsp File..."), "the preset box can't load a .dsp file");
            check(items.contains("Save .dsp File..."), "the preset box can't save a .dsp file");
        }
        {
            // A Faust slot's Edit button stands beside the floppy disk, at its size.
            DeviceInfo patch;
            patch.name = "Faust";
            patch.pluginId = daw::audio::FaustPlugin::xmlTypeName;
            patch.format = PluginFormat::Internal;
            patch.loadState = DeviceLoadState::Loaded;
            DeviceSlotComponent slot(patch);
            slot.setSize(slot.getPreferredWidth(), 200);
            std::function<juce::Component*(juce::Component&, const juce::String&)> named =
                [&named](juce::Component& node, const juce::String& name) -> juce::Component* {
                for (auto* child : node.getChildren()) {
                    if (child->getName() == name)
                        return child;
                    if (auto* found = named(*child, name))
                        return found;
                }
                return nullptr;
            };
            auto* edit = named(slot, "Edit Source");
            check(edit != nullptr, "a Faust slot lost its Edit button");
            check(edit->isVisible() && !edit->getBounds().isEmpty(), "Edit is not reachable");
            // Other panels in the slot have a Save Preset of their own.
            const auto* save = named(*edit->getParentComponent(), "Save Preset");
            check(save != nullptr, "Edit doesn't share the floppy disk's selector");
            check(edit->getX() >= save->getRight() && edit->getWidth() == save->getWidth(),
                  "Edit doesn't stand beside the floppy disk");
        }
        {
            // Every device opens one preset menu, with a plugin's files and programs in it (#3213),
            // its presets under their categories (#3598).
            const auto itemsOf = [](const juce::PopupMenu& menu) {
                juce::StringArray items;
                for (juce::PopupMenu::MenuItemIterator item(menu, true); item.next();)
                    items.add(item.getItem().text);
                return items;
            };
            DeviceInfo device;
            device.name = "Preset menu regression device";

            PluginPresetScanner::Entry preset;
            preset.name = "Factory Bass";
            preset.file = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("Factory Bass.vstpreset");
            PluginPresetScanner::Entry folder;
            folder.name = "Bass";
            folder.isFolder = true;
            folder.children = {preset};
            PluginPresetSources plugin;
            plugin.files = {folder};
            plugin.programs = juce::StringArray{"One", ""};
            plugin.extension = ".vstpreset";
            const auto hosted = buildDevicePresetMenu(device, plugin, {});
            const auto hostedItems = itemsOf(hosted.menu);
            for (const auto* expected : {"Bass", "Factory Bass", "Built-in Programs", "One",
                                         "Program 2", "Save as .vstpreset...", "Reveal in Finder",
                                         "Reveal Plugin Preset Folder", "Rescan"})
                check(hostedItems.contains(expected), "the hosted preset menu lost an item");
            check(!hostedItems.contains("(no presets yet)"),
                  "the hosted preset menu says it has no presets");
            check(hosted.presets.size() == 1 && hosted.presets[0].pluginFile == preset.file &&
                      hosted.presets[0].category == "Bass",
                  "a plugin preset doesn't resolve to its file and category");

            const auto bare = itemsOf(buildDevicePresetMenu(device, {}, {}).menu);
            check(bare.contains("(no presets yet)") && bare.contains("Reveal in Finder"),
                  "a device with no presets lost its menu");
            check(bare.contains("Save as Default Preset") && bare.contains("Load Default Preset"),
                  "the preset menu lost its default preset items (#3311)");
            check(bare.contains("Load Preset File...") &&
                      hostedItems.contains("Load Preset File..."),
                  "the preset menu can't load a preset file (#3794)");
            for (const auto* absent : {"Built-in Programs", "Rescan"})
                check(!bare.contains(absent), "a device without plugin presets shows their items");

            // A device with its own items to load has something, even with no saved presets.
            const auto withItems =
                itemsOf(buildDevicePresetMenu(device, {}, [](juce::PopupMenu& menu) {
                            menu.addItem("Load .dsp File...", [] {});
                        }).menu);
            check(!withItems.contains("(no presets yet)"),
                  "the preset menu says no presets above the device's own items");
        }
        {
            // A curated device's controls stand in balanced rows of at most two.
            for (const auto [cells, columns] :
                 {std::pair{3, 2}, std::pair{6, 2}, std::pair{7, 2}, std::pair{15, 2}}) {
                ParamHostComponent grid(std::make_unique<CompiledFaustDeviceLayout>(cells, cells));
                DeviceInfo model;
                for (int index = 0; index < cells; ++index) {
                    ParameterInfo parameter;
                    parameter.paramIndex = index;
                    parameter.name = "Control " + juce::String(index);
                    model.parameters.push_back(parameter);
                }
                grid.updateParameterSlots(model, 0, {});
                const auto message = "a curated grid of " + std::to_string(cells) +
                                     " controls has " + std::to_string(grid.getCellsPerRow()) +
                                     " columns, not " + std::to_string(columns);
                check(grid.getCellsPerRow() == columns, message.c_str());
                {
                    // A faceplate-first device's knobs wrap the same way: four make a 2 x 2.
                    static constexpr int knobs[] = {0, 1, 2, 5};
                    ParamHostComponent grid(
                        std::make_unique<CompiledFaustDeviceLayout>(6, 6, false, nullptr, knobs));
                    DeviceInfo model;
                    for (int index = 0; index < 6; ++index) {
                        ParameterInfo parameter;
                        parameter.paramIndex = index;
                        parameter.name = "Control " + juce::String(index);
                        model.parameters.push_back(parameter);
                    }
                    grid.updateParameterSlots(model, 0, {});
                    check(grid.getCellsPerRow() == 2 && grid.getSlotCount() == 4,
                          "four faceplate-first knobs are not a 2 x 2");
                }
                {
                    // A device's own mix lives in the side strip, so its grid drops it.
                    ParamHostComponent grid(std::make_unique<CompiledFaustDeviceLayout>(
                        6, 6, false, nullptr, std::span<const int>{}, std::array{4}));
                    DeviceInfo model;
                    for (int index = 0; index < 6; ++index) {
                        ParameterInfo parameter;
                        parameter.paramIndex = index;
                        parameter.name = "Control " + juce::String(index);
                        model.parameters.push_back(parameter);
                    }
                    grid.updateParameterSlots(model, 0, {});
                    check(grid.getSlotCount() == 5, "the mix slot stayed in the grid");
                    for (int cell = 0; cell < grid.getSlotCount(); ++cell)
                        check(grid.getSlot(cell)->getParamIndex() != 4,
                              "the mix slot stayed in the grid");
                }
            }
        }
        {
            // A multiband rack: faceplate on top, bands high to low split by their crossovers.
            const auto bandsId = tracks.addMultibandRackToTrack(track);
            RackComponent bands(track, *tracks.getRack(track, bandsId));
            bands.setVisible(true);
            bands.setSize(bands.getPreferredWidth(), bands.getPreferredHeight());
            std::vector<juce::Component*> rows, dividers;
            juce::Component* faceplate = nullptr;
            juce::Component* split = nullptr;
            const std::function<void(juce::Component&)> walk = [&](juce::Component& parent) {
                for (auto* child : parent.getChildren()) {
                    const juce::String type = typeid(*child).name();
                    if (type.contains("CrossoverDisplay"))
                        faceplate = child;
                    else if (type.contains("CrossoverDivider"))
                        dividers.push_back(child);
                    else if (type.contains("ChainRowComponent"))
                        rows.push_back(child);
                    else if (auto* button = dynamic_cast<juce::Button*>(child);
                             button != nullptr && button->getButtonText() == "Split band")
                        split = child;
                    walk(*child);
                }
            };
            walk(bands);
            check(faceplate != nullptr && faceplate->isVisible() &&
                      !faceplate->getBounds().isEmpty(),
                  "multiband faceplate missing");
            check(rows.size() == 3 && dividers.size() == 2, "multiband rows or dividers missing");
            check(rows[2]->getY() < dividers[1]->getY() && dividers[1]->getY() < rows[1]->getY() &&
                      rows[1]->getY() < dividers[0]->getY() &&
                      dividers[0]->getY() < rows[0]->getY(),
                  "bands are not high to low with their crossovers between them");
            check(split != nullptr && split->getY() > rows[0]->getBottom(),
                  "Split band is not under the bands");
            {
                // The MID label sits centred between the crossovers on the log axis.
                const auto plot = faceplate->getLocalBounds().toFloat().reduced(1.0f);
                const auto xFor = [&](float hz) {
                    return plot.getX() + plot.getWidth() * std::log(hz / 20.0f) / std::log(1000.0f);
                };
                const juce::Point<float> mid{(xFor(180.0f) + xFor(3200.0f)) / 2.0f,
                                             plot.getY() + 14.0f};
                const auto now = juce::Time::getCurrentTime();
                const juce::MouseEvent event(juce::Desktop::getInstance().getMainMouseSource(), mid,
                                             juce::ModifierKeys::leftButtonModifier, 1, 0, 0, 0, 0,
                                             faceplate, faceplate, now, mid, now, 1, false);
                faceplate->mouseDown(event);
                const auto* rack = tracks.getRack(track, bandsId);
                check(selection.getSelectedChainNode() ==
                          ChainNodePath::rack(track, bandsId).withChain(rack->chains[1].id),
                      "clicking a faceplate band label did not select the band");
            }
            const auto container = rows[0]->getParentComponent();
            check(container->getHeight() >= split->getBottom(), "band list is clipped");
        }
        {
            // The Sampler's waveform goes out alone; the header's button swaps it for the zones.
            DeviceInfo samplerModel;
            samplerModel.name = "Sampler";
            samplerModel.pluginId = "magdasampler";
            samplerModel.format = PluginFormat::Internal;
            samplerModel.loadState = DeviceLoadState::Loaded;
            const auto samplerPath =
                ChainNodePath::topLevelDevice(track, tracks.addDeviceToTrack(track, samplerModel));
            auto& expanded = ExpandedFaceplate::getInstance();
            ExpandedFaceplateHost host;
            host.setSize(1200, 800);
            auto slot =
                std::make_unique<DeviceSlotComponent>(*tracks.getDeviceInChainByPath(samplerPath));
            slot->setNodePath(samplerPath);
            slot->setVisible(true);
            slot->setSize(1400, 400);
            auto* sampler = findUI<SamplerUI>(*slot);
            check(sampler != nullptr, "the Sampler slot has no faceplate");
            auto& waveform = sampler->expandablePart();
            auto& waveformExpand = button(*sampler, "Expand");

            press(waveformExpand);
            check(expanded.holds(waveform), "the waveform button did not lend the waveform");
            check(waveform.getParentComponent() == &host && waveform.isVisible(),
                  "the arrangement does not show the lent waveform");
            check(sampler->getParentComponent() == slot.get(),
                  "lending the waveform took the whole faceplate");
            const auto lentBounds = waveform.getBounds();
            sampler->resized();
            check(waveform.getBounds() == lentBounds, "the faceplate laid out the lent waveform");

            SegmentedChoice* tabs = nullptr;
            for (auto* child : sampler->getChildren())
                if (auto* choice = dynamic_cast<SegmentedChoice*>(child);
                    choice != nullptr && choice->isVisible() && choice->getWidth() == 180)
                    tabs = choice;
            check(tabs != nullptr, "the Sampler has no tabs");
            for (const int tab : {0, 1, 2}) {
                tabs->onChange(tab);
                check(waveform.isVisible() && waveformExpand.isVisible(),
                      "a tab changed the sample beside it");
            }

            press(button(*slot, "Expand"));
            check(expanded.holds(*sampler), "the header button did not swap to the zones");
            check(waveform.getParentComponent() == sampler && waveform.isVisible(),
                  "the swap left the waveform out of the faceplate");
            expanded.collapse();
            check(sampler->getParentComponent() == slot.get() && sampler->isVisible(),
                  "the faceplate did not come back");

            press(waveformExpand);
            press(waveformExpand);
            check(!expanded.isActive(), "the waveform button did not close its expansion");
            check(waveform.getParentComponent() == sampler && waveform.isVisible() &&
                      !waveform.getBounds().isEmpty(),
                  "the waveform did not come back");

            // The sidebar's switch hides the sample's panel and narrows the device (#3894).
            auto& sampleToggle = button(*slot, "Spectrum");
            auto& zonesToggle = button(*slot, "Zones");
            auto& headerExpand = button(*slot, "Expand");
            const auto sampleShownInModel = [&] {
                return tracks.getDeviceInChainByPath(samplerPath)->vizShown;
            };
            const int fullWidth = slot->getPreferredWidth();
            press(sampleToggle);
            check(!sampleShownInModel(), "hiding the sample did not reach the device");
            check(!waveform.isVisible() && !waveformExpand.isVisible() && tabs->isVisible(),
                  "hiding the sample hid the wrong panel");
            const int narrowWidth = slot->getPreferredWidth();
            check(narrowWidth < fullWidth, "hiding the sample left the width");
            for (const int tab : {0, 1, 2}) {
                tabs->onChange(tab);
                check(!waveform.isVisible(), "a tab shows the hidden sample");
                check(slot->getPreferredWidth() == narrowWidth, "a tab changed the device's width");
            }

            // The expanded view shows the zone map and the sample, each unless hidden.
            auto* zoneMap = findUI<SamplerZoneEditor>(*sampler);
            check(zoneMap != nullptr && !zoneMap->isVisible(), "the device shows the zone map");
            press(headerExpand);
            check(zoneMap->isVisible() && !waveform.isVisible() && !tabs->isVisible(),
                  "expanded with the sample hidden is not the zone map alone");
            press(sampleToggle);
            check(zoneMap->isVisible() && waveform.isVisible() &&
                      waveform.getY() > zoneMap->getBottom(),
                  "expanded is not the zone map over the sample");
            press(zonesToggle);
            check(!zoneMap->isVisible() && waveform.isVisible(),
                  "expanded with the zones hidden is not the sample alone");
            press(sampleToggle);
            check(!expanded.isActive() && !headerExpand.isEnabled(),
                  "an expansion with nothing to show stayed");
            press(sampleToggle);
            press(waveformExpand);
            press(sampleToggle);
            check(!expanded.isActive() && !waveform.isVisible() &&
                      waveform.getParentComponent() == sampler,
                  "hiding the sample left its waveform in the arrangement");
            press(sampleToggle);
            press(zonesToggle);
            check(sampleShownInModel() && waveform.isVisible() && tabs->isVisible() &&
                      !zoneMap->isVisible() && slot->getPreferredWidth() == fullWidth,
                  "the panels did not come back");
            {
                // A slot built for a device saved with it hidden.
                auto saved = *tracks.getDeviceInChainByPath(samplerPath);
                saved.vizShown = false;
                DeviceSlotComponent rebuilt(saved);
                check(rebuilt.getPreferredWidth() == narrowWidth,
                      "a rebuilt Sampler forgot that its sample is hidden");
            }

            press(waveformExpand);
            slot.reset();
            check(expanded.faceplate() == nullptr, "a deleted Sampler left its waveform out");
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            check(!expanded.isActive(), "a deleted Sampler's expansion never ended");
        }
        // The Gain Envelope and the Transient expand whole, from the header (#3720, #3721).
        for (const auto* pluginId : {"sidechain", "magda_transient"}) {
            DeviceInfo model;
            model.name = pluginId;
            model.pluginId = pluginId;
            model.format = PluginFormat::Internal;
            model.loadState = DeviceLoadState::Loaded;
            const auto path =
                ChainNodePath::topLevelDevice(track, tracks.addDeviceToTrack(track, model));
            auto& expanded = ExpandedFaceplate::getInstance();
            ExpandedFaceplateHost host;
            host.setSize(1200, 800);
            DeviceSlotComponent slot(*tracks.getDeviceInChainByPath(path));
            slot.setNodePath(path);
            slot.setVisible(true);
            slot.setSize(700, 240);
            auto* faceplate = findUI<DeviceFaceplate>(slot);
            check(faceplate != nullptr, "the slot has no faceplate");
            auto& expand = button(slot, "Expand");
            check(expand.isVisible(), "the header has no expand button");

            press(expand);
            check(expanded.holds(*faceplate) && faceplate->getParentComponent() == &host,
                  "the arrangement does not show the faceplate");
            check(faceplate->getWidth() > 1000 && faceplate->getHeight() > 600,
                  "the expanded faceplate did not grow");
            for (auto* slider : faceplate->getLinkableSliders())
                check(slider->getWidth() > 20 && slider->getWidth() < 160,
                      "an expanded control is stretched");

            snapshot(host, juce::String("expanded-") + pluginId);

            expanded.collapse();
            check(faceplate->getParentComponent() == &slot && faceplate->isVisible() &&
                      faceplate->getWidth() < 700,
                  "the faceplate did not come back to its slot");
        }
        {
            // A rebuilt slot lends out the part that was out, not its default one (#3208).
            DeviceInfo sequencerModel;
            sequencerModel.name = "Step Sequencer";
            sequencerModel.pluginId = "stepsequencer";
            sequencerModel.format = PluginFormat::Internal;
            sequencerModel.loadState = DeviceLoadState::Loaded;
            const auto sequencerPath = ChainNodePath::topLevelDevice(
                track, tracks.addDeviceToTrack(track, sequencerModel));
            auto& expanded = ExpandedFaceplate::getInstance();
            ExpandedFaceplateHost host;
            host.setSize(1200, 800);
            const auto build = [&] {
                auto slot = std::make_unique<DeviceSlotComponent>(
                    *tracks.getDeviceInChainByPath(sequencerPath));
                slot->setNodePath(sequencerPath);
                slot->setVisible(true);
                slot->setSize(1400, 400);
                return slot;
            };
            auto slot = build();
            auto* sequencer = findUI<StepSequencerUI>(*slot);
            check(sequencer != nullptr && sequencer->onExpandClicked != nullptr,
                  "the Step Sequencer slot has no faceplate");
            auto* bend = sequencer->findChildWithID("timeBend");
            check(bend != nullptr, "the Step Sequencer has no Time Bend");
            sequencer->onExpandClicked(*bend);
            check(expanded.holds(*bend), "the Time Bend did not go out");

            slot.reset();
            slot = build();
            sequencer = findUI<StepSequencerUI>(*slot);
            check(expanded.faceplate() != nullptr &&
                      expanded.faceplate()->getComponentID() == "timeBend",
                  "the rebuilt slot did not lend its Time Bend again");
            check(!expanded.holds(sequencer->expandablePart()),
                  "the rebuilt slot lent its steps instead");
            expanded.collapse();
            check(!expanded.isActive(), "the Time Bend did not come back");
        }
        {
            // A view mode's inspector section sits above the selection's inspector (#3592).
            ModeContent content;
            content.label = "Compare";
            content.create = [](ModeContentContext&) {
                return std::make_unique<ModeContentComponent>();
            };
            content.createInspector = [] {
                auto section = std::make_unique<juce::Component>();
                section->setSize(10, 120);
                return section;
            };
            ModeContentRegistry::getInstance().add(ViewMode::Master, std::move(content));
            auto& modes = ViewModeController::getInstance();
            const auto previousMode = modes.getViewMode();
            selection.selectTrack(track);
            modes.setViewMode(ViewMode::Master);
            {
                InspectorContainer inspector;
                inspector.setSize(300, 400);
                juce::Component::SafePointer<juce::Component> section = inspector.modeSection();
                check(section != nullptr && section->isVisible(),
                      "the mode's inspector section is not shown");
                check(section->getY() == 0 && section->getHeight() == 120,
                      "the mode's section is not at the top at its own height");
                const juce::Component* below = nullptr;
                for (const auto* child : section->getParentComponent()->getChildren())
                    if (child != section.getComponent())
                        below = child;
                check(below != nullptr && below->isVisible() && below->getY() == 120,
                      "the selection's inspector is not below the mode's section");
                section->setSize(section->getWidth(), 300);
                check(below->getY() == 300, "a taller section did not push the inspector down");

                // A section whose height follows its width settles in the same layout.
                struct HalfAsTall final : juce::Component {
                    void resized() override {
                        setSize(getWidth(), getWidth() / 2);
                    }
                };
                ModeContent again;
                again.label = "Compare";
                again.create = [](ModeContentContext&) {
                    return std::make_unique<ModeContentComponent>();
                };
                again.createInspector = [] { return std::make_unique<HalfAsTall>(); };
                ModeContentRegistry::getInstance().add(ViewMode::Master, std::move(again));
                juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
                auto* half = inspector.modeSection();
                check(half != nullptr && section == nullptr,
                      "registering the mode again did not rebuild its section");
                inspector.setSize(240, 400);
                below = nullptr;
                for (const auto* child : half->getParentComponent()->getChildren())
                    if (child != half)
                        below = child;
                check(half->getHeight() == half->getWidth() / 2 && below != nullptr &&
                          below->getY() == half->getHeight(),
                      "a section that follows its width overlaps the inspector");

                modes.setViewMode(previousMode);
                check(inspector.modeSection() == nullptr,
                      "leaving the mode kept its inspector section");
            }
            ModeContentRegistry::getInstance().remove(ViewMode::Master);
            selection.clearSelection();
        }
        {
            // Showing another chain moves the expansion to the device at its position (#3589).
            const auto rackPath =
                ChainNodePath::rack(track, tracks.addRackToTrack(track, "Layers"));
            const auto chainA = rackPath.withChain(tracks.getRackByPath(rackPath)->chains[0].id);
            const auto chainB = rackPath.withChain(tracks.addChainToRack(rackPath));
            const auto chainPlain = rackPath.withChain(tracks.addChainToRack(rackPath));
            const auto chainEmpty = rackPath.withChain(tracks.addChainToRack(rackPath));
            DeviceInfo sequencerModel;
            sequencerModel.pluginId = "stepsequencer";
            sequencerModel.format = PluginFormat::Internal;
            sequencerModel.loadState = DeviceLoadState::Loaded;
            sequencerModel.name = "Seq A";
            tracks.addDeviceToChainByPath(chainA, sequencerModel);
            sequencerModel.name = "Seq B";
            const auto sequencerB =
                chainB.withDevice(tracks.addDeviceToChainByPath(chainB, sequencerModel));
            tracks.addDeviceToChainByPath(chainPlain, model);

            auto& expanded = ExpandedFaceplate::getInstance();
            ExpandedFaceplateHost host;
            host.setSize(1200, 800);
            ChainPanel panel;
            panel.setSize(1400, 400);
            const auto lendTimeBend = [&] {
                auto* sequencer = findUI<StepSequencerUI>(panel);
                check(sequencer != nullptr, "the chain shows no Step Sequencer");
                sequencer->onExpandClicked(*sequencer->findChildWithID("timeBend"));
                check(expanded.isActive(), "the Time Bend did not go out");
            };

            panel.showChain(chainA);
            lendTimeBend();
            panel.showChain(chainB);
            check(expanded.device() == sequencerB && expanded.faceplate() != nullptr &&
                      expanded.faceplate()->getComponentID() == "timeBend",
                  "the expansion did not move to the other chain's sequencer");
            check(expanded.title().endsWith("Seq B"), "the expansion kept the old title");

            panel.showChain(chainPlain);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            check(!expanded.isActive(), "a device that cannot expand took the expansion");

            panel.showChain(chainB);
            lendTimeBend();
            panel.showChain(chainEmpty);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            check(!expanded.isActive(), "an empty position kept the expansion");

            panel.showChain(chainB);
            lendTimeBend();
            panel.showChain(chainA);
            expanded.collapse();
            check(!expanded.isActive(), "a moved expansion did not collapse");
        }
        {
            // A stereo file draws in two lanes, as audio clips do: only the left lane lights up
            // for left-only audio, where the view's own mono wave lights both sides of its centre.
            const juce::TemporaryFile temporary(".wav");
            const auto file = temporary.getFile();
            juce::AudioBuffer<float> audio(2, 44100);
            audio.clear();
            for (int i = 0; i < audio.getNumSamples(); ++i)
                audio.setSample(0, i, 0.9f * std::sin(0.05f * static_cast<float>(i)));
            {
                juce::WavAudioFormat wav;
                std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(
                    file.createOutputStream().release(), 44100.0, 2, 16, {}, 0));
                check(writer != nullptr, "could not write the test sample");
                writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
            }
            auto* thumbnail =
                AudioThumbnailManager::getInstance().getThumbnail(file.getFullPathName());
            check(thumbnail != nullptr, "no thumbnail for the test sample");
            for (int i = 0; i < 200 && !thumbnail->isFullyLoaded(); ++i)
                juce::MessageManager::getInstance()->runDispatchLoopUntil(20);

            SamplerWaveformPane pane;
            pane.setSize(800, 300);
            const auto litPixels = [&pane](int fromY, int toY) {
                const auto shot = pane.createComponentSnapshot(pane.getLocalBounds(), false, 1.0f);
                const auto background = shot.getPixelAt(400, 20).getBrightness();
                int lit = 0;
                for (int y = fromY; y < toY; ++y)
                    for (int x = 0; x < shot.getWidth(); ++x)
                        if (std::abs(shot.getPixelAt(x, y).getBrightness() - background) > 0.15f)
                            ++lit;
                return lit;
            };
            constexpr int kWaveTop = sdk::WaveformView::kRulerHeight;
            const int waveBottom = pane.getHeight() - sdk::WaveformView::kScrollBarHeight;
            const int middle = (kWaveTop + waveBottom) / 2;

            pane.setAudio(&audio, 1.0, file.getFullPathName());
            const int clipLeft = litPixels(kWaveTop + 4, middle - 2);
            const int clipRight = litPixels(middle + 2, waveBottom - 4);
            check(clipLeft > 5000, "the clip wave drew nothing for the left channel");
            check(clipRight * 10 < clipLeft, "the clip wave did not keep the channels apart");

            pane.setAudio(&audio, 1.0);
            const int viewUpper = litPixels(kWaveTop + 4, middle - 2);
            const int viewLower = litPixels(middle + 2, waveBottom - 4);
            check(viewUpper > 1000 && viewLower * 2 > viewUpper,
                  "a sample with no file lost the view's wave");
            pane.setAudio(nullptr, 0.0);
        }
        {
            // Session strips and the master meter left to right, above volume and pan.
            SessionView session;
            session.setSize(1400, 800);
            session.resized();
            std::function<void(juce::Component&, std::vector<LevelMeter*>&)> findMeters =
                [&findMeters](juce::Component& root, std::vector<LevelMeter*>& found) {
                    for (auto* child : root.getChildren()) {
                        if (auto* meter = dynamic_cast<LevelMeter*>(child))
                            found.push_back(meter);
                        findMeters(*child, found);
                    }
                };
            std::vector<LevelMeter*> found;
            findMeters(session, found);
            check(found.size() >= 2, "the Session view has no strip or master meters");
            for (const auto* meter : found) {
                check(meter->isVisible() && meter->getWidth() > meter->getHeight() &&
                          meter->getHeight() == 8,
                      "a Session meter is not a thin horizontal bar");
                const auto* strip = meter->getParentComponent();
                bool belowIt = false;
                for (const auto* sibling : strip->getChildren())
                    belowIt = belowIt || (sibling != meter &&
                                          sibling->getBounds().getY() >= meter->getBottom());
                check(belowIt, "a Session meter is not above its strip's controls");
            }
        }
        {
            // A swung drum hit sits where it plays, and Delete with no note selected keeps the
            // clip (#3814).
            auto& clips = ClipManager::getInstance();
            const auto clipId = clips.createMidiClipBeats(track, 0.0, 4.0);
            clips.addMidiNote(clipId, MidiNote{36, 100, 1.0, 0.25});
            daw::ui::DrumGridClipContent editor;
            editor.setSize(1200, 600);
            editor.setClip(clipId);
            auto* hit = findUI<NoteComponent>(editor);
            check(hit != nullptr, "the drum grid shows no hit");
            const int writtenX = hit->getX();

            auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::ThereAndBack);
            bend.on = true;
            clips.setTimeBend(clipId, bend);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(50);
            hit = findUI<NoteComponent>(editor);
            check(hit != nullptr && hit->getX() < writtenX, "a bent hit is not where it plays");
            check(hit->getAlpha() == 1.0f, "a bent hit that plays is dimmed");
            auto* grid = hit->getParentComponent();
            check(grid->getComponentAt(hit->getBounds().getCentre()) == hit,
                  "a bent hit cannot be clicked where it plays");
            // The dim mark where it is written is a handle on the hit too.
            const auto mark = hit->getBounds().withX(writtenX).getCentre().toFloat();
            const auto now = juce::Time::getCurrentTime();
            const juce::MouseEvent press(juce::Desktop::getInstance().getMainMouseSource(), mark,
                                         juce::ModifierKeys::leftButtonModifier, 1, 0, 0, 0, 0,
                                         grid, grid, now, mark, now, 1, false);
            grid->mouseDown(press);
            grid->mouseUp(press);
            check(hit->isSelected(), "the dim mark of a bent hit does not select it");
            check(clips.getClip(clipId)->midiNotes.size() == 1, "the dim mark added a hit");
            snapshot(editor, "drum-grid-bent");

            // Dragged a beat right by its mark, the hit keeps its pad and lands a beat later.
            const auto pad = hit->getBounds();
            const int beatWidth = 2 * (writtenX - pad.getX());
            const auto dragged = [&](int x) {
                const auto to = mark.translated(static_cast<float>(x), 0.0f);
                return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), to,
                                        juce::ModifierKeys::leftButtonModifier, 1, 0, 0, 0, 0, grid,
                                        grid, now, mark, now, 1, x != 0);
            };
            grid->mouseDown(dragged(0));
            for (int x = 1; x <= beatWidth; ++x) {
                grid->mouseDrag(dragged(x));
                check(hit->getY() == pad.getY() && hit->getWidth() == pad.getWidth() &&
                          hit->getX() >= pad.getX() - 1 && hit->getX() <= pad.getX() + beatWidth,
                      "a hit dragged by its dim mark is thrown or resized");
            }
            grid->mouseUp(dragged(beatWidth));
            check(clips.getClip(clipId)->midiNotes.size() == 1 &&
                      std::abs(clips.getClip(clipId)->midiNotes[0].startBeat - 2.0) < 0.1,
                  "a hit dragged by its dim mark is not moved with the mouse");

            selection.selectNotes(clipId, {0});
            check(!editor.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)),
                  "Delete does not reach the selected hit");
            selection.clearNoteSelection();
            check(editor.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)),
                  "Delete with no hit selected reaches the clip");
        }
        {
            // Monitor Correction is a green chip in the chain header and the inspector while on.
            daw::ui::TrackChainContent chain;
            juce::Component header;
            header.setSize(1200, 28);
            selection.selectTrack(MASTER_TRACK_ID);
            chain.trackSelectionChanged(MASTER_TRACK_ID);
            chain.populateHeader(header);
            chain.layoutHeader(header.getLocalBounds());
            MasterInspectorView inspector;
            inspector.setSize(300, 700);
            inspector.refresh();

            juce::Button* toggle = nullptr;
            for (auto* child : header.getChildren())
                if (child->getName() == "MonitorCorrection")
                    toggle = dynamic_cast<juce::Button*>(child);
            auto* chip = findUI<MonitorCorrectionButton>(inspector);
            check(toggle != nullptr && toggle->isVisible(), "the master header has no toggle");
            check(chip != nullptr && chip->isVisible() && !chip->getBounds().isEmpty(),
                  "the inspector has no Monitor Correction button");

            const auto greenPixels = [](juce::Component& button) {
                const auto image = button.createComponentSnapshot(button.getLocalBounds());
                int green = 0;
                for (int y = 0; y < image.getHeight(); ++y)
                    for (int x = 0; x < image.getWidth(); ++x) {
                        const auto colour = image.getPixelAt(x, y);
                        green += colour.getGreen() > colour.getRed() + 15 &&
                                 colour.getGreen() > colour.getBlue() + 5;
                    }
                return green;
            };
            check(greenPixels(*toggle) == 0 && greenPixels(*chip) == 0,
                  "Monitor Correction is green with no device");
            snapshot(inspector, "correction-none-inspector");

            chip->onClick();
            const auto id = tracks.findPostFxDevice(MASTER_TRACK_ID, "magda_monitor_correction");
            check(id != INVALID_DEVICE_ID, "the inspector's button does not add the device");
            const auto path = ChainNodePath::postFxDevice(MASTER_TRACK_ID, id);
            check(greenPixels(*toggle) > 20 && greenPixels(*chip) > 20,
                  "Monitor Correction is on without its green chip");
            snapshot(header, "correction-on-header");
            snapshot(inspector, "correction-on-inspector");

            chip->onClick();
            check(tracks.getDeviceInChainByPath(path)->bypassed,
                  "the inspector's button does not bypass the device");
            check(greenPixels(*toggle) == 0 && greenPixels(*chip) == 0,
                  "a bypassed Monitor Correction is still green");
            snapshot(header, "correction-off-header");
            snapshot(inspector, "correction-off-inspector");
            chip->onClick();
            check(greenPixels(*toggle) > 20 && greenPixels(*chip) > 20,
                  "the green chip does not come back");
            tracks.removeDeviceFromChainByPath(path);
            check(chip->isVisible() && greenPixels(*chip) == 0 && greenPixels(*toggle) == 0,
                  "without the device the inspector's button is gone or still green");
            chain.depopulateHeader(header);
        }
        selection.clearSelection();
        tracks.clearAllTracks();
        tracks.shutdown();
        {
            // The insert strip opens its gap in a Drum Grid pad's chain and in post-FX, after the
            // last device too (#3912).
            const auto checkGaps = [](juce::Component& panel, const char* name) {
                auto* strip = findUI<ChainInsertStrip>(panel);
                check(strip != nullptr && strip->onGapChanged && strip->onInsert,
                      "a chain has no insert strip");
                std::vector<DeviceSlotComponent*> slots;
                for (auto* child : strip->getParentComponent()->getChildren())
                    if (auto* slot = dynamic_cast<DeviceSlotComponent*>(child))
                        slots.push_back(slot);
                check(slots.size() == 2, "the chain does not show its two devices");
                if (slots[0]->getX() > slots[1]->getX())
                    std::swap(slots[0], slots[1]);
                const auto restingX = [](juce::Component* slot) {
                    return ChainInsertStrip::restingBounds(*slot).getX();
                };
                const int first = restingX(slots[0]);
                const int second = restingX(slots[1]);

                strip->onGapChanged(1);
                check(restingX(slots[0]) == first &&
                          restingX(slots[1]) == second + chain_insert::kOpenWidth,
                      "the gap between two devices did not open");
                strip->onGapChanged(2);
                check(restingX(slots[0]) == first && restingX(slots[1]) == second,
                      "the gap after the last device moved a device");
                const int lastRight = ChainInsertStrip::restingBounds(*slots[1]).getRight();
                for (auto* child : strip->getParentComponent()->getChildren())
                    if (auto* add = dynamic_cast<juce::Button*>(child))
                        check(ChainInsertStrip::restingBounds(*add).getX() >=
                                  lastRight + chain_insert::kLastLead + chain_insert::kOpenWidth,
                              "the + slot is under the strip after the last device");
                strip->onGapChanged(std::nullopt);
                check(restingX(slots[1]) == second, "the gap did not close");
                snapshot(panel, name);
            };

            const auto drums = tracks.createTrack("Drums");
            DeviceInfo grid;
            grid.name = "Drum Grid";
            grid.pluginId = "drumgrid";
            grid.format = PluginFormat::Internal;
            grid.isInstrument = true;
            grid.loadState = DeviceLoadState::Loaded;
            const auto gridPath =
                ChainNodePath::topLevelDevice(drums, tracks.addDeviceToTrack(drums, grid));
            const auto pad = tracks.ensurePad(gridPath, 0);
            check(pad != INVALID_CHAIN_ID, "the Drum Grid made no pad");
            tracks.addDeviceToPad(gridPath, pad, model);
            tracks.addDeviceToPad(gridPath, pad, model);
            ChainPanel padPanel;
            padPanel.setSize(1400, 400);
            padPanel.showChain(TrackManager::padChainPath(gridPath, pad));
            checkGaps(padPanel, "strip-pad");

            const auto section = ChainNodePath::postFxSection(drums);
            auto& undo = UndoManager::getInstance();
            undo.executeCommand(std::make_unique<AddDeviceByPathCommand>(section, model));
            undo.executeCommand(std::make_unique<AddDeviceByPathCommand>(section, model));
            PostFxPanelContent postFx;
            // Narrow enough that the + slot follows the last device.
            postFx.setSize(300, 400);
            postFx.setTrack(drums);
            checkGaps(postFx, "strip-post-fx");

            EditToolButtons tools(EditToolState::arrangement(), kArrangementTools);
            tools.setSize(EditToolButtons::widthFor(static_cast<int>(kArrangementTools.size())),
                          EditToolButtons::kHeight);
            snapshot(tools, "arrangement-tools");
        }
        std::cout << "PASS: device and rack single clicks preserve layout; double clicks "
                     "toggle it\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
    return 0;
}

int main() {
    const int result = runCheck();
    std::cout.flush();
    // As the app does: static destructors run in no safe order once a media model is loaded.
    exitWithoutTeardown(result);
}
