// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../state/TrackRowExtensions.hpp"
#include "../../themes/MixerLookAndFeel.hpp"
#include "../../utils/TrackNamesSnapshot.hpp"
#include "../automation/AutomationLaneHeader.hpp"
#include "../common/ChordAuditionControl.hpp"
#include "../common/DraggableValueLabel.hpp"
#include "../common/MonitorControl.hpp"
#include "../common/SideColumn.hpp"
#include "../common/SvgButton.hpp"
#include "../common/TrackRoleIcon.hpp"
#include "../mixer/InputTypeSelector.hpp"
#include "../mixer/RoutingSelector.hpp"
#include "TrackControlsLayout.hpp"
#include "TrackControlsPolicy.hpp"
#include "audio/MidiBridge.hpp"
#include "audio/io/AudioIOControl.hpp"
#include "core/AutomationManager.hpp"
#include "core/Config.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"
#include "core/ViewModeController.hpp"

namespace magda {

// Forward declaration
class AudioEngine;

class TrackHeadersPanel : public juce::Component,
                          public juce::TooltipClient,
                          public juce::DragAndDropTarget,
                          public juce::FileDragAndDropTarget,
                          public juce::Timer,
                          public TrackManagerListener,
                          public SelectionManagerListener,
                          public ViewModeListener,
                          public AutomationManagerListener,
                          public MidiBridge::Listener,
                          private HardwareChannels::Listener,
                          private ConfigListener,
                          private juce::ChangeListener {
  public:
    static constexpr int TRACK_HEADER_WIDTH = 200;
    static constexpr int DEFAULT_TRACK_HEIGHT = 83;
    static constexpr int MIN_TRACK_HEIGHT = 32;
    /// Below this a track header shows its name only, and its clips drop their header
    /// (ClipMetrics::COMPACT_CLIP_HEIGHT plus the clip's 2px insets).
    static constexpr int COMPACT_TRACK_HEIGHT = 48;
    static constexpr int MAX_TRACK_HEIGHT = 220;

    TrackHeadersPanel(AudioEngine* audioEngine = nullptr);
    ~TrackHeadersPanel() override;

    // Timer callback for metering updates
    void timerCallback() override;

    // TrackManagerListener
    void tracksChanged() final;

    /// For a panel shown again: a rename notifies only the renamed track, but routing menus name
    /// it.
    void rebuildIfRenamed();

    void trackPropertyChanged(int trackId) override;
    void trackDevicesChanged(magda::TrackId trackId) override;
    void devicePropertyChanged(const magda::ChainNodePath& devicePath) override;
    void trackSelectionChanged(magda::TrackId trackId) override;

    // SelectionManagerListener
    void selectionTypeChanged(SelectionType newType) override;
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>& trackIds) override;

    // ViewModeListener
    void viewModeChanged(ViewMode mode, const AudioEngineProfile& profile) override;

    // AutomationManagerListener
    void automationLanesChanged() override;
    void automationLanePropertyChanged(AutomationLaneId laneId) override;

    // MidiBridge::Listener
    void midiDeviceListChanged() override;

    /** @brief Rebuild every header's routing menus against what is open now (#2748). */
    void hardwareChannelsChanged() override;
    void automationValueChanged(AutomationLaneId laneId, double normalizedValue) override;

    // DragAndDropTarget implementation (plugin drops)
    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragMove(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

    // FileDragAndDropTarget implementation (presets, audio and MIDI files)
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;
    void refreshHeaderSideLayout();
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;

    // Scroll target — set this to the content viewport so wheel events scroll it
    void setScrollTarget(juce::Viewport* viewport) {
        scrollTarget_ = viewport;
    }

    // Ghost-header preview: paints one phantom track-header row per label below
    // the last real (non-master) track. Called during drag-to-create flows from
    // both file drops and device drops. Pass an empty StringArray to clear.
    void setGhostHeaders(const juce::StringArray& labels,
                         const juce::StringArray& detailLabels = {});

    // Track management
    void selectTrack(int index);
    int getNumTracks() const;
    void setTrackHeight(int trackIndex, int height);
    int getTrackHeight(int trackIndex) const;

    // Track properties
    void setTrackName(int trackIndex, const juce::String& name);
    void setTrackMuted(int trackIndex, bool muted);
    void setTrackSolo(int trackIndex, bool solo);
    void setTrackVolume(int trackIndex, float volume);
    void setTrackPan(int trackIndex, float pan);

    // Get total height of all tracks
    int getTotalTracksHeight() const;

    // Get track Y position
    int getTrackYPosition(int trackIndex) const;

    // Vertical zoom (track height scaling)
    void setVerticalZoom(double zoom);
    double getVerticalZoom() const {
        return verticalZoom;
    }

    /** Width of the I/O column, added to the header column while it shows. */
    static constexpr int IO_COLUMN_WIDTH = 200;

    // I/O routing column, shown for every track at once.
    void toggleIORouting();

    /** @brief The add-track menu (audio, group, aux, chord), opened over @p screenArea. */
    static void showAddTrackMenu(juce::Rectangle<int> screenArea);
    bool isIORoutingVisible() const;
    std::function<void()> onIORoutingToggled;
    /** Paints the AUDIO / MIDI column labels over @p ioColumnStrip, a strip as wide as the
     *  I/O column, aligned with the selects below. A label that would touch @p occupied
     *  (other controls in the row) is left out. */
    static void paintIOLabels(juce::Graphics& g, juce::Rectangle<int> ioColumnStrip,
                              juce::Rectangle<int> occupied);

    // Callbacks
    std::function<void(int, int)> onTrackHeightChanged;
    std::function<void(int)> onTrackSelected;
    // Fires when anything that affects the total tracks height changes
    // (lane added/removed/resized, lane visibility toggled). MainView uses
    // this to keep the content panel + headers panel sized together so the
    // two viewports stay in scroll sync.
    std::function<void()> onLayoutChanged;
    std::function<void(int, const juce::String&)> onTrackNameChanged;
    std::function<void(int, bool)> onTrackMutedChanged;
    std::function<void(int, bool)> onTrackSoloChanged;
    std::function<void(int, float)> onTrackVolumeChanged;
    std::function<void(int, float)> onTrackPanChanged;
    std::function<void(TrackId, AutomationLaneId)> onShowAutomationLane;
    /// A double-click on a track header's body, outside its controls (#3372).
    std::function<void(TrackId)> onTrackHeaderDoubleClicked;

    // Routing toggle types
    enum class RoutingType { AudioIn, AudioOut, MidiIn, MidiOut };

  private:
    struct TrackHeader {
        juce::String name;
        TrackId trackId = INVALID_TRACK_ID;
        int depth = 0;              // Hierarchy depth for indentation
        bool isGroup = false;       // Is this a group track?
        bool isMultiOut = false;    // Is this a multi-out child track?
        bool isMaster = false;      // Is this the master track?
        bool isChordTrack = false;  // Is this the singleton chord track?
        bool isSeparator = false;   // A row with no head: a rule and an optional name (#3228)
        bool isGroupTrack = false;  // A real group, with a strip beside its own row (#3228)
        bool isCollapsed = false;   // Is group collapsed?
        // Which controls this track type exposes — shared with the inspector
        // so the two views can't drift. Set from TrackControlsPolicy::forTrack.
        TrackControlsPolicy policy;
        bool selected = false;
        bool muted = false;
        bool solo = false;
        bool frozen = false;
        bool enabled = true;
        juce::String unavailable;  // The missing devices holding it off (#3101)
        juce::Colour trackColour{0xFF5588AA};
        float volume = 0.8f;
        float pan = 0.0f;
        int height = DEFAULT_TRACK_HEIGHT;
        int accessoryHeight = 0;         // Extension accessories below the controls (#3577)
        juce::Rectangle<int> badgeArea;  // Extension badges in the name row (#3674)

        // Routing enables (for right-click menu)
        bool audioInEnabled = true;
        bool audioOutEnabled = true;
        bool midiInEnabled = true;
        bool midiOutEnabled = true;

        // Last external-insert routing mirrored into the read-only selectors;
        // lets devicePropertyChanged skip the full header re-layout when a
        // device change didn't touch the routing (e.g. per-tick gain drags).
        bool extRoutingPresent = false;
        juce::String extRoutingMidiOut;
        juce::String extRoutingAudioReturn;

        // UI components
        std::unique_ptr<juce::Label> nameLabel;
        std::unique_ptr<TrackRoleIcon> roleIcon;  // Left of the name (#3504)
        bool roleHovered = false;                 // Over the name or icon: an empty slot shows
        std::unique_ptr<magda::SvgButton> muteButton;
        // Master-only mute: a speaker toggle matching the inspector/mixer, used
        // in place of the "M" muteButton when isMaster.
        std::unique_ptr<magda::SvgButton> masterMuteButton;
        // Chord-track-only control for chord audition state.
        std::unique_ptr<ChordAuditionControl> chordAuditionButton;
        std::unique_ptr<magda::SvgButton> soloButton;
        std::unique_ptr<magda::SvgButton> recordButton;        // Record arm button
        std::unique_ptr<MonitorControl> monitorButton;         // Input monitor (3-state) control
        std::unique_ptr<DraggableValueLabel> volumeLabel;      // Volume as draggable dB label
        std::unique_ptr<DraggableValueLabel> panLabel;         // Pan as draggable L/C/R label
        std::unique_ptr<juce::Label> masterPeakLabel;          // Master-only compact peak readout
        std::unique_ptr<juce::DrawableButton> collapseButton;  // For groups
        std::unique_ptr<SvgButton> automationButton;           // Show automation lanes
        std::unique_ptr<InputTypeSelector> inputTypeSelector;  // Hidden, kept for internal state
        std::unique_ptr<RoutingSelector> audioInputSelector;   // Audio input
        std::unique_ptr<RoutingSelector> inputSelector;        // MIDI input
        std::unique_ptr<RoutingSelector> outputSelector;       // Audio output
        std::unique_ptr<RoutingSelector> midiOutputSelector;   // MIDI output
        std::unique_ptr<juce::Label> audioColumnLabel;         // "Audio" column header
        std::unique_ptr<juce::Label> midiColumnLabel;          // "MIDI" column header
        std::unique_ptr<juce::Component> inputIcon;            // Non-interactive Input icon
        std::unique_ptr<juce::Component> outputIcon;           // Non-interactive Output icon
        std::vector<std::unique_ptr<DraggableValueLabel>> sendLabels;  // Send level labels
        std::unique_ptr<juce::Component> meterComponent;               // Peak meter display
        std::unique_ptr<juce::Component> midiIndicator;                // MIDI activity indicator
        std::unique_ptr<juce::Component> sessionModeButton;  // Back-to-arrangement indicator

        // Layout cache
        int nameRowBottomY = 0;  // Absolute Y of name row bottom (for meter separator line)

        // Meter levels
        float meterLevelL = 0.0f;
        float meterLevelR = 0.0f;
        float midiActivity = 0.0f;     // 0-1, decays over time
        uint32_t lastMidiCounter = 0;  // last-seen activity counter
        int midiHoldFrames = 0;        // frames to hold at full brightness

        TrackHeader(const juce::String& trackName);
        ~TrackHeader() = default;
    };

    // Before trackHeaders: their labels hold it until they go.
    RoleSlotHoverListener roleHoverListener_;
    bool refreshRoleHover();
    void applyDecorations(TrackHeader& header);
    void paintDecorations(juce::Graphics& g);
    bool highlighting_ = false;
    std::vector<std::unique_ptr<TrackHeader>> trackHeaders;
    TrackRowParts<TrackHeaderAccessory> accessories_;
    std::vector<TrackId> visibleTrackIds_;  // Track IDs in display order
    std::unordered_map<TrackId, std::vector<AutomationLaneId>> visibleAutomationLanes_;

    // Per-lane header buttons (snap beat grid / snap value / bypass / delete),
    // shared with the master automation band via AutomationLaneHeader. Real
    // child components — rebuilt on automationLanesChanged and positioned in
    // updateTrackHeaderLayout.
    std::vector<std::unique_ptr<AutoLaneHeaderButtons>> laneHeaderButtons_;
    std::unordered_set<int> selectedTrackIndices_;

    // Multi-track relative drag state for volume/pan: when the user drags a
    // strip belonging to a multi-selection, every selected track shifts by the
    // same delta from its own base value (captured at drag start). Cleared on
    // drag end via onDragEnd. Mirrors the pattern in TrackInspector.
    std::unordered_map<TrackId, float> multiTrackBaseVolumes_;
    std::unordered_map<TrackId, float> multiTrackBasePans_;
    double multiTrackDragStartDb_ = 0.0;
    double multiTrackDragStartPan_ = 0.0;

    double verticalZoom = 1.0;  // Track height multiplier
    ViewMode currentViewMode_ = ViewMode::Arrange;
    TrackNamesSnapshot namesAtBuild_;
    MixerLookAndFeel sliderLookAndFeel_;  // Custom look and feel for sliders
    AudioEngine* audioEngine_ = nullptr;  // Reference to audio engine for metering

    // Scroll forwarding
    juce::Viewport* scrollTarget_ = nullptr;

    // I/O routing visibility
    bool showIORouting_ = true;

    // Header orientation (true = headers on right side of content)
    bool headersOnRight_ = false;

    // Resize functionality
    bool isResizing = false;
    int resizingTrackIndex = -1;
    int resizeStartY = 0;
    int resizeStartHeight = 0;
    bool resizeAllTracks_ = false;  // Alt held at mouse-down: every track follows (#2066)

    // Dedup for double-delivered mouse events (self mouse listener); see
    // TrackHeadersPanel::mouseDown
    juce::Time lastMouseDownEventTime_;
    juce::Time lastDoubleClickEventTime_;

    // Drag-to-resize an automation lane's height from the headers panel,
    // mirroring the lane's own resize handle in TrackContentPanel.
    bool isResizingLane_ = false;
    AutomationLaneId resizingLaneId_ = INVALID_AUTOMATION_LANE_ID;
    int laneResizeStartY_ = 0;
    int laneResizeStartHeight_ = 0;

    // Returns the lane whose bottom-edge resize handle sits under the
    // given panel-local point, or INVALID_AUTOMATION_LANE_ID if none.
    AutomationLaneId findLaneResizeHandleAt(juce::Point<int> pos) const;
    static constexpr int RESIZE_HANDLE_HEIGHT = 6;

    // Drag-to-reorder state
    static constexpr int DRAG_THRESHOLD = 5;
    bool isDraggingToReorder_ = false;
    int draggedTrackIndex_ = -1;
    int dragStartX_ = 0;
    int dragStartY_ = 0;
    int currentDragY_ = 0;
    int deferredSingleSelectIndex_ = -1;  // Deferred single-select on mouseUp (multi-select drag)

    // Drop target state (track reorder)
    enum class DropTargetType { None, BetweenTracks, OntoGroup };
    DropTargetType dropTargetType_ = DropTargetType::None;
    int dropTargetIndex_ = -1;

    // Plugin drop state
    bool pluginDragActive_ = false;
    int pluginDropTrackIndex_ = -1;  // -1 = empty area (new track), >= 0 = existing track

    // Ghost-header preview (file/device drags that will spawn new tracks)
    juce::StringArray ghostHeaderLabels_;
    juce::StringArray ghostHeaderDetailLabels_;
    juce::StringArray fileDropNewTrackLabels_;  ///< Read once per file drag, on enter

    // Routing device management
    void populateAudioInputOptions(RoutingSelector* selector, TrackId trackId = INVALID_TRACK_ID);
    void populateAudioOutputOptions(RoutingSelector* selector,
                                    TrackId currentTrackId = INVALID_TRACK_ID);
    void populateMidiInputOptions(RoutingSelector* selector, TrackId trackId = INVALID_TRACK_ID);
    void populateMidiOutputOptions(RoutingSelector* selector, TrackId trackId);
    void setupRoutingCallbacks(TrackHeader& header, TrackId trackId);
    void updateRoutingSelectorFromTrack(TrackHeader& header, const TrackInfo* track);

    // Routing: option ID → TrackId mapping for destinations/sources
    std::map<int, TrackId> outputTrackMapping_;
    std::map<int, TrackId> midiOutputTrackMapping_;
    std::map<int, TrackId> inputTrackMapping_;
    std::map<int, TrackId> midiInputTrackMapping_;
    std::map<int, juce::String> inputChannelMapping_;
    std::map<int, juce::String> outputChannelMapping_;

    // Flip name-label text colour on the near-white selected fill
    void updateHeaderSelectionColours();

    // Refresh all input selectors (call after MIDI device scan completes)
    void refreshInputSelectors();

    // Helper methods
    void setupTrackHeader(TrackHeader& header, int trackIndex);
    void setupTrackHeaderWithId(TrackHeader& header, int trackId);
    void rebuildSendLabels(TrackHeader& header, TrackId trackId);
    void refreshAvailability(TrackHeader& header);
    void paintDisabledHeaders(juce::Graphics& g);
    void paintGroupStrips(juce::Graphics& g, int trackIndex);
    /** @brief The last row inside the group at @p groupRow, or that row when it shows none. */
    int lastRowOfGroup(int groupRow) const;
    /** @brief A row's indent: its depth, plus the strip beside a group's own row. */
    static int headerIndent(const TrackHeader& header) {
        return (header.depth + (header.isGroupTrack ? 1 : 0)) * INDENT_WIDTH;
    }
    std::unordered_map<TrackId, float> trackShades_;
    void paintTrackHeader(juce::Graphics& g, const TrackHeader& header, juce::Rectangle<int> area,
                          bool isSelected);
    static void paintResizeHandle(juce::Graphics& g, juce::Rectangle<int> area);
    static void updateCollapseButtonIcon(TrackHeader& header);
    int getVisibleHeaderIndex(TrackId trackId) const;
    juce::Rectangle<int> getTrackHeaderArea(int trackIndex) const;
    juce::Rectangle<int> getResizeHandleArea(int trackIndex) const;
    /** @brief Non-master header under @p point, or -1; master drops make a new track. */
    int droppableHeaderIndexAt(juce::Point<int> point) const;
    void beginFileDropFeedback(const juce::StringArray& files, juce::Point<int> point);
    void updateFileDropFeedback(juce::Point<int> point);
    void endFileDropFeedback();
    /**
     * @brief On a header: presets into that track's chain, clips onto it at the playhead.
     *        Elsewhere: a new track per preset and per clip.
     */
    void dropFiles(const juce::StringArray& files, juce::Point<int> point);

    bool isResizeHandleArea(const juce::Point<int>& point, int& trackIndex) const;
    void updateTrackHeaderLayout();
    void configChanged() override;
    void layoutIOColumn(TrackHeader& header, juce::Rectangle<int> ioArea);
    void paintIOColumn(juce::Graphics& g, juce::Rectangle<int> ioArea, bool isSelected) const;
    static void layoutMeterColumn(TrackHeader& header, juce::Rectangle<int>& workArea,
                                  const SideColumn& outer);
    void layoutControlArea(TrackHeader& header, juce::Rectangle<int>& tcpArea,
                           const SideColumn& inner, int trackHeight);
    // Master-only compact block: volume + speaker mute, horizontal meter with
    // the back-to-arrangement button, peak readout.
    static void layoutMasterControlArea(TrackHeader& header, juce::Rectangle<int>& tcpArea,
                                        const SideColumn& inner);
    // Hides every control the control-area layout may place, so each layout
    // pass starts from a clean slate and only shows what fits.
    static void hideControlAreaComponents(TrackHeader& header);
    // Builds the policy-driven mix cluster (gain/pan/buttons/automation) for
    // the shared track_controls layout.
    static track_controls::MixControls mixControlsFor(TrackHeader& header);

    /** @brief Extension accessories were registered, shown or resized (#3577). */
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void syncAccessories();
    void layoutAccessories();
    bool isFromAccessory(const juce::MouseEvent& event) const;
    /** @brief The strip below a track's controls its accessories share, above the resize handle.
     */
    juce::Rectangle<int> getAccessoryArea(int trackIndex) const;

    // Automation lane height helpers
    /** @brief A track's row without its automation lanes: controls, accessories, resize handle. */
    int getTrackRowHeight(int trackIndex) const;
    int getTrackTotalHeight(int trackIndex) const;
    int getVisibleAutomationLanesHeight(TrackId trackId) const;
    void syncAutomationLaneVisibility();
    void updateAutomationButtonStates();

    // Mouse handling
    void mouseDown(const juce::MouseEvent& event) override;
    juce::String getTooltip() override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;

    // Context menu
    void showContextMenu(int trackIndex, juce::Point<int> position);
    void showAddTrackContextMenu(juce::Point<int> position);
    void showAutomationMenu(TrackId trackId, juce::Component* relativeTo);
    void handleCollapseToggle(TrackId trackId);
    void toggleRouting(int trackIndex, RoutingType type);

    // Drag-to-reorder methods
    void calculateDropTarget(int mouseX, int mouseY);
    bool canDropIntoGroup(int draggedIndex, int targetGroupIndex) const;
    void executeDrop();
    void resetDragState();

    // Visual feedback
    void paintDragFeedback(juce::Graphics& g);
    void paintDropIndicatorLine(juce::Graphics& g);
    void paintDropTargetGroupHighlight(juce::Graphics& g);

    // Automation lane header painting
    void paintAutomationLaneHeaders(juce::Graphics& g, int trackIndex);

    // Automation lane header button management
    void rebuildLaneHeaderButtons();
    void positionLaneHeaderButtons();

    AutoLaneHeaderButtons* findLaneHeaderButtons(AutomationLaneId laneId);

    // Indentation
    static constexpr int INDENT_WIDTH = 8;
    static constexpr int COLLAPSE_BUTTON_SIZE = 10;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackHeadersPanel)
};

}  // namespace magda
