// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../components/tracks/ChordFoldControls.hpp"
#include "../components/tracks/TrackSeparatorView.hpp"
#include "../utils/TrackNamesSnapshot.hpp"
#include "audio/MidiBridge.hpp"
#include "audio/io/AudioIOControl.hpp"
#include "core/ClipManager.hpp"
#include "core/Config.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackManager.hpp"
#include "core/ViewModeController.hpp"
#include "project/ProjectManager.hpp"

namespace magda {

class TimelineController;
class AudioEngine;
class MainViewScrollContainer;
class PinnedSectionDivider;

/**
 * @brief Session view - Ableton-style clip launcher grid
 *
 * Track columns of header, clip slots, stop button and mixer strip, with the scenes
 * column on the right.
 */
class ClipSlotButton;
class SessionStopButton;
class AddSceneCell;
class TrackWidthPresetButtons;

class SessionView : public juce::Component,
                    public juce::FileDragAndDropTarget,
                    public juce::DragAndDropTarget,
                    public juce::Timer,
                    public TrackManagerListener,
                    public ClipManagerListener,
                    public ProjectManagerListener,
                    public SelectionManagerListener,
                    public MidiBridge::Listener,
                    private HardwareChannels::Listener,
                    private ConfigListener {
  public:
    SessionView();
    ~SessionView() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() final;
    void lookAndFeelChanged() override;

    // Timer callback for meter updates
    void timerCallback() override;

    /// Rebuilds on being shown if a track was renamed since the last build.
    void visibilityChanged() override;

    // TrackManagerListener
    void tracksChanged() override;
    void midiDeviceListChanged() override;

    /** @brief Rebuild the strips' routing menus against what is open now (#2748). */
    void hardwareChannelsChanged() override;
    void trackPropertyChanged(int trackId) override;
    void trackDevicesChanged(TrackId trackId) override;
    void masterChannelChanged() override;
    void trackSelectionChanged(TrackId trackId) override;

    // ClipManagerListener
    void clipsChanged() override;
    void clipPropertyChanged(ClipId clipId) override;
    void clipSelectionChanged(ClipId clipId) override;
    void clipPlaybackStateChanged(ClipId clipId) override;

    // ProjectManagerListener
    void projectOpened(const ProjectInfo& info) override;
    void projectPropertiesChanged() override;

    // SelectionManagerListener
    void selectionTypeChanged(SelectionType newType) override;
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>& trackIds) override;
    void multiClipSelectionChanged(const std::unordered_set<ClipId>& clipIds) override;

    // FileDragAndDropTarget
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    // DragAndDropTarget (internal JUCE drags: plugins from browser, clip slot drags)
    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragMove(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

    /** Set each sounding session clip's playhead, in clip-elapsed beats (looped). */
    void setSessionPlayheadPositions(const std::unordered_map<ClipId, double>& positions);

    /** Set the timeline controller for tempo access. */
    void setTimelineController(TimelineController* controller) {
        timelineController_ = controller;
    }

    /** Set the audio engine for metering. */
    void setAudioEngine(AudioEngine* engine);

    /** Duplicate selected session clips to the next empty scene below each source. */
    bool duplicateSelectedSessionClips();

  private:
    // Scroll offsets (synced with grid scroll)
    int trackHeaderScrollOffset = 0;
    int sceneButtonScrollOffset = 0;

    // Grid configuration
    static constexpr int DEFAULT_NUM_SCENES = 8;
    static constexpr int GRID_PADDING = 8;
    static constexpr int TRACK_HEADER_HEIGHT = 24;
    static constexpr int SCENE_BUTTON_WIDTH = 120;
    static constexpr int DEFAULT_CLIP_SLOT_WIDTH = 96;
    static constexpr int MIN_TRACK_WIDTH = 60;
    static constexpr int MAX_TRACK_WIDTH = 300;
    static constexpr int CLIP_SLOT_HEIGHT = 22;
    static constexpr int CLIP_SLOT_MARGIN = 2;
    static constexpr int TRACK_SEPARATOR_WIDTH = 6;  // the gap between columns
    static constexpr int ROW_GAP = 6;
    static constexpr int STOP_ROW_HEIGHT = 28;
    static constexpr int MIXER_STRIP_HEIGHT = 68;
    static constexpr int RECORD_MONITOR_ROW_HEIGHT = 26;
    int dragStartTrackWidth_ = DEFAULT_CLIP_SLOT_WIDTH;
    static constexpr int ADD_SCENE_BUTTON_HEIGHT = CLIP_SLOT_HEIGHT;

    int numScenes_ = DEFAULT_NUM_SCENES;

    // Per-track column widths
    std::vector<int> trackColumnWidths_;
    /** @brief A column's left edge in grid content coordinates. A pinned column's moves with the
        tracks' scroll offset, to hold still on screen, and against its own. */
    int getTrackX(int trackIndex) const;
    int getTrackIndexAtX(int x) const;

    // The aux columns come last in visibleTrackIds_ and hold still beside the master
    // while the rest scroll beneath them (#3228).
    static constexpr int PINNED_SPACER_WIDTH = 16;
    static constexpr int GROUP_STRIP_HEIGHT = 5;
    int firstPinnedIndex_ = 0;
    int scrollingAreaWidth_ = 0;  // Of the grid viewport, what is left of the pinned section
    int pinnedVisibleWidth_ = 0;  // The pinned columns' area, right of the spacer
    int pinnedScrollOffset_ = 0;
    int laidOutAuxWidth_ = 0;  // The configured width at the last layout
    bool isPinnedColumn(int trackIndex) const;
    int getScrollingTracksWidth() const;
    int getPinnedColumnsWidth() const;
    /** @brief The pinned columns' area in grid content coordinates. */
    int getPinnedAreaX() const;
    /** @brief What shows of a section's columns, in the rows' own coordinates. */
    juce::Range<int> visibleSectionRange(bool pinned) const;
    void setPinnedScrollOffset(int offset);
    /** @brief Scrolls the pinned columns sideways. When false, @p wheel is what is left for the
        grid to use. */
    bool scrollPinnedColumns(const juce::MouseEvent& event, juce::MouseWheelDetails& wheel);
    std::unique_ptr<MainViewScrollContainer> pinnedScroll_;
    std::unique_ptr<PinnedSectionDivider> pinnedDivider_;
    /** @brief Where a dragged header's section ends: its drop index for "after the last one". */
    int headerDragSectionEnd() const;
    /** @brief A strip in the group's colour over its children, in the gutter above the headers. */
    void paintGroupStrips(juce::Graphics& g);
    void repaintGroupStrips();
    /** @brief The last column inside the group at @p column, or that column when it shows none. */
    int lastColumnOfGroup(int column) const;
    void paintSelectedGroupRims(juce::Graphics& g);
    void updateTrackShades();
    std::unordered_map<TrackId, float> trackShades_;
    bool isSeparatorColumn(int column) const;
    bool isFoldedChordColumn(int column) const;
    /** @brief A separator or the folded chord track: one strip, no per-row controls. */
    bool isStripOnlyColumn(int column) const;
    /** @brief Sets every column to a width, but for strip-only ones, which keep their own. */
    void setAllColumnWidths(int width);

    // Holds a row's pinned columns, clipped, over the columns that scroll beneath them.
    class PinnedBackdrop;
    enum PinnedRow { HeaderRow, GridRow, StopRow, SendRow, IORow, FaderRow, NumPinnedRows };
    std::array<std::unique_ptr<PinnedBackdrop>, NumPinnedRows> pinnedBackdrops_;
    void layoutPinnedSection();
    void movePinnedColumnsIntoBackdrops();
    /** @brief Whether a column shows anything in the routing and send rows. */
    bool columnHasRoutingRows(int column) const;
    std::vector<juce::Range<int>> columnCards(int firstIndex, int endIndex, int originX) const;
    void layoutColumnSlots(int trackIndex);

    // Separator columns: hidden per-row components keep every per-track vector
    // indexed alike, and this one view runs the height of the rows.
    std::vector<std::pair<int, std::unique_ptr<TrackSeparatorView>>> separatorViews_;

    std::unique_ptr<FoldedChordStrip> foldedChordStrip_;
    int foldedChordColumn_ = -1;
    int chordUnfoldedWidth_ = DEFAULT_CLIP_SLOT_WIDTH;

    std::uint64_t masterCursor_ = 0;  // into TrackMeters::master

    // Track headers (dynamic based on TrackManager) - TextButton for clickable groups
    std::vector<std::unique_ptr<juce::TextButton>> trackHeaders;

    // Clip slots grid [track][scene] - dynamic tracks and scenes
    std::vector<std::vector<std::unique_ptr<juce::TextButton>>> clipSlots;

    // Scene launch buttons
    std::vector<std::unique_ptr<juce::TextButton>> sceneButtons;

    // SCENES label (top-right corner)
    class ScenesLabel;
    std::unique_ptr<ScenesLabel> scenesLabel_;

    // Stop row: one button per track, STOP ALL in the scenes column
    class StopRowContainer;
    std::unique_ptr<StopRowContainer> stopRowContainer_;
    std::vector<std::unique_ptr<SessionStopButton>> trackStopButtons_;
    std::unique_ptr<SessionStopButton> stopAllButton_;

    // Dashed "+" row below the last scene
    std::vector<std::unique_ptr<AddSceneCell>> addSceneCells_;
    std::unique_ptr<AddSceneCell> sceneColumnAddCell_;

    // Scene selected from its name; outlines the scene's row of slots
    int selectedScene_ = -1;
    void selectScene(int sceneIndex);
    void clearSceneSelection();

    // Session-specific left-edge rail for mixer-row visibility. It intentionally
    // omits mixer-only analyzer / mini-chain controls.
    class SessionToggleRail;
    std::unique_ptr<SessionToggleRail> toggleRail_;
    void syncMixerVisibilityFromConfig();

    // Grid content holding the clip slots
    class GridContent;
    class GridViewport;
    std::unique_ptr<GridViewport> gridViewport;
    std::unique_ptr<GridContent> gridContent;
    std::unique_ptr<MainViewScrollContainer> scrollContainer_;
    void viewportScrolled(bool horizontal, double rangeStart);

    // Clipping containers for headers and scene buttons
    class HeaderContainer;
    class SceneContainer;
    std::unique_ptr<HeaderContainer> headerContainer;
    std::unique_ptr<SceneContainer> sceneContainer;

    class ResizeHandle;

    // Per-track column resize handles (positioned at right edge of each header)
    std::vector<std::unique_ptr<ResizeHandle>> trackResizeHandles_;

    // I/O routing row (between stop buttons and fader row, toggleable)
    class MiniIOStrip;
    class IOContainer;
    std::unique_ptr<IOContainer> ioContainer_;
    std::vector<std::unique_ptr<MiniIOStrip>> trackIOStrips_;
    bool ioRowVisible_ = false;
    static constexpr int IO_ROW_HEIGHT = 48;  // Two 22px field rows and their gap.

    // Send section (between stop buttons and IO row, toggleable)
    class MiniSendStrip;
    class SendSectionContainer;
    std::unique_ptr<SendSectionContainer> sendSectionContainer_;
    juce::Rectangle<int> masterSendCard_;  // The master column's empty card in the sends row
    std::unique_ptr<ResizeHandle> sendResizeHandle_;
    std::vector<std::unique_ptr<juce::Viewport>> trackSendViewports_;
    std::vector<std::unique_ptr<MiniSendStrip>> trackSendStrips_;
    bool sendRowVisible_ = false;
    static constexpr int MIN_SEND_SECTION_HEIGHT = 20;
    static constexpr int MAX_SEND_SECTION_HEIGHT = 200;
    int sendSectionHeight_ = 54;
    int dragStartSendHeight_ = 54;

    bool recordMonitorVisible_ = true;
    void showMixerContextMenu();

    // Fader row at bottom of each track column - MiniChannelStrip per track
    class FaderContainer;
    std::unique_ptr<FaderContainer> faderContainer;
    class MiniChannelStrip;
    std::vector<std::unique_ptr<MiniChannelStrip>> trackMiniStrips_;

    // Master strip (in scene column area of fader row)
    class MiniMasterStrip;
    std::unique_ptr<MiniMasterStrip> masterStrip_;
    std::unique_ptr<TrackWidthPresetButtons> widthPresets_;

    void rebuildTracks();
    /** @brief Places every per-track column component at the current horizontal scroll. */
    void layoutTrackColumns();
    void layoutSceneColumn();
    void configChanged() override;
    void applyThemeColours();
    void setupSceneButtons();
    void syncScenesFromProject(const ProjectInfo& info);
    void addScene();
    void removeScene();
    void removeSceneAsync(int sceneIndex);

    void wireClipSlotCallbacks(ClipSlotButton& slot, int trackIndex, int sceneIndex);
    void onClipSlotClicked(int trackIndex, int sceneIndex, juce::ModifierKeys mods);
    // Shift+click range select: rectangle of slots between the anchor clip's
    // cell and the clicked cell
    void rangeSelectSlots(int trackIndex, int sceneIndex, ClipId clickedClipId);
    void onPlayButtonClicked(int trackIndex, int sceneIndex);
    void onSceneLaunched(int sceneIndex);
    void triggerGroupScene(TrackId groupId, int sceneIndex);
    void openClipEditor(int trackIndex, int sceneIndex);
    void onCreateMidiClipClicked(int trackIndex, int sceneIndex);
    ClipId duplicateSessionClipToNextEmptyScene(ClipId clipId);
    static bool deleteSelectedSessionClips();

    // View mode state
    const ViewMode currentViewMode_ = ViewMode::Live;  // the only mode the view is on screen in
    TrackNamesSnapshot namesAtBuild_;
    std::vector<TrackId> visibleTrackIds_;

    // Selection
    static void selectTrack(TrackId trackId);
    void updateHeaderSelectionVisuals();

    // Clip slot display
    void updateClipSlotAppearance(int trackIndex, int sceneIndex);
    void updateAllClipSlots();

    // Scene-button icons: play when any track has a clip in that scene,
    // stop when the row is fully empty (acts as a row-stop affordance).
    void updateSceneButtonIcon(int sceneIndex);
    void updateAllSceneButtonIcons();

    // Drag & drop state (file drops)
    int dragHoverTrackIndex_ = -1;
    int dragHoverSceneIndex_ = -1;

    // Plugin drag-and-drop state (internal JUCE drags)
    int pluginDropTrackIndex_ = -1;
    bool showPluginDropOverlay_ = false;
    std::unique_ptr<juce::Label> dragGhostLabel_;
    /** @brief Row of a track in the visible order, or -1 when it is not shown. */
    int trackIndexOf(TrackId trackId) const;

    void updateDragHighlight(int x, int y);
    void clearDragHighlight();
    void updateDragGhost(const juce::StringArray& files, int trackIndex, int sceneIndex);
    void clearDragGhost();

    // The media browser delivers sample drags as an internal {type:"files"}
    // payload rather than an OS file-drag on Linux, where JUCE has no Wayland
    // DnD and same-app X11 drags are unreliable. These forward such a payload to
    // the FileDragAndDropTarget handlers, returning true when they consume the
    // event. On macOS/Windows samples arrive via the OS file-drag (filesDropped)
    // directly, so these return false there unless the drag was one of the
    // internal ones the DB browser starts on every platform (preset rows).
    // See InternalFileDrag.hpp.
    bool acceptsInternalFilesDrag(const SourceDetails& details);
    bool handleInternalFilesDragEnter(const SourceDetails& details);
    bool handleInternalFilesDragMove(const SourceDetails& details);
    bool handleInternalFilesDragExit(const SourceDetails& details);
    bool handleInternalFilesDrop(const SourceDetails& details);

    // Track header drag-and-drop (reorder / drop into group)
    enum class HeaderDropType { None, BetweenTracks, OntoGroup };
    int headerDragIndex_ = -1;
    int headerDragStartX_ = 0;
    bool headerIsDragging_ = false;

    // Captured at the start of a track-header click (TrackHeaderButton's
    // mouseDown) and consumed in its onClick. We can't read modifiers in
    // onClick directly because TextButton drops them, and we want
    // Cmd/Shift+click to drive multi-selection rather than the default
    // single-select + collapse-toggle.
    bool lastHeaderClickCmd_ = false;
    bool lastHeaderClickShift_ = false;
    HeaderDropType headerDropType_ = HeaderDropType::None;
    int headerDropIndex_ = -1;
    static constexpr int HEADER_DRAG_THRESHOLD = 5;
    void calculateHeaderDropTarget(int mouseX);
    bool canDropIntoGroup(int draggedIndex, int targetIndex) const;
    void executeHeaderDrop();
    void resetHeaderDragState();
    void paintHeaderDragFeedback(juce::Graphics& g);
    void updateControllerSceneWindowHighlight();
    void paintControllerSceneWindowHighlight(juce::Graphics& g);

    int controllerSceneOffset_ = -1;
    int controllerSceneCount_ = 0;
    std::uint64_t controllerSceneWindowRevision_ = 0;

    struct MidiActivity {
        std::uint32_t lastCounter = 0;
        int holdFrames = 0;
        float level = 0.0f;
    };
    std::unordered_map<TrackId, MidiActivity> headerMidiActivity_;
    void updateHeaderMidiActivity();

    // Each sounding session clip's playhead, in clip-elapsed beats (looped).
    std::unordered_map<ClipId, double> clipPlayheadBeats_;
    /// The clip a play click launched, selected once it sounds rather than at
    /// the click: the editor follows the clip that is playing, not the one
    /// waiting for its bar (#2674).
    ClipId pendingEditorClip_ = INVALID_CLIP_ID;

    // Timeline controller for tempo access (not owned)
    TimelineController* timelineController_ = nullptr;

    // Audio engine for metering (not owned)
    AudioEngine* audioEngine_ = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SessionView)
};

}  // namespace magda
