// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

#include "../PanelContent.hpp"
#include "BaseInspector.hpp"
#include "core/SelectionManager.hpp"
#include "core/ViewModeController.hpp"
#include "ui/state/ModeContent.hpp"

namespace magda {
class TimelineController;
class AudioEngine;
}  // namespace magda

namespace magda::daw::ui {

/**
 * @brief Container that manages specialized inspectors based on selection
 *
 * Replaces InspectorContent by delegating to specialized inspectors:
 * - Listens to SelectionManager for selection changes
 * - Uses InspectorFactory to create appropriate inspector
 * - Manages inspector lifetime and layout
 * - Shows "No selection" message when nothing is selected
 * - Scrolls an inspector taller than the panel
 * - Shows a mod or macro selection as its owner's inspector with that item open
 * - Shows the current view mode's section above it, or in its place (#3592)
 *
 * This architecture keeps each inspector focused (~200-1000 LOC) and
 * makes it easy to add new inspector types in the future.
 */
class InspectorContainer : public PanelContent,
                           public magda::SelectionManagerListener,
                           public magda::ViewModeListener,
                           private juce::ChangeListener,
                           private juce::ComponentListener {
  public:
    InspectorContainer();
    ~InspectorContainer() override;

    // PanelContent interface
    PanelContentType getContentType() const override;
    PanelContentInfo getContentInfo() const override;
    void onActivated() override;
    void onDeactivated() override;

    void paint(juce::Graphics& g) override;
    void resized() final;

    /**
     * @brief Set the timeline controller reference
     * @param controller Timeline controller for accessing tempo/time signature
     */
    void setTimelineController(magda::TimelineController* controller);

    /**
     * @brief Set the audio engine reference
     * @param engine Audio engine for accessing audio/MIDI devices
     */
    void setAudioEngine(magda::AudioEngine* engine);

    // SelectionManagerListener interface
    void selectionTypeChanged(magda::SelectionType newType) override;
    void trackSelectionChanged(magda::TrackId trackId) override;
    void clipSelectionChanged(magda::ClipId clipId) override;
    void multiClipSelectionChanged(const std::unordered_set<magda::ClipId>& clipIds) override;
    void noteSelectionChanged(const magda::NoteSelection& selection) override;
    void multiTrackSelectionChanged(const std::unordered_set<magda::TrackId>& trackIds) override;
    void chainNodeSelectionChanged(const magda::ChainNodePath& path) override;
    void automationClipSelectionChanged(const magda::AutomationClipSelection& selection) override;
    void automationPointSelectionChanged(const magda::AutomationPointSelection& selection) override;
    void modSelectionChanged(const magda::ModSelection& selection) override;
    void macroSelectionChanged(const magda::MacroSelection& selection) override;
    void modsPanelSelectionChanged(const magda::ModsPanelSelection& selection) override;
    void macrosPanelSelectionChanged(const magda::MacrosPanelSelection& selection) override;

    // ViewModeListener interface
    void viewModeChanged(magda::ViewMode mode, const magda::AudioEngineProfile& profile) override;

    /// The current mode's section, if it has one.
    juce::Component* modeSection() const {
        return modeSection_.get();
    }

  private:
    // Current inspector (nullptr when no selection)
    std::unique_ptr<BaseInspector> currentInspector_;
    magda::SelectionType currentSelectionType_ = magda::SelectionType::None;

    // No selection message
    juce::Label noSelectionLabel_;

    // The mode's section above the selection's inspector, in the viewport.
    juce::Component stack_;
    magda::ModeInspectorSlot modeSection_;
    juce::Viewport viewport_;
    bool layingOut_ = false;

    // Shared dependencies passed to inspectors
    magda::TimelineController* timelineController_ = nullptr;
    magda::AudioEngine* audioEngine_ = nullptr;

    // Update methods
    void switchToInspector(magda::SelectionType type);
    void installInspector(magda::SelectionType type);
    /// Sizes the inspector to the panel, or to its preferred height when that is taller.
    void layoutInspector();
    void showModulationSelection();
    void syncModeSection();
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void componentMovedOrResized(juce::Component& component, bool wasMoved,
                                 bool wasResized) override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(InspectorContainer)
};

}  // namespace magda::daw::ui
