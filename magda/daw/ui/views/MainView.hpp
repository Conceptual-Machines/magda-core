// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <map>
#include <memory>

#include "../components/common/DraggableValueLabel.hpp"
#include "../components/common/GridOverlayComponent.hpp"
#include "../components/common/SvgButton.hpp"
#include "../components/mixer/RoutingSelector.hpp"
#include "../components/navigation/MainViewScrollContainer.hpp"
#include "../components/timeline/MarkerLaneComponent.hpp"
#include "../components/timeline/TimelineComponent.hpp"
#include "../components/tracks/TrackContentPanel.hpp"
#include "../components/tracks/TrackHeadersPanel.hpp"
#include "../layout/LayoutConfig.hpp"
#include "../state/ModeContent.hpp"
#include "../state/TimelineController.hpp"
#include "ExpandedFaceplateHost.hpp"
#include "audio/TrackMeters.hpp"
#include "audio/io/HardwareChannels.hpp"
#include "core/AutomationManager.hpp"
#include "core/GestureRouter.hpp"
#include "core/TrackManager.hpp"
#include "core/ViewModeController.hpp"

namespace magda {

// Forward declaration
class AudioEngine;
enum class TrackBounceTarget;
class CurrentEditToolButton;
struct ProjectInfo;
class SongNavigatorPanel;
enum class PinnedBand;
class PinnedAutomationHeaderPanel;
class PinnedAutomationContentPanel;
class LevelMeter;

class MainView : public juce::Component,
                 public juce::TooltipClient,
                 public juce::ScrollBar::Listener,
                 public juce::Timer,
                 public TimelineStateListener,
                 public TrackManagerListener,
                 public ViewModeListener,
                 private juce::ChangeListener {
  public:
    MainView(AudioEngine* audioEngine = nullptr);
    ~MainView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

    // Zoom and scroll controls
    void setHorizontalZoom(double zoomFactor);
    void applyInitialZoomForProject(const ProjectInfo& info);
    void scrollToTrack(int trackIndex);

    // Track management
    void selectTrack(int trackIndex);

    // Arrangement controls
    void toggleArrangementLock();
    bool isArrangementLocked() const;

    // Loop controls
    void setLoopEnabled(bool enabled);

    // Snap controls
    void syncSnapState();

    // Zoom accessors
    double getHorizontalZoom() const {
        return horizontalZoom;
    }

    // Callbacks for external components
    std::function<void(double, double, bool)>
        onLoopRegionChanged;  // (startBeats, endBeats, loopEnabled)
    std::function<void(double, double)>
        onPlayheadPositionChanged;  // (beats, seconds through the tempo map)
    std::function<void(double, double, bool)>
        onTimeSelectionChanged;  // (startBeats, endBeats, hasSelection)
    std::function<void(double, double, bool, bool)>
        onPunchRegionChanged;  // (startBeats, endBeats, punchInEnabled, punchOutEnabled)
    std::function<void(double)> onEditCursorChanged;  // (beats)
    std::function<void(bool, int, int, bool)>
        onGridQuantizeChanged;                   // (autoGrid, numerator, denominator, isBars)
    std::function<void(double)> onTempoChanged;  // (bpm)
    std::function<void(const TimeSignatureMap&)> onTimeSignatureChanged;
    std::function<void(TimeSignatureChanges)> onTimeSignatureChangesEdited;  // In the ruler
    std::function<void(ClipId)> onClipRenderRequested;        // Render clip to new file
    std::function<void()> onRenderTimeSelectionRequested;     // Render time selection
    std::function<void()> onTrackChainRequested;              // A track header was double-clicked
    std::function<void()> onInsertTimeRequested;              // Ripple-insert empty time
    std::function<void()> onDuplicateTimeRangeRequested;      // Ripple-duplicate time range
    std::function<void()> onDuplicateLoopRangeRequested;      // Ripple-duplicate the loop region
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

    // ScrollBar::Listener implementation
    void scrollBarMoved(juce::ScrollBar* scrollBarThatHasMoved, double newRangeStart) override;

    // TimelineStateListener implementation
    void timelineStateChanged(const TimelineState& state, ChangeFlags changes) override;

    // TrackManagerListener implementation
    void tracksChanged() override;
    void masterChannelChanged() override;

    // ViewModeListener implementation
    void viewModeChanged(ViewMode mode, const AudioEngineProfile& profile) override;

    // Timer implementation (for metering updates)
    void timerCallback() override;

    // Access to the arrangement clip surface (for command handlers — it owns
    // the display track order the keyboard clip moves step through)
    TrackContentPanel* getTrackContentPanel() {
        return trackContentPanel.get();
    }

    // Access to the timeline controller (for child components)
    TimelineController& getTimelineController() {
        return *timelineController;
    }
    const TimelineController& getTimelineController() const {
        return *timelineController;
    }

    // Keyboard handling
    bool keyPressed(const juce::KeyPress& key) override;
    /** @brief Opens the edit tools at the mouse; false while the arrangement is not showing. */
    bool showToolPalette();

    // Mouse handling for zoom
    void mouseDown(const juce::MouseEvent& event) override;
    juce::String getTooltip() override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;

  private:
    std::uint64_t masterCursor_ = 0;  // into TrackMeters::master

    // Timeline state management (single source of truth)
    // IMPORTANT: Must be declared before all components that register as listeners,
    // so it is destroyed AFTER them (C++ reverse destruction order).
    std::unique_ptr<TimelineController> timelineController;

    // Viewport-wide: they draw at the controller's scroll position (#3569).
    std::unique_ptr<MarkerLaneComponent> markerLane;
    std::unique_ptr<TimelineComponent> timeline;

    // Track headers viewport (vertical scroll synced with track content)
    std::unique_ptr<juce::Viewport> trackHeadersViewport;
    std::unique_ptr<TrackHeadersPanel> trackHeadersPanel;

    // Track content viewport (both horizontal and vertical scroll)
    std::unique_ptr<juce::Viewport> trackContentViewport;
    std::unique_ptr<TrackContentPanel> trackContentPanel;

    // Playhead component (always on top)
    class PlayheadComponent;
    std::unique_ptr<PlayheadComponent> playheadComponent;

    // Grid overlay component (vertical time grid lines)
    std::unique_ptr<GridOverlayComponent> gridOverlay;

    // Selection overlay component (for time selection and loop region in track area)
    class SelectionOverlayComponent;
    std::unique_ptr<SelectionOverlayComponent> selectionOverlay;

    // Shared primary-view scrollbar host.
    std::unique_ptr<MainViewScrollContainer> scrollContainer_;

    // Fixed master track row at bottom (matching track panel style)
    class MasterHeaderPanel;
    class MasterOutputPanel;
    class MasterContentPanel;  // legacy "Master Output" placeholder (kept for easy revert)
    std::unique_ptr<MasterHeaderPanel> masterHeaderPanel;
    std::unique_ptr<MasterOutputPanel> masterOutputPanel;
    // Song navigator / minimap occupying the master content strip (issue #1474).
    std::unique_ptr<SongNavigatorPanel> masterContentPanel;

    // A registered mode's content in place of the track area (ModeContent.hpp, #3077).
    ModeContentSlot modeContent_;
    // The mode's own controls in the corner above the track headers (#3610).
    ModeCornerSlot modeCorner_;
    // A device faceplate lent to the track area; it covers a mode's content too.
    std::unique_ptr<ExpandedFaceplateHost> faceplateHost_;
    void updateModeContent();
    /// Makes or drops the mode's corner controls; true when they changed.
    bool syncModeCorner();
    /// A mode's registration changed: its content and corner are made again.
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    /// Whether something other than the tracks fills the track area.
    bool trackAreaReplaced() const;
    int masterStripHeight = MIN_MASTER_STRIP_HEIGHT;

    // Automation lanes that stay put while the tracks scroll: tempo under the ruler,
    // the master's own above the master strip (issue #1482).
    struct AutomationBand {
        std::unique_ptr<PinnedAutomationHeaderPanel> header;
        std::unique_ptr<juce::Viewport> viewport;
        std::unique_ptr<PinnedAutomationContentPanel> content;
        int height = 0;  // 0 collapses the band
    };
    struct AutomationBandArea {
        juce::Rectangle<int> header;
        juce::Rectangle<int> content;
    };
    AutomationBand tempoBand_;
    AutomationBand masterBand_;
    void createAutomationBand(AutomationBand& band, PinnedBand kind);
    void layoutAutomationBand(AutomationBand& band, const AutomationBandArea& area);
    ViewMode currentViewMode_ = ViewMode::Arrange;
    bool masterVisible_ = true;

    // Aux section above master: one row per aux track, scrolling when they don't all fit
    class AuxHeadersPanel;
    class AuxContentPanel;
    std::unique_ptr<AuxHeadersPanel> auxHeadersPanel;
    std::unique_ptr<AuxContentPanel> auxContentPanel;
    std::unique_ptr<WheelForwardingViewport> auxHeadersViewport_;
    std::unique_ptr<MainViewScrollContainer> auxScroll_;
    int auxRowsHeight_ = 0;  // every row, visible or not
    void setAuxSectionHeight(int height);
    bool auxVisible_ = false;
    static constexpr int AUX_ROW_HEIGHT = 30;
    static constexpr int MAX_VISIBLE_AUX_ROWS = 4;  // more than this scroll, dragged or not
    // Two 18px control rows with 4px padding around and between them, plus the 2px border inset.
    static constexpr int MIN_MASTER_STRIP_HEIGHT = 52;
    static constexpr int MAX_MASTER_STRIP_HEIGHT = 150;
    // Compact shows only the peak meter and a one-line song preview; a drag below the full
    // header's minimum snaps to it.
    static constexpr int COMPACT_MASTER_STRIP_HEIGHT = 24;
    bool masterCompact() const {
        return masterStripHeight < MIN_MASTER_STRIP_HEIGHT;
    }
    void setMasterStripHeight(int height);
    // Compact / medium / large, stacked beside the master row under the vertical scrollbar.
    std::unique_ptr<SvgButton> masterSmallButton;
    std::unique_ptr<SvgButton> masterMediumButton;
    std::unique_ptr<SvgButton> masterLargeButton;

    // Cached state from controller for quick access
    // These are updated when TimelineStateListener callbacks are called
    double horizontalZoom = 1.0;  // Pixels per beat
    double verticalZoom = 1.0;    // Track height multiplier

    // Synchronization guards to prevent infinite recursion
    bool isUpdatingTrackSelection = false;
    bool isUpdatingLoopRegion = false;
    bool isUpdatingFromVerticalZoomScrollBar = false;

    // Initial zoom setup flag
    bool initialZoomSet = false;

    // Zoom anchor tracking (for smooth zoom centering)
    bool isZoomActive = false;
    int zoomAnchorViewportX = 0;  // Viewport-relative position to keep stable

    // Layout - uses LayoutConfig for centralized configuration
    // The marker lane folds away while the project has no markers.
    void syncMarkerLaneToggle();
    bool markerLaneShown() const {
        return markerLaneVisible_;
    }
    int getMarkerLaneHeight() const {
        return markerLaneShown() ? LayoutConfig::getInstance().markerLaneHeight : 0;
    }
    // The ruler height is fixed; the seconds row is one of its internal rows, so
    // toggling it never changes the total height.
    int getTimelineHeight() const {
        return getMarkerLaneHeight() + LayoutConfig::getInstance().getTimelineBodyHeight();
    }
    int trackHeaderWidth = LayoutConfig::getInstance().defaultTrackHeaderWidth;
    /** The header column: the main headers plus the I/O column while it shows. */
    int headerColumnWidth() const;
    /** The main-header part of a header-column row, leaving the I/O column's strip empty. */
    juce::Rectangle<int> mainHeaderPart(juce::Rectangle<int> column) const;
    bool markerLaneVisible_ = false;
    bool hasMarkers_ = false;
    bool secondsRulerVisible_ = false;
    static constexpr int ARRANGEMENT_SCROLLBAR_SIZE = ZoomScrollBar::DEFAULT_THICKNESS;

    void dispatchUserPlayheadPositionBeats(double positionBeats, bool bypassSnap);

    struct ArrangementLayout {
        bool swapped = false;
        juce::Rectangle<int> cornerArea;
        // The ruler-height block atop the vertical scrollbar's slot.
        juce::Rectangle<int> trackHeightButtonsArea;
        juce::Rectangle<int> markerLaneArea;
        juce::Rectangle<int> timelineArea;
        juce::Rectangle<int> trackHeadersArea;
        juce::Rectangle<int> trackContentArea;
        juce::Rectangle<int> overlayArea;
        juce::Rectangle<int> playheadArea;
        juce::Rectangle<int> horizontalScrollBarArea;
        juce::Rectangle<int> verticalScrollBarArea;
        juce::Rectangle<int> horizontalScrollBarRowArea;
        juce::Rectangle<int> masterHeaderArea;
        juce::Rectangle<int> masterOutputArea;  ///< the master row's part of the I/O column
        juce::Rectangle<int> masterContentArea;
        juce::Rectangle<int> masterHeightButtonsArea;
        AutomationBandArea tempoBand;
        AutomationBandArea masterBand;
        juce::Rectangle<int> auxHeadersArea;
        juce::Rectangle<int> auxContentArea;
        juce::Rectangle<int> auxScrollBarArea;
        juce::Rectangle<int> masterResizeHandleArea;
        juce::Rectangle<int> auxResizeHandleArea;  ///< the aux section's top edge
        bool auxResizable = false;
    };
    ArrangementLayout computeArrangementLayout() const;
    juce::Rectangle<int> trackAreaBounds(const ArrangementLayout& layout) const;

    // Resize handle state (horizontal - track header width)
    bool isResizingHeaders = false;
    int resizeStartX = 0;
    int resizeStartWidth = 0;
    static constexpr int RESIZE_HANDLE_WIDTH = 4;
    int lastMouseX = 0;

    // Resize handle state (vertical - master strip height)
    bool isResizingMasterStrip = false;
    bool isResizingAuxSection_ = false;
    int resizeStartY = 0;
    int resizeStartHeight = 0;
    static constexpr int ROW_RESIZE_HANDLE_HEIGHT = 4;

    // Time selection and loop region are now managed by TimelineController
    // Local caches for quick access (updated via listener callbacks)
    magda::TimeSelection timeSelection;
    magda::LoopRegion loopRegion;

    // Helper methods
    void updateContentSizes();
    // Translate a resolved arrangement mouse-gesture (#21 GestureRouter) into
    // the corresponding TimelineController / viewport action.
    void dispatchArrangementGesture(const ResolvedGesture& gesture);
    // Apply a new vertical track-height zoom multiplier and resync the panels.
    void applyVerticalZoom(double newVerticalZoom);
    /// Set the zoom on the track panels and in the timeline state, which the project saves.
    void storeVerticalZoom(double newVerticalZoom);
    void syncHorizontalScrolling();
    void syncTrackHeights();
    void setupTrackSynchronization();
    void setupTimelineController();
    void setupTimelineCallbacks();
    void setupComponents();
    void setupCallbacks();
    void resetZoomToFitTimeline();
    void zoomToSelection();
    void setAllTrackHeights(int height);
    void syncStateFromController();

    // Resize handle helper methods
    juce::Rectangle<int> getResizeHandleArea() const;
    void repaintResizeHandles();
    void paintResizeHandle(juce::Graphics& g);
    void paintRowResizeHandle(juce::Graphics& g, juce::Rectangle<int> area, bool active,
                              bool enabled);

    // Selection and loop helper methods
    void setupSelectionCallbacks();
    void clearTimeSelection();
    void createLoopFromSelection();

    // Zoom scroll bar synchronization
    void updateHorizontalZoomScrollBar();
    void updateVerticalZoomScrollBar();
    void revealHorizontalArrangementScrollbar();
    void revealVerticalArrangementScrollbar();

    // Grid division display (shown on horizontal zoom scroll bar)
    void updateGridDivisionDisplay();
    juce::String calculateGridDivisionString() const;
    void calculateSmartGridNumeratorDenominator(int& outNum, int& outDen, bool& outIsBars) const;

    // Audio engine reference for metering
    AudioEngine* audioEngine_ = nullptr;

    // Corner buttons, above the track headers
    std::unique_ptr<CurrentEditToolButton> editToolButton;
    std::unique_ptr<SvgButton> zoomFitButton;
    std::unique_ptr<SvgButton> zoomSelButton;
    std::unique_ptr<SvgButton> markerLaneToggleButton;
    // Atop the vertical scrollbar; a right-click edits their heights. The click that follows a
    // right-click must not apply one.
    std::unique_ptr<SvgButton> trackSmallButton;
    std::unique_ptr<SvgButton> trackMediumButton;
    std::unique_ptr<SvgButton> trackLargeButton;
    bool trackHeightRightClicked_ = false;
    std::unique_ptr<juce::MouseListener> trackHeightRightClick_;
    std::unique_ptr<SvgButton> zoomLoopButton;
    std::unique_ptr<SvgButton> secondsRulerToggleButton;
    std::unique_ptr<SvgButton> ioToggleButton;
    std::unique_ptr<SvgButton> addTrackButton;
    std::unique_ptr<SvgButton> showMasterButton;

    // Separator line positions in the corner toolbar (set during resized())
    juce::Rectangle<int> markerLaneSeparatorLine;
    // The corner's lower row over the I/O column (empty when off), and its buttons, which the
    // labels give way to.
    juce::Rectangle<int> ioLabelsStrip;
    juce::Rectangle<int> cornerButtonsRow;
    juce::Rectangle<int> cornerBottomBorderLine;
    // Vertical border on the marker-lane row, separating the corner gutter
    // from the marker-lane content to its side.
    juce::Rectangle<int> markerCornerRightBorderLine;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainView)
};

// Dedicated playhead component that always stays on top
class MainView::PlayheadComponent : public juce::Component {
  public:
    PlayheadComponent(MainView& owner);
    ~PlayheadComponent() override;

    void paint(juce::Graphics& g) override;
    /// Repaints the edit and play cursors where the state now puts them.
    void refreshCursors();

    // Display only: clicks pass through to the timeline and tracks.
    bool hitTest(int x, int y) override;

  private:
    /// Where the two cursors sit, in component pixels.
    struct Cursors {
        int editX = 0;
        int playX = 0;
        bool playing = false;
        bool editDimmed = false;
        bool operator==(const Cursors&) const = default;
    };
    Cursors currentCursors() const;
    void repaintCursors(const Cursors& cursors);

    MainView& owner;
    Cursors lastCursors_;
    /// Where paint() last drew them, which a scroll or zoom repaint moves without a tick.
    Cursors paintedCursors_;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PlayheadComponent)
};

// Selection overlay component that draws time selection and loop region
class MainView::SelectionOverlayComponent : public juce::Component {
  public:
    SelectionOverlayComponent(MainView& owner);
    ~SelectionOverlayComponent() override;

    void paint(juce::Graphics& g) override;

    // Hit testing - transparent to mouse events
    bool hitTest(int /*x*/, int /*y*/) override {
        return false;
    }

  private:
    MainView& owner;

    void drawTimeSelection(juce::Graphics& g);
    void drawLoopRegion(juce::Graphics& g);
    void drawRecordingRegion(juce::Graphics& g);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SelectionOverlayComponent)
};

// Master header panel - matches track header style with controls
class MainView::MasterHeaderPanel : public juce::Component,
                                    public juce::SettableTooltipClient,
                                    public TrackManagerListener,
                                    public AutomationManagerListener,
                                    private SelectionManagerListener,
                                    private ConfigListener {
  public:
    MasterHeaderPanel();
    ~MasterHeaderPanel() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;

    /// Double-click off the controls, as on a track header.
    std::function<void()> onDoubleClicked;

    // TrackManagerListener
    void tracksChanged() override {}
    void masterChannelChanged() final;

    // AutomationManagerListener
    void automationLanesChanged() override;
    void automationLanePropertyChanged(AutomationLaneId laneId) override;

    // Selected like a track header (SelectionManagerListener).
    void selectionTypeChanged(SelectionType) override {
        repaint();
    }
    void trackSelectionChanged(TrackId) override {
        repaint();
    }
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>&) override {
        repaint();
    }

    // Meter level updates (for audio engine integration)
    void setPeakLevels(const MeterData& levels);
    /** @brief Compact shows the peak meter alone. */
    void setCompact(bool compact);

  private:
    // Opens the master automation menu (mirrors the per-track automation
    // button). Shared by the icon button and the header right-click.
    static void showMasterAutomationMenu(juce::Component* anchor);

    std::unique_ptr<SvgButton> speakerButton;          // Speaker on/off toggle
    std::unique_ptr<SvgButton> automationButton;       // Show master automation lane
    std::unique_ptr<SvgButton> hideButton;             // Hide master row in this view
    std::unique_ptr<DraggableValueLabel> volumeLabel;  // Volume as draggable dB label
    std::unique_ptr<LevelMeter> peakMeter;             // Horizontal stereo peak meter
    bool compact_ = false;

    void setupControls();
    void updateAutomationButtonState();
    /** Draws the volume value in JetBrains Mono. */
    void applyHeaderStyle();
    void configChanged() override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MasterHeaderPanel)
};

/// The master's output pair in the I/O column, beside its header (#3424).
class MainView::MasterOutputPanel : public juce::Component,
                                    public TrackManagerListener,
                                    private SelectionManagerListener,
                                    private HardwareChannels::Listener {
  public:
    explicit MasterOutputPanel(AudioEngine* audioEngine);
    ~MasterOutputPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void lookAndFeelChanged() override;

    void tracksChanged() override;
    void trackPropertyChanged(int trackId) override;

    // Selected like a track header (SelectionManagerListener).
    void selectionTypeChanged(SelectionType) override {
        repaint();
    }
    void trackSelectionChanged(TrackId) override {
        repaint();
    }
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>&) override {
        repaint();
    }

  private:
    void hardwareChannelsChanged() override;
    void refresh();

    AudioIOControl* hardware_ = nullptr;
    std::unique_ptr<RoutingSelector> selector_;
    std::unique_ptr<juce::DrawableButton> icon_;
    std::map<int, TrackId> outputTrackMapping_;
    std::map<int, TrackId> midiOutputTrackMapping_;
    std::map<int, juce::String> outputChannelMapping_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MasterOutputPanel)
};

// Master content panel - empty for now, will show waveform later
class MainView::MasterContentPanel : public juce::Component {
  public:
    MasterContentPanel();
    ~MasterContentPanel() override = default;

    void paint(juce::Graphics& g) override;

  private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MasterContentPanel)
};

// Aux headers panel - one row per aux track with name, volume, pan, mute/solo
class MainView::AuxHeadersPanel : public juce::Component,
                                  public juce::SettableTooltipClient,
                                  public TrackManagerListener,
                                  private SelectionManagerListener {
  public:
    AuxHeadersPanel();
    ~AuxHeadersPanel() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;

    /// Double-click off the controls, as on a track header.
    std::function<void()> onDoubleClicked;

    // TrackManagerListener
    void tracksChanged() override;
    void trackPropertyChanged(int trackId) override;

    // Selected like a track header (SelectionManagerListener).
    void selectionTypeChanged(SelectionType) override {
        repaint();
    }
    void trackSelectionChanged(TrackId) override {
        repaint();
    }
    void multiTrackSelectionChanged(const std::unordered_set<TrackId>&) override {
        repaint();
    }

    // Metering
    void updateMetering(AudioEngine* engine);

    // Get number of aux tracks
    int getAuxTrackCount() const {
        return static_cast<int>(auxRows_.size());
    }

  private:
    struct AuxRow {
        TrackId trackId = INVALID_TRACK_ID;
        std::unique_ptr<juce::Label> nameLabel;
        std::unique_ptr<DraggableValueLabel> volumeLabel;
        std::unique_ptr<DraggableValueLabel> panLabel;
        std::unique_ptr<SvgButton> muteButton;
        std::unique_ptr<SvgButton> soloButton;
        std::unique_ptr<LevelMeter> peakMeter;
    };

    std::vector<std::unique_ptr<AuxRow>> auxRows_;
    void rebuildAuxRows();
    juce::Rectangle<int> rowBounds(size_t index) const;
    // The self-listener delivers a click on the panel itself twice.
    juce::Time lastMouseDownEventTime_;
    juce::Time lastDoubleClickEventTime_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AuxHeadersPanel)
};

// Aux content panel - empty background (aux tracks don't have timeline clips)
class MainView::AuxContentPanel : public juce::Component {
  public:
    AuxContentPanel() = default;
    ~AuxContentPanel() override = default;

    void paint(juce::Graphics& g) override;

    void setAuxTrackCount(int count) {
        auxTrackCount_ = count;
        repaint();
    }

    /** @brief Follow the header rows' scroll position. */
    void setScrollY(int scrollY) {
        if (scrollY_ == scrollY)
            return;
        scrollY_ = scrollY;
        repaint();
    }

    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override {
        if (onWheel)
            onWheel(event, wheel);
    }

    std::function<void(const juce::MouseEvent&, const juce::MouseWheelDetails&)> onWheel;

  private:
    int auxTrackCount_ = 0;
    int scrollY_ = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AuxContentPanel)
};

}  // namespace magda
