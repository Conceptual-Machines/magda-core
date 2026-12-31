// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <map>
#include <unordered_set>

#include "../../../components/tracks/TrackControlsLayout.hpp"
#include "../../../components/tracks/TrackControlsPolicy.hpp"
#include "../../common/ChordAuditionControl.hpp"
#include "../../common/DraggableValueLabel.hpp"
#include "../../common/MonitorControl.hpp"
#include "../../common/SvgButton.hpp"
#include "../../common/TrackRoleIcon.hpp"
#include "../../mixer/InputTypeSelector.hpp"
#include "../../mixer/MiniChainList.hpp"
#include "../../mixer/RoutingSelector.hpp"
#include "ArticulationsSection.hpp"
#include "BaseInspector.hpp"
#include "InspectorSectionMenu.hpp"
#include "MasterInspectorView.hpp"
#include "ModulationSection.hpp"
#include "audio/MidiBridge.hpp"
#include "audio/io/AudioIOControl.hpp"
#include "core/AutomationManager.hpp"
#include "core/TrackManager.hpp"
#include "ui/components/common/CollapsibleSectionHeader.hpp"

namespace magda::daw::ui {

/**
 * @brief Inspector for track properties
 *
 * Displays and edits:
 * - Track name
 * - Mute/Solo/Record state
 * - Volume and Pan
 * - Audio/MIDI routing (input/output)
 * - Sends/Receives
 * - The track's own mods and macros
 * - Clip count
 * - Articulations
 */
class TrackInspector : public BaseInspector,
                       public magda::TrackManagerListener,
                       public magda::AutomationManagerListener,
                       public magda::MidiBridge::Listener,
                       private magda::HardwareChannels::Listener,
                       private magda::ConfigListener,
                       public juce::Timer {
  public:
    TrackInspector();
    ~TrackInspector() override;

    void onActivated() override;
    void onDeactivated() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;

    /**
     * @brief Set the currently selected track
     * @param trackId The track to inspect (INVALID_TRACK_ID for none)
     */
    void setSelectedTrack(magda::TrackId trackId);

    /**
     * @brief Set multiple selected tracks for multi-track display
     * @param trackIds Set of selected track IDs
     */
    void setSelectedTracks(const std::unordered_set<magda::TrackId>& trackIds);

    /// Open a track-level mod or macro (or unfold its section) for a selection of that type.
    void focusModulation(magda::SelectionType type, int index) {
        activeModulation().focus(type, index);
    }

    // TrackManagerListener interface
    void tracksChanged() override;
    void trackPropertyChanged(int trackId) override;
    void trackDevicesChanged(magda::TrackId trackId) override;
    void devicePropertyChanged(const magda::ChainNodePath& devicePath) override;
    void deviceModifiersChanged(magda::TrackId trackId) override;
    void modulationNamesChanged(magda::TrackId trackId) override;
    void macroValueChanged(magda::TrackId trackId, magda::ChainScope scope, int ownerId,
                           int macroIndex, float value) override;
    void trackSelectionChanged(magda::TrackId trackId) override;
    void masterChannelChanged() override;
    void deviceParameterChanged(const magda::ChainNodePath& devicePath, int paramIndex,
                                float newValue) override;
    void automationLanesChanged() override;
    void automationLanePropertyChanged(magda::AutomationLaneId laneId) override;

    // Timer for polling MIDI device changes
    void timerCallback() override;

  private:
    // Current selection
    magda::TrackId selectedTrackId_ = magda::INVALID_TRACK_ID;
    std::unordered_set<magda::TrackId> selectedTrackIds_;  // For multi-track mode
    bool isMultiTrackMode_ = false;

    // Which controls the current selection exposes — shared with the arrange
    // track headers so the two views can't drift. Set in showTrackControls.
    magda::TrackControlsPolicy policy_;

    // Base values for relative multi-track drag (captured at drag start)
    std::unordered_map<magda::TrackId, float> multiTrackBaseVolumes_;
    std::unordered_map<magda::TrackId, float> multiTrackBasePans_;
    double multiTrackDragStartDb_ = 0.0;
    double multiTrackDragStartPan_ = 0.0;

    // Track properties section
    juce::Label trackNameLabel_;
    juce::Label trackNameValue_;
    TrackRoleIcon roleIcon_;  // Left of the name (#3504)
    std::unique_ptr<juce::Component> colourSwatch_;
    std::unique_ptr<juce::DrawableButton> masterGlyph_;  // MAGDA glyph in master colour-swatch slot
    std::unique_ptr<SvgButton> muteButton_;
    std::unique_ptr<SvgButton> speakerButton_;                  // Speaker icon for master mute
    std::unique_ptr<ChordAuditionControl> chordSpeakerButton_;  // 3-state chord audition control
    bool isChordTrack_ = false;                                 // selected track is the chord track
    std::unique_ptr<SvgButton> soloButton_;
    std::unique_ptr<SvgButton> enableButton_;  // track enable/disable switch
    std::unique_ptr<SvgButton> recordButton_;
    MonitorControl monitorButton_;
    std::unique_ptr<SvgButton>
        automationIndicator_;               // Purple when track has automation; toggles section
    bool automatedSectionExpanded_ = true;  // Automated section shown when it has automation
    std::unique_ptr<magda::DraggableValueLabel> gainLabel_;
    std::unique_ptr<magda::DraggableValueLabel> panLabel_;

    // Automation summary
    juce::Label automatedSectionLabel_;
    juce::Label automatedParamsLabel_;

    // Routing section (unified input type toggle + selectors)
    std::unique_ptr<magda::InputTypeSelector> inputTypeSelector_;   // Hidden, internal state
    std::unique_ptr<magda::RoutingSelector> audioInputSelector_;    // Audio input
    std::unique_ptr<magda::RoutingSelector> inputSelector_;         // MIDI input
    std::unique_ptr<magda::RoutingSelector> outputSelector_;        // Audio output
    std::unique_ptr<magda::RoutingSelector> midiOutputSelector_;    // MIDI output
    magda::track_controls::IOColumnLabel audioColumnLabel_{false};  // "AUDIO" column header
    magda::track_controls::IOColumnLabel midiColumnLabel_{true};    // "MIDI" column header
    std::unique_ptr<juce::Component> inputIcon_;   // Opens the MIDI input channel menu
    std::unique_ptr<juce::Component> outputIcon_;  // Opens the MIDI Out channel menu

    // Send/Receive section
    std::unique_ptr<SvgButton> addSendButton_;
    std::vector<std::unique_ptr<juce::Label>> sendDestLabels_;
    std::vector<std::unique_ptr<magda::DraggableValueLabel>> sendLevelLabels_;
    std::vector<std::unique_ptr<juce::TextButton>> sendDeleteButtons_;
    juce::Label noSendsLabel_;

    // Clips section
    juce::Label clipCountLabel_;

    // FX section: the compact chain, with the track's latency in its header
    CollapsibleSectionHeader fxHeader_{"FX", "trackInspector.fx", /*startCollapsed=*/true};
    juce::Label noFxLabel_;
    juce::Viewport fxViewport_;
    magda::MiniChainList fxList_;

    CollapsibleSectionHeader routingHeader_{"Routing", "trackInspector.routing"};
    CollapsibleSectionHeader sendsHeader_{"Sends", "trackInspector.sends"};
    CollapsibleSectionHeader clipsHeader_{"Clips", "trackInspector.clips"};
    bool controlsShown_ = false;

    // The track's own mods and macros; the master's live in masterView_.
    ModulationSection modulation_{magda::inspector_sections::Section::TrackMods,
                                  magda::inspector_sections::Section::TrackMacros};
    ModulationSection& activeModulation() {
        return masterView_.isVisible() ? masterView_.modulation() : modulation_;
    }

    ArticulationsSection articulations_;

    /// The master's own layout, shown over everything above while it is selected.
    MasterInspectorView masterView_;
    void syncMasterView();

    // Section separator Y positions (computed in resized, drawn in paint)
    std::vector<int> sectionSeparatorYs_;

    // Update methods
    void applyThemeColours();
    /** Applies the header preferences: track colour on the name row (spine or full) and
     *  mono values. */
    void applyHeaderStyle();
    void showColourMenu(juce::Component* target);

    // Opens the colour menu on a right-click of the name field.
    struct NamePopupListener : juce::MouseListener {
        std::function<void()> onPopup;
        void mouseDown(const juce::MouseEvent& e) override {
            if (e.mods.isPopupMenu() && onPopup)
                onPopup();
        }
    };
    NamePopupListener namePopupListener_;

    // The role icon sits on the name field: hovering either shows an empty slot (#3504).
    magda::RoleSlotHoverListener nameHoverListener_;
    bool nameHovered_ = false;
    juce::BorderSize<int> nameBorder_;  // the label's own, before the icon's room is added
    bool refreshNameHover();
    /// Indents the name past the icon while one shows on the field.
    void applyNameIndent();
    bool nameFilled_ = false;              // Full bar: the name field carries the track colour
    juce::Colour nameFill_, nameOutline_;  // the rounded name field, painted behind the label
    juce::Colour nameTrackColour_;         // Full bar: the colour the name field fades into
    void configChanged() override;
    void rebuildRoutingIcons();
    /// The channel menu behind the input (@p input) or output icon (#2209).
    void showMidiChannelMenu(bool input);
    void updateFromSelectedTrack();
    void updateFromMultiTrackSelection();
    void updateAutomatedParametersSummary();
    void showTrackControls(bool show);
    void rebuildSendsUI();
    void syncFxList();
    void updateLatency();

    /** Lays out every section in @p height with the FX list given @p fxListHeight; returns
     *  the height left over below the last one. */
    int layoutSections(int fxListHeight, int height);

    /// Greys the add-send button on a track that is already at the aux limit.
    void updateAddSendEnabled();

    void showAddSendMenu();
    void populateRoutingSelectors();
    void populateAudioInputOptions();
    void populateAudioOutputOptions();
    void populateMidiInputOptions();

    // MidiBridge::Listener
    void midiDeviceListChanged() override;

    /** @brief Rebuild the routing menus against what is open now (#2748). */
    void hardwareChannelsChanged() override;
    void populateMidiOutputOptions();
    void updateRoutingSelectorsFromTrack();

    // Routing: option ID → TrackId mapping for destinations/sources
    std::map<int, magda::TrackId> outputTrackMapping_;
    std::map<int, magda::TrackId> midiOutputTrackMapping_;
    std::map<int, magda::TrackId> inputTrackMapping_;
    std::map<int, magda::TrackId> midiInputTrackMapping_;
    std::map<int, juce::String> inputChannelMapping_;
    std::map<int, juce::String> outputChannelMapping_;

    // MIDI device change detection
    size_t lastMidiInputCount_ = 0;
    size_t lastMidiOutputCount_ = 0;

    std::unique_ptr<InspectorSectionMenu> sectionMenu_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackInspector)
};

}  // namespace magda::daw::ui
