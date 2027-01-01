// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../interaction/ArrangementHitTester.hpp"
#include "../../interaction/SnapBypass.hpp"
#include "../../layout/LayoutConfig.hpp"
#include "../../state/TimelineController.hpp"
#include "../../state/TrackRowExtensions.hpp"
#include "FileDropImport.hpp"
#include "core/AutomationManager.hpp"
#include "core/ClipManager.hpp"
#include "core/ClipTypes.hpp"
#include "core/Config.hpp"
#include "core/GestureRouter.hpp"
#include "core/TempoUtils.hpp"
#include "core/TrackManager.hpp"
#include "core/ViewModeController.hpp"
#include "engine/AudioEngine.hpp"

namespace magda {

// Forward declarations
class TimelineController;
enum class TrackBounceTarget;
class ClipComponent;
class AutomationLaneComponent;

class TrackContentPanel : public juce::Component,
                          public juce::TooltipClient,
                          public juce::FileDragAndDropTarget,
                          public juce::DragAndDropTarget,
                          public TimelineStateListener,
                          public TrackManagerListener,
                          public ClipManagerListener,
                          public SelectionManagerListener,
                          public AutomationManagerListener,
                          public ViewModeListener,
                          private ConfigListener,
                          private juce::ChangeListener,
                          private juce::Timer {
  public:
    static constexpr int DEFAULT_TRACK_HEIGHT = 83;
    static constexpr int MIN_TRACK_HEIGHT = 32;
    static constexpr int MAX_TRACK_HEIGHT = 220;

    TrackContentPanel();
    ~TrackContentPanel() override;

    juce::String getTooltip() override;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;

    /** The bounds of the visible clips that meet @p within, in this panel's coordinates. */
    juce::RectangleList<int> getVisibleClipBounds(juce::Rectangle<int> within) const;
    void resized() final;

    // Keyboard handling
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    // TimelineStateListener implementation
    void timelineStateChanged(const TimelineState& state, ChangeFlags changes) override;

    // TrackManagerListener implementation
    void tracksChanged() final;
    void trackSelectionChanged(magda::TrackId trackId) override;
    void trackPropertyChanged(int trackId) override;
    /// An ARA plugin added or removed changes how the track's clips draw (#1579).
    void trackDevicesChanged(TrackId trackId) override;

    // ClipManagerListener implementation
    void clipsChanged() override;
    void clipPropertyChanged(ClipId clipId) override;
    void clipSelectionChanged(ClipId clipId) override;

    // SelectionManagerListener implementation
    void selectionTypeChanged(SelectionType newType) override;
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>& trackIds) override;

    // ViewModeListener implementation
    void viewModeChanged(ViewMode mode, const AudioEngineProfile& profile) override;

    /** @brief Repaints clip headers, which follow the Track colour style. */
    void configChanged() override {
        repaint();
    }

    // AutomationManagerListener implementation
    void automationLanesChanged() override;
    void automationLanePropertyChanged(AutomationLaneId laneId) override;

    // FileDragAndDropTarget implementation
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    // DragAndDropTarget implementation (plugin drops)
    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragMove(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

    // Set the audio engine reference (called by MainView after construction)
    void setAudioEngine(AudioEngine* engine) {
        audioEngine_ = engine;
    }
    AudioEngine* getAudioEngine() const {
        return audioEngine_;
    }

    // Set the controller reference (called by MainView after construction)
    void setController(TimelineController* controller);
    TimelineController* getController() const {
        return timelineController;
    }

    // Track management
    void selectTrack(int index);
    int getNumTracks() const;
    void setTrackHeight(int trackIndex, int height);
    int getTrackHeight(int trackIndex) const;

    // Zoom management
    void setZoom(double zoom);
    double getZoom() const {
        return currentZoom;
    }
    /** @brief The controller's horizontal scroll, in whole content pixels. */
    double getScrollX() const {
        return scrollX_;
    }
    void setVerticalZoom(double zoom);
    double getVerticalZoom() const {
        return verticalZoom;
    }

    // Timeline properties
    void setTimelineLengthBeats(double lengthBeats);

    // Time display mode and tempo (for grid drawing)
    void setTimeDisplayMode(TimeDisplayMode mode);
    void setTempo(double bpm);
    double getTempo() const {
        return tempoBPM;
    }

    // Get total height of all tracks
    int getTotalTracksHeight() const;

    // Get track Y position
    int getTrackYPosition(int trackIndex) const;

    // Get track index at Y position (for drag-drop)
    int getTrackIndexAtY(int y) const;

    /// The arrangement's lanes in display order. The index space every track
    /// index in this class is expressed in, exposed so a caller can turn one
    /// back into the track it names.
    const std::vector<TrackId>& getVisibleTrackIds() const {
        return visibleTrackIds_;
    }

    // Automation lane management
    static void showAutomationLane(TrackId trackId, AutomationLaneId laneId);
    static void hideAutomationLane(TrackId trackId, AutomationLaneId laneId);
    void toggleAutomationLane(TrackId trackId, AutomationLaneId laneId);
    bool isAutomationLaneVisible(TrackId trackId, AutomationLaneId laneId) const;
    bool getAutomationLaneBounds(AutomationLaneId laneId, juce::Rectangle<int>& bounds) const;
    int getTrackTotalHeight(int trackIndex) const;  // Track + visible automation lanes

    HorizontalMapping mapping() const {
        return {currentZoom, scrollX_, LayoutConfig::TIMELINE_LEFT_PADDING};
    }

    // Beat/pixel conversion (native domain — zoom is ppb). beatsToPixel keeps a clip's true extent.
    int beatsToPixel(double beats) const;
    double pixelToBeats(int pixel) const;
    double secondsToBeats(double timeInSeconds) const;
    double beatsToSeconds(double beats) const;

    /** @brief @p r cut to the panel plus a bleed, so float shapes stay exact at deep zoom (#3569).
     */
    juce::Rectangle<int> cutToView(juce::Rectangle<int> r) const {
        return r.getIntersection(getLocalBounds().expanded(8, 0));
    }

    // Callbacks
    std::function<void(int)> onTrackSelected;

    // Fires on a mouse-wheel gesture over the arrangement body, carrying the
    // action already resolved by GestureRouter (#21). MainView translates it to
    // a scroll/zoom (#26).
    std::function<void(const ResolvedGesture&)> onArrangementGesture;

    // Fires during file-drag with the list of audio filenames that are about
    // to spawn new tracks (empty = clear ghost). Wired by MainView to push
    // ghost-header previews into TrackHeadersPanel.
    std::function<void(const juce::StringArray&)> onGhostHeadersChanged;
    std::function<void(int, int)> onTrackHeightChanged;
    std::function<void(double, double, std::set<int>)>
        onTimeSelectionBeatsChanged;  // startBeats, endBeats, trackIndices
    std::function<void(double, double, std::set<int>, std::set<AutomationLaneId>)>
        onMixedTimeSelectionBeatsChanged;  // clip selection plus explicit automation lanes
    std::function<void(double, double, std::set<int>, std::set<AutomationLaneId>)>
        onAutomationTimeSelectionBeatsChanged;  // automation-only selection
    std::function<void(double)>
        onPlayheadPositionBeatsChanged;                    // Called when playhead is set via click
    std::function<void(ClipId)> onClipRenderRequested;     // Render clip to new file
    std::function<void()> onRenderTimeSelectionRequested;  // Render time selection
    std::function<void()> onInsertTimeRequested;           // Ripple-insert empty time
    std::function<void()> onDuplicateTimeRangeRequested;   // Ripple-duplicate time range
    std::function<void()> onDuplicateLoopRangeRequested;   // Ripple-duplicate the loop region
    std::function<void()> onSplitAllTracksAtCursorRequested;  // Split all clips at edit cursor
    std::function<void()> onCopyTimeRangeRequested;           // Copy the time selection's content
    std::function<void()> onCutTimeRangeRequested;     // Copy time selection, then ripple-delete
    std::function<void()> onDeleteTimeRangeRequested;  // Ripple-delete the time selection
    std::function<void()> onCopyLoopRangeRequested;    // Copy the loop region (all tracks)
    std::function<void()> onCutLoopRangeRequested;     // Copy loop region, then ripple-delete
    std::function<void()> onDeleteLoopRangeRequested;  // Ripple-delete the loop region
    std::function<void()> onPasteRippleRequested;      // Ripple-insert clipboard span, then paste
    std::function<void(ClipId)> onBounceInPlaceRequested;     // Bounce MIDI clip in place
    std::function<void(ClipId)> onBounceToNewTrackRequested;  // Bounce clip to new track
    std::function<void(TrackBounceTarget)> onBounceTimeSelectionRequested;  // #3633
    // Fires while a clip is being dragged/resized. The transparent grid overlay
    // is a sibling stacked above the track viewport; the incremental invalidation
    // from a clip's setBounds doesn't reliably reach it, leaving a trail of grid
    // lines over the vacated area (most visible with audio waveforms). MainView
    // wires this to force a clean overlay repaint each drag tick.
    std::function<void()> onClipDragOverlayRepaint;
    std::function<double(double)>
        snapBeatsToGrid;  // Callback to snap beats to grid (provided by MainView)
    std::function<double(double atBeat)> getGridSpacingBeats;  // Length of the grid cell at atBeat
    // Multi-clip drag methods (public for ClipComponent access)
    void startMultiClipDrag(ClipId anchorClipId, const juce::Point<int>& startPos);
    void updateMultiClipDrag(const juce::Point<int>& currentPos, bool snaps = true);
    bool isCopyingMultipleClips() const {
        return isMovingMultipleClips_ && isMultiClipDuplicating_;
    }
    /// @p keepsOverlap: Cmd at the drop, so what the clips land on is kept (#3664).
    void finishMultiClipDrag(bool keepsOverlap = false);

    // ------------------------------------------------------------------
    // Clip drag destinations (#2179)
    //
    // One resolution of pointer Y to a landing lane, shared by the ghost and
    // the commit, because a ghost that lands where the commit refuses is the
    // bug this exists to end. Public for ClipComponent, which drives the
    // single-clip drag and has to ask the same question the panel's own
    // multi-clip drag asks.
    //
    // The set of lanes that can hold the selection is fixed for the length of
    // the gesture -- the selection does not change mid-drag -- so it is
    // computed once at drag start and every frame after that is a lookup.
    // ------------------------------------------------------------------

    /// Work out which lanes can hold @p movingClips, measured from @p anchorClipId.
    void beginClipDragTargets(const std::vector<ClipId>& movingClips, ClipId anchorClipId);

    /// Forget them. Safe to call when no drag is in progress.
    void endClipDragTargets();

    /// How many usable lanes the selection has travelled for a pointer at @p pointerY.
    int clipDragSlotDelta(int pointerY) const;

    /// Lane a clip from @p originalTrackId lands on; -1 when it cannot move.
    int clipDragTargetLane(TrackId originalTrackId, int slotDelta) const;

    /// The same destination as a track; @p originalTrackId when it cannot move.
    TrackId clipDragTargetTrackId(TrackId originalTrackId, int slotDelta) const;

    // Lower-zone time selection: a ClipComponent hands its lower-half gestures
    // back to the panel so the existing time-selection machinery runs over the
    // clip (the panel's own mouse handlers are private). Events must already be
    // translated into this panel's coordinate space.
    void forwardLowerZoneMouseDown(const juce::MouseEvent& panelEvent) {
        mouseDown(panelEvent);
    }
    void forwardLowerZoneMouseDrag(const juce::MouseEvent& panelEvent) {
        mouseDrag(panelEvent);
    }
    void forwardLowerZoneMouseUp(const juce::MouseEvent& panelEvent) {
        mouseUp(panelEvent);
    }

    // Hit-tests against the active time selection (panel coords). ClipComponent
    // uses these to route selection gestures through the panel.
    bool pointInTimeSelection(int x, int y) const {
        return isOnExistingSelection(x, y);
    }
    bool pointOnTimeSelectionEdge(int x, int y) const {
        bool isLeft = false;
        return isOnSelectionEdge(x, y, isLeft);
    }
    /** @brief How the picked tool divides a lane and its clips. */
    static interaction::ZoneMode zoneMode();
    bool pointInUpperTrackZone(int y) const {
        return isInUpperTrackZone(y);
    }

    bool duplicateSelectedArrangementClips(bool includeAutomation, bool asGhost = false);

    // Keyboard clip moves (#1957). Both take -1/+1 and move the whole selection
    // by one step — one grid unit along the timeline, one track across it —
    // returning false when nothing moved (no arrangement clips selected, or the
    // selection is already against the edge it is being pushed towards).
    bool nudgeSelectedClipsHorizontally(int direction);
    bool nudgeSelectedClipsToAdjacentTrack(int direction);

    // Ghost clip methods (for Alt+drag visual feedback)
    void setClipGhost(ClipId clipId, const juce::Rectangle<int>& bounds, const juce::Colour& colour,
                      double contentOffsetBeats = 0.0);
    void clearClipGhost(ClipId clipId);
    void clearAllClipGhosts();

    /// Where @p clipId's ghost is being drawn, or an empty rectangle if it has
    /// none. The preview a drag is showing, so a test can ask whether it agrees
    /// with where the release actually puts the clip (#2179).
    juce::Rectangle<int> getClipGhostBounds(ClipId clipId) const;

    TimelineController* getTimelineController() const {
        return timelineController;
    }

    /// The lane as it stands mid-drag: model placements, with any clip being
    /// dragged replaced by where it would land. Empty when nothing on the track
    /// is being dragged, which is the caller's cue to ask the model instead.
    std::vector<ClipInfo> previewLaneClips(TrackId trackId) const;

    /// Repaint every clip on one track — a crossfade belongs to a pair, so the
    /// clip that is NOT being dragged has to redraw too (#2003).
    void repaintClipsOnTrack(TrackId trackId);

  private:
    // Controller reference (not owned)
    TimelineController* timelineController = nullptr;

    // Audio engine reference for recording previews (not owned)
    AudioEngine* audioEngine_ = nullptr;

    // Layout: use LayoutConfig::TIMELINE_LEFT_PADDING directly

    struct TrackLane {
        bool selected = false;
        int height = DEFAULT_TRACK_HEIGHT;
        int accessoryHeight = 0;  // Matches the header's extension accessories (#3577)

        TrackLane() = default;
        ~TrackLane() = default;
    };

    std::vector<std::unique_ptr<TrackLane>> trackLanes;
    TrackRowParts<TrackLaneOverlay> overlays_;
    std::vector<TrackId> visibleTrackIds_;  // Track IDs in display order
    int selectedTrackIndex = -1;
    double currentZoom = 1.0;   // horizontal zoom in pixels per beat
    double scrollX_ = 0.0;      // the controller's horizontal scroll, whole pixels
    double verticalZoom = 1.0;  // track height multiplier
    double timelineLengthBeats_ = 0.0;
    /// The timeline's length in beats, as the timeline state holds it.
    double timelineLengthBeats() const;
    ViewMode currentViewMode_ = ViewMode::Arrange;

    // Time display mode and tempo (for grid drawing)
    TimeDisplayMode displayMode = TimeDisplayMode::BarsBeats;
    double tempoBPM = DEFAULT_BPM;
    TimeSignatureMap timeSignatures_;
    std::vector<TimelineMarker> markers_;

    // Repaint only the visible viewport area (avoids invalidating 65000+ px at high zoom)
    void repaintVisible();
    void repaintVisiblePortion(const juce::Rectangle<int>& rect);

    // Helper methods
    void paintTrackLane(juce::Graphics& g, const TrackLane& lane, juce::Rectangle<int> area,
                        bool isSelected, int trackIndex);
    void paintEditCursor(juce::Graphics& g);
    void paintMarkerGuides(juce::Graphics& g);
    void paintRecordingPreviews(juce::Graphics& g);
    juce::Rectangle<int> getTrackLaneArea(int trackIndex) const;
    /** @brief Below the lane, level with the header's extension accessories. */
    juce::Rectangle<int> getAccessoryStripArea(int trackIndex) const;
    /** @brief The lane and its accessory strip, without automation lanes. */
    int getTrackRowHeight(int trackIndex) const;
    void syncOverlays();
    void layoutOverlays();
    void extensionsChanged();

    // Mouse handling
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void showEmptySpaceContextMenu(const juce::MouseEvent& event);

    // Mouse interaction constants and state
    static constexpr int DRAG_THRESHOLD = 3;  // Pixels of movement to distinguish click from drag
    int mouseDownX = 0;
    int mouseDownY = 0;
    bool pressInUpperZone_ = false;  ///< From the press, as a held tool key may be released.

    // Selection state
    bool isCreatingSelection = false;
    double selectionStartBeats = -1.0;
    double selectionEndBeats = -1.0;

    // Per-track selection state
    bool isShiftHeld = false;
    int selectionStartTrackIndex = -1;
    int selectionEndTrackIndex = -1;

    // Move selection state
    bool isMovingSelection = false;
    double moveDragStartBeats = -1.0;
    double moveSelectionOriginalStartBeats = -1.0;
    double moveSelectionOriginalEndBeats = -1.0;
    std::set<int> moveSelectionOriginalTracks;

    // Clips being moved with time selection
    struct TimeSelectionClipInfo {
        ClipId clipId = INVALID_CLIP_ID;
        double originalStartBeat = 0.0;
    };
    std::vector<TimeSelectionClipInfo> clipsInTimeSelection_;
    bool needsSplitOnFirstDrag_ = false;
    /// The copy-drag modifier turns a selection move into a copy of the selected slice (#3308).
    bool isCopyingSelection_ = false;
    interaction::SnapBypass snapBypass_;
    void splitClipsAtSelectionBoundaries();
    void captureClipsInTimeSelection();
    void moveClipsWithTimeSelection(double deltaBeats);
    void commitClipsInTimeSelection(double deltaBeats, bool keepsOverlap = false);
    /** @brief Ghost each captured clip's selected slice at its drop position. */
    void previewSelectionCopy(double deltaBeats);
    /** @brief Copy each captured clip's selected slice @p deltaBeats later, leaving it whole. */
    void commitSelectionCopy(double deltaBeats, bool keepsOverlap = false);

    // Clips captured during time selection resize (for trim-on-drag)
    struct ClipOriginalData {
        double originalStartBeat = 0.0;
        double originalLengthBeats = 0.0;
        TrackId originalTrackId = INVALID_TRACK_ID;
    };
    std::unordered_map<ClipId, ClipOriginalData> originalClipsInSelection_;

    // Edit cursor blink state
    bool editCursorBlinkVisible_ = true;

    // One-shot flag: true once the recording-preview paint loop has been
    // kicked off for the current record session. paintRecordingPreviews
    // self-schedules subsequent repaints, so we only need a single wake.
    bool recordingPreviewWakeIssued_ = false;
    static constexpr int EDIT_CURSOR_BLINK_MS = 500;  // Blink interval

    // Timer callback for edit cursor blinking
    void timerCallback() override;

    // Helper to check if a position is in a selectable area
    bool isInSelectableArea(int x, int y) const;
    bool isOnExistingSelection(int x, int y) const;
    bool isOnSelectionEdge(int x, int y, bool& isLeftEdge) const;

    // If the click lands on an active time selection (interior or edge), set up
    // the move/resize-selection drag and return true. Works in either track zone
    // so the selected portion of a clip can be grabbed and dragged to trim it.
    bool tryBeginTimeSelectionGrab(const juce::MouseEvent& event);
    /// Drag the grabbed edge of the time selection to the mouse. Clips stay as they are.
    void resizeTimeSelection(const juce::MouseEvent& event);

    // Clip management
    std::vector<std::unique_ptr<ClipComponent>> clipComponents_;
    void rebuildClipComponents();
    void updateClipComponentPositions();
    void updateClipOverlapRanges();
    /** @brief Match child z-order to the lane stacking order (#2003) without a rebuild. */
    void restackClipComponents();
    void createClipFromTimeSelection();  // Called on double-click with selection
    void createMidiClipAtPosition(TrackId trackId, double startBeat);
    void createMidiClipFromBeatRange(TrackId trackId, double startBeat, double endBeat);
    double snappedBeatForPixel(int x) const;
    ClipComponent* getClipComponentAt(int x, int y) const;

    // Toolbar edit tools: Slice, Glue and Erase act on the clip under the pointer
    bool handleToolMouseDown(const juce::MouseEvent& event);
    bool clipIsEditable(ClipId clipId) const;
    void eraseClipAt(int x, int y);
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    bool isErasingSweep_ = false;

    // Shift-drag clip drawing
    bool isDrawingClip_ = false;
    TrackId drawingClipTrackId_ = INVALID_TRACK_ID;
    int drawingClipTrackIndex_ = -1;
    double drawingClipStartBeat_ = 0.0;
    double drawingClipEndBeat_ = 0.0;
    void paintClipDrawPreview(juce::Graphics& g);

    // Automation lane management
    struct AutomationLaneEntry {
        TrackId trackId = INVALID_TRACK_ID;
        AutomationLaneId laneId = INVALID_AUTOMATION_LANE_ID;
        std::unique_ptr<AutomationLaneComponent> component;
    };
    std::vector<AutomationLaneEntry> automationLaneComponents_;
    std::unordered_map<TrackId, std::vector<AutomationLaneId>> visibleAutomationLanes_;

    void syncAutomationLaneVisibility();
    void rebuildAutomationLaneComponents();
    void updateAutomationLanePositions();
    int getVisibleAutomationLanesHeight(TrackId trackId) const;
    bool getAutomationLaneStripAtY(int y, int& trackIndex, AutomationLaneId& laneId) const;

    // ========================================================================
    // Marquee Selection State
    // ========================================================================
    enum class DragType {
        None,
        TimeSelection,
        Marquee,
        MoveSelection,
        ResizeSelectionLeft,
        ResizeSelectionRight
    };
    DragType currentDragType_ = DragType::None;
    bool isMarqueeActive_ = false;
    juce::Rectangle<int> marqueeRect_;
    juce::Point<int> marqueeStartPoint_;
    std::unordered_set<ClipId> marqueePreviewClips_;  // Clips highlighted during marquee
    static constexpr int DRAG_START_THRESHOLD = 3;    // Pixels before drag starts

    // Track zone detection - upper half = marquee, lower half = time selection
    bool isInUpperTrackZone(int y) const;
    // Snapshot of selection + lane geometry for the shared hit tester
    // (#1719), which drives the cursor (and, later, gesture dispatch).
    interaction::PanelSnapshot makePanelHitSnapshot(int x, int y) const;
    void updateCursorForPosition(int x, int y);
    // True where an Alt+drag would start drawing a clip (empty lane area).
    bool canDrawClipAt(int x, int y);
    // Reactive recompute (#1720): re-derive the cursor from the current
    // mouse position when hit-test inputs change without a mouse event
    // (time selection). No-op unless idle-hovering the panel.
    void refreshCursorFromMouse();
    void modifierKeysChanged(const juce::ModifierKeys& modifiers) override;

    // Marquee methods
    void startMarqueeSelection(const juce::Point<int>& startPoint);
    void updateMarqueeSelection(const juce::Point<int>& currentPoint);
    void finishMarqueeSelection(bool addToSelection);
    std::unordered_set<ClipId> getClipsInRect(const juce::Rectangle<int>& rect) const;
    void paintMarqueeRect(juce::Graphics& g);
    void updateMarqueeHighlights();
    bool checkIfMarqueeNeeded(const juce::Point<int>& currentPoint) const;

    // ========================================================================
    // Multi-Clip Drag State
    // ========================================================================
    bool isMovingMultipleClips_ = false;
    ClipId anchorClipId_ = INVALID_CLIP_ID;
    struct ClipDragInfo {
        ClipId clipId = INVALID_CLIP_ID;
        double originalStartBeat = 0.0;
        TrackId originalTrackId = INVALID_TRACK_ID;
        int originalTrackIndex = -1;
    };
    std::vector<ClipDragInfo> multiClipDragInfos_;
    juce::Point<int> multiClipDragStartPos_;
    double multiClipDragStartScrollX_ = 0.0;
    double multiClipDragStartBeat_ = 0.0;
    double multiClipDragDeltaBeats_ =
        0.0;  // Stored during drag, used at commit — no pixel round-trip
    // Offset in usable-lane slots rather than in raw track indices (#2179):
    // one delta has to mean the same travel for every clip in the selection,
    // and a lane the selection cannot land on is not travel. Stored during the
    // drag and reused at commit — no pixel round-trip.
    int multiClipDragSlotDelta_ = 0;

    // Lanes this drag may land on, in display order, fixed at drag start.
    // Empty means vertical movement is pinned: nothing in the stack can hold
    // what is being dragged, which needs no case of its own.
    std::vector<TrackId> clipDragHostTrackIds_;
    std::vector<int> clipDragHostLanes_;  // their indices into visibleTrackIds_
    int clipDragAnchorSlot_ = -1;         // where the gesture started, in slots
    int clipDragMinSlot_ = 0;             // topmost and bottommost slots the
    int clipDragMaxSlot_ = 0;             // selection occupies, for block clamping

    /// Slot @p trackId occupies in the current drag's host set; -1 if it has none.
    int clipDragSlotOfTrack(TrackId trackId) const;

    /// The row @p pointerY falls in, counting a track's automation lanes as part
    /// of that track's row and clamping to the ends of the stack. -1 only when
    /// there are no rows at all.
    int clipDragRowAtY(int pointerY) const;

    // Multi-clip Alt+drag duplicate state
    bool isMultiClipDuplicating_ = false;
    bool isMultiClipGhosting_ = false;  // the copies join their sources' link groups
    std::vector<ClipId> multiClipDuplicateIds_;

    // Ghost clip rendering during Alt+drag
    struct ClipGhost {
        ClipId clipId = INVALID_CLIP_ID;
        juce::Rectangle<int> bounds;
        juce::Colour colour;
        double contentOffsetBeats = 0.0;  // where a slice ghost starts in its clip
    };
    std::vector<ClipGhost> clipGhosts_;
    void paintClipGhosts(juce::Graphics& g);

    // Multi-clip drag methods (private helper)
    void cancelMultiClipDrag();

    // ========================================================================
    // Plugin Drag-and-Drop State
    // ========================================================================
    bool showPluginDropOverlay_ = false;
    int pluginDropTrackIndex_ = -1;  // -1 = empty area (new track)
    int viewWidth_ = 0;              // Set by MainView: the panel is as wide as the view
    int minHeight_ = 0;              // Floor set by MainView so DnD works below last track

  public:
    void setViewWidth(int w) {
        viewWidth_ = w;
    }

    void setMinHeight(int h) {
        minHeight_ = h;
    }

  private:
    // ========================================================================
    // File Drag-and-Drop State
    // ========================================================================
    bool showDropIndicator_ = false;
    double dropInsertBeat_ = 0.0;
    int dropTargetTrackIndex_ = -1;
    std::vector<FileDropGhost> fileDropGhosts_;

    // Drop-feedback / import helpers shared by the OS file-drop path
    // (FileDragAndDropTarget) and the in-app drop path (DragAndDropTarget with
    // {type:"files", paths:[...]}). The in-app path exists because JUCE's
    // OS-level DnD does not work on Linux/Wayland.
    double snappedDropBeat(int x) const;  // the beat a file drop at x lands on
    void beginFilesDropFeedback(const juce::StringArray& files, int x, int y);
    void updateFilesDropFeedback(int x, int y);
    void endFilesDropFeedback();
    void importFilesAtPosition(const juce::StringArray& files, int x, int y);
    static juce::StringArray extractFilePathsFromDescription(const juce::var& description);

    // Group track extent cache — avoids walking all descendants every paint
    struct GroupExtent {
        double earliest = 0.0;  // beats
        double latest = 0.0;    // beats
        bool hasClips = false;
    };
    std::unordered_map<TrackId, GroupExtent> groupExtentCache_;

    /// The track properties a lane and its clips draw; any other change repaints nothing.
    struct LaneLook {
        TrackType type{};
        bool frozen = false;
        TrackPlaybackMode playbackMode{};
        juce::uint32 colour = 0;
        bool operator==(const LaneLook&) const = default;
    };
    std::unordered_map<TrackId, LaneLook> laneLooks_;
    bool groupExtentCacheDirty_ = true;
    void rebuildGroupExtentCache();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackContentPanel)
};

}  // namespace magda
