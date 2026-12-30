// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "GainEnvelopeEditor.hpp"
#include "audio/SpectrogramCache.hpp"
#include "core/ClipDisplayInfo.hpp"
#include "core/ClipInfo.hpp"
#include "core/ClipManager.hpp"

namespace magda {
class TimeRuler;  // Forward declaration
}

namespace magda::daw::ui {

/** Beat grid resolution for waveform overlay */
enum class GridResolution { Off, Bar, Beat, Eighth, Sixteenth, ThirtySecond };

/**
 * @brief Scrollable waveform grid component
 *
 * Handles waveform drawing and interaction (trim, stretch).
 * Designed to be placed inside a Viewport for scrolling.
 * Similar to PianoRollGridComponent architecture.
 */
class WaveformGridComponent : public juce::Component,
                              public juce::TooltipClient,
                              public juce::ChangeListener,
                              private magda::SpectrogramListener,
                              private GainEnvelopeHost {
  public:
    WaveformGridComponent();
    ~WaveformGridComponent() override;

    // Component overrides
    void paint(juce::Graphics& g) override;
    void resized() override;

    // ChangeListener - repaint as the thumbnail streams in so a long file fills
    // in progressively instead of appearing all at once when loading finishes.
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;

    // Mouse interaction
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    juce::String getTooltip() override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;

    // ========================================================================
    // Configuration
    // ========================================================================

    /**
     * @brief Set the clip to display
     */
    void setClip(magda::ClipId clipId);

    /**
     * @brief Set timeline mode (absolute vs relative)
     * @param relative true = clip-relative (bar 1 at clip start)
     *                 false = timeline-absolute (show actual bar numbers)
     */
    void setRelativeMode(bool relative);

    /**
     * @brief Set horizontal zoom level
     * @param pixelsPerUnit Pixels per axis unit: a beat for a musical clip, else a second
     */
    void setHorizontalZoom(double pixelsPerUnit);

    /**
     * @brief Set vertical zoom level (amplitude scaling)
     * @param zoom Multiplier for waveform height (1.0 = normal)
     */
    void setVerticalZoom(double zoom);

    /**
     * @brief Set scroll offset for coordinate calculations (virtual scroll)
     */
    void setScrollOffset(int x, int y);

    /**
     * @brief Get the total virtual content width at current zoom
     */
    juce::int64 getVirtualContentWidth() const;

    /**
     * @brief Set the parent viewport width (component will be sized to this)
     */
    void setParentWidth(int w);

    /**
     * @brief Update grid size based on clip and zoom
     * Called when clip changes or zoom changes
     */
    void updateGridSize();

    /**
     * @brief Set the minimum height for the grid (typically the viewport height)
     * The grid will be at least this tall so the waveform fills available space
     */
    void setMinimumHeight(int height);

    /**
     * @brief Update clip position and length without full reload
     * Used when clip is moved on timeline to avoid feedback loops
     */
    void updateClipPosition(double startTime, double length);

    /**
     * @brief Set pre-computed display info (loop boundaries, source-file ranges, etc.)
     * @param info ClipDisplayInfo built from ClipInfo + BPM
     */
    void setDisplayInfo(const magda::ClipDisplayInfo& info);

    /**
     * @brief Set detected transient times (in source file seconds)
     * @param times Array of transient times in source-file seconds
     */
    void setTransientTimes(const juce::Array<double>& times);

    // ========================================================================
    // Beat Grid
    // ========================================================================

    /** Set the beat grid resolution (Off disables the grid) */
    void setGridResolution(GridResolution resolution);

    /** Get current grid resolution */
    GridResolution getGridResolution() const;

    /** Set the TimeRuler to read tempo/time-signature from (not owned) */
    void setTimeRuler(magda::TimeRuler* ruler);

    /** Set grid resolution directly in beats (overrides enum; 0 = use enum) */
    void setGridResolutionBeats(double beats);

    /** Get grid interval in beats for the current resolution */
    double getGridResolutionBeats() const;

    /** Snap an axis position to the nearest grid line */
    double snapPositionToGrid(double position) const;

    /** Snap beats on the ruler to the nearest grid line, counted from the bar origin */
    double snapBeatsToGrid(double beats) const;

    /** One grid division on the axis; 0 with the grid off */
    double getGridSpacing() const;

    /** Enable/disable snap-to-grid for drag operations */
    void setSnapEnabled(bool enabled);

    /** Get snap state */
    bool isSnapEnabled() const;

    // ========================================================================
    // Warp Mode
    // ========================================================================

    /** Enable/disable warp marker display and interaction */
    void setWarpMode(bool enabled);

    /** Update warp markers for display */
    void setWarpMarkers(const std::vector<magda::WarpMarker>& markers);

    double getClipStartTime() const {
        return clipStartTime_;
    }

    // ========================================================================
    // Coordinate Conversion
    // ========================================================================

    /**
     * @brief Convert an axis position to pixel position
     * @param time Position on the axis (ClipDisplayInfo: beats for a musical clip)
     * @return Pixel X position in grid coordinate space
     */
    int timeToPixel(double time) const;

    /**
     * @brief Convert pixel position to an axis position
     * @param x Pixel X position in grid coordinate space
     * @return Position on the axis
     */
    double pixelToTime(int x) const;
    double timeToPixelF(double time) const;

    double getHorizontalZoom() const {
        return horizontalZoom_;
    }

    // ========================================================================
    // Gain envelope (#3064)
    // ========================================================================

    void setGainEnvelopeShown(bool shown);

    /// Draw the source audio as a spectrogram instead of a waveform (#3065).
    void setSpectrogramShown(bool shown);
    void setTransientsShown(bool shown);

    /// Forward source seconds to the grid's display time and back, through warp and reverse.
    double sourceToDisplayTime(double sourceSeconds) const;
    double displayTimeToSource(double displayTime) const;

    /// The source file's extent, in display time.
    std::pair<double, double> sourceDisplayRange() const;

    // ========================================================================
    // Callbacks
    // ========================================================================

    std::function<void()> onWaveformChanged;

    // Warp marker callbacks
    std::function<void(double sourceTime, double warpTime)> onWarpMarkerAdd;
    std::function<void(int index, double newWarpTime)> onWarpMarkerMove;
    std::function<void(int index)> onWarpMarkerRemove;

    // Warp marker reposition callback (Alt+drag: remove + add at new position)
    std::function<void(int index, double newSourceTime, double newWarpTime)> onWarpMarkerReposition;

    // Slice callbacks
    std::function<void()> onSliceAtWarpMarkers;
    std::function<void()> onSliceAtGrid;
    std::function<void()> onSliceWarpMarkersToDrumGrid;
    std::function<void()> onSliceAtGridToDrumGrid;
    /// Set 1 Here (#3651), at an axis position from the file start; true when it is the clip's
    /// start border.
    std::function<void(double, bool)> onSetBeatOne;

    // Zoom drag callback (deltas from start, anchorX in viewport coords)
    std::function<void(int deltaX, int deltaY, int anchorX, const juce::ModifierKeys& mods)>
        onZoomDrag;

    // Fired when the user clicks a take lane (multi-take clip) to make it active.
    std::function<void(int takeIndex)> onTakeSelected;

    // Fired when the user swipes across a take lane to assign that range of the
    // comp to that take (comping). Times are source seconds from the take's start.
    std::function<void(double startSeconds, double endSeconds, int takeIndex)> onCompSectionSet;

    // Fired from the context menu to drop the comp and revert to a single take.
    std::function<void()> onCompClear;

    // Fired from a take lane's context menu to delete that take.
    std::function<void(int takeIndex)> onTakeDelete;

    /// A label gesture finished (#2316): the clip's whole new list, and the undo step's name.
    std::function<void(std::vector<magda::LabelRegion> labels, const juce::String& description)>
        onLabelsEdited;

  private:
    magda::ClipId editingClipId_ = magda::INVALID_CLIP_ID;

    std::unique_ptr<GainEnvelopeEditor> gainEnvelopeEditor_;
    void layoutGainEnvelope();

    // GainEnvelopeHost: x is the axis position, and the editor sits at the grid's left edge.
    double pixelsPerX() const override;
    double xToPixel(double x) const override;
    double pixelToX(double px) const override;
    double sourceAt(double x) const override;
    std::vector<double> xsOf(double sourceSeconds) const override;
    std::pair<double, double> xRange() const override;
    bool snapsToGrid() const override;
    double snapToGrid(double x) const override;
    double gridSpacing(double atX) const override;

    /// The Marker tool is chosen and the clip warps, so a click places a marker.
    bool placesMarkers() const;
    /// Where a click would place one, while the Marker tool hovers the waveform; -1 otherwise.
    int markerGuideX_ = -1;
    void setMarkerGuide(int x);
    void paintMarkerGuide(juce::Graphics& g);

    // Timeline mode
    bool relativeMode_ = false;
    double clipStartTime_ = 0.0;            // Clip start on the axis
    double clipLength_ = 0.0;               // Clip length on the axis
    magda::ClipDisplayInfo displayInfo_{};  // Pre-computed display values

    // Zoom and scroll
    double horizontalZoom_ = 100.0;  // pixels per axis unit
    double verticalZoom_ = 1.0;      // amplitude multiplier
    int scrollOffsetX_ = 0;
    int scrollOffsetY_ = 0;
    juce::int64 virtualContentWidth_ = 0;
    int parentWidth_ = 800;

    // Layout constants
    static constexpr int LEFT_PADDING = 10;
    static constexpr int RIGHT_PADDING = 10;
    static constexpr int TOP_PADDING = 10;
    static constexpr int BOTTOM_PADDING = 10;
    static constexpr int EDGE_GRAB_DISTANCE = 10;
    int minimumHeight_ = 400;

    // Drag state
    enum class DragMode {
        None,
        ResizeLeft,
        ResizeRight,
        StretchLeft,
        StretchRight,
        MoveWarpMarker,
        RepositionWarpMarker,
        PhaseMarker,
        Zoom,
        DrawLabel,
        MoveLabel,
        ResizeLabelStart,
        ResizeLabelEnd
    };
    DragMode dragMode_ = DragMode::None;
    double dragStartAudioOffset_ = 0.0;
    double dragStartLength_ = 0.0;
    double dragStartPhaseAxis_ = 0.0;  // the phase marker's axis position at drag start
    int dragStartX_ = 0;
    int zoomDragStartX_ = 0;
    int zoomDragStartY_ = 0;
    int zoomDragAnchorX_ = 0;
    double dragStartSpeedRatio_ = 1.0;
    double dragStartFileDuration_ = 0.0;
    double dragStartLengthBeats_ = 0.0;

    // Throttled update for live preview
    static constexpr int DRAG_UPDATE_INTERVAL_MS = 50;  // Update arrangement view every 50ms
    juce::int64 lastDragUpdateTime_ = 0;

    // Transient markers (source file seconds)
    juce::Array<double> transientTimes_;

    // Warp mode state
    bool warpMode_ = false;
    std::vector<magda::WarpMarker> warpMarkers_;
    int hoveredMarkerIndex_ = -1;
    int draggingMarkerIndex_ = -1;
    double dragStartWarpTime_ = 0.0;
    double dragStartSourceTime_ = 0.0;

    // Label regions (#2316): tabs along the waveform's top edge, where warp flags sit.
    enum class LabelPart { None, Body, Start, End };
    struct LabelHit {
        int index = -1;
        LabelPart part = LabelPart::None;
    };
    static constexpr int LABEL_TAB_HEIGHT = 14;
    std::optional<std::vector<magda::LabelRegion>> labelPreview_;
    magda::LabelRegion labelDragOriginal_;
    double labelDragStartSource_ = 0.0;
    int labelDragIndex_ = -1;
    int hoveredLabelIndex_ = -1;

    /// The Label tool is chosen, so a click places a label.
    bool placesLabels() const;
    const std::vector<magda::LabelRegion>& shownLabels(const magda::ClipInfo& clip) const;
    std::pair<float, float> labelSpan(const magda::LabelRegion& label) const;
    double labelSourceAt(int x, bool snap) const;
    juce::Rectangle<int> labelTabBand() const;
    LabelHit findLabelAt(juce::Point<int> point) const;
    void paintLabels(juce::Graphics& g, const magda::ClipInfo& clip);
    static void paintLabelFlag(juce::Graphics& g, float x, float top, juce::Colour colour);
    bool labelMouseDown(const juce::MouseEvent& event, const magda::ClipInfo& clip);
    bool labelMouseDrag(const juce::MouseEvent& event);
    bool labelMouseUp();
    bool labelMouseMove(const juce::MouseEvent& event);
    void commitLabels(std::vector<magda::LabelRegion> labels, const juce::String& description);
    magda::LabelRegion makeLabel(const magda::ClipInfo& clip, double start, double end) const;
    void showLabelMenu(int index, juce::Point<int> screenPosition);
    void showRenameLabelDialog(int index);

    // Take-lane swipe (comping). A click selects the active take; a drag assigns
    // that range of the comp to the swiped take.
    int takeSwipeLane_ = -1;
    int takeSwipeStartX_ = 0;
    int takeSwipeCurrentX_ = 0;
    bool takeSwiping_ = false;

    // Pre/post loop visibility
    bool showPreLoop_ = true;
    bool showPostLoop_ = true;

    // Beat grid state
    GridResolution gridResolution_ = GridResolution::Off;
    double customGridBeats_ = 0.0;           // When > 0, overrides enum-based resolution
    bool snapEnabled_ = false;               // Snap drag operations to grid
    magda::TimeRuler* timeRuler_ = nullptr;  // not owned — reads tempo/timeSig + bar origin

    // Layout info shared between paint helpers
    struct WaveformLayout {
        juce::Rectangle<int> rect;         // full waveform rect (position + size)
        juce::Rectangle<int> visibleRect;  // rect clipped to visible component bounds
        int clipEndPixel;                  // pixel X of the effective clip/loop end
    };

    // Painting helpers
    void paintWaveform(juce::Graphics& g, const magda::ClipInfo& clip);
    WaveformLayout computeWaveformLayout(const magda::ClipInfo& clip) const;
    void paintWaveformBackground(juce::Graphics& g, const magda::ClipInfo& clip,
                                 const WaveformLayout& layout);
    void paintWaveformThumbnail(juce::Graphics& g, const magda::ClipInfo& clip,
                                const WaveformLayout& layout);
    // Loop-record takes: stacked equal-height waveform lanes (active highlighted).
    void paintTakeLanes(juce::Graphics& g, const magda::ClipInfo& clip,
                        const WaveformLayout& layout);
    // Returns the take lane index under y (multi-take clip), or -1.
    static int takeLaneAtY(int y, const WaveformLayout& layout, int takeCount);
    void paintWaveformOverlays(juce::Graphics& g, const magda::ClipInfo& clip,
                               const WaveformLayout& layout);
    void paintBeatGrid(juce::Graphics& g, const magda::ClipInfo& clip);
    /** @brief Source seconds [@p start, @p end) as a waveform or a spectrogram, per the mode. */
    void drawSourceRange(juce::Graphics& g, juce::Rectangle<int> area, const juce::String& file,
                         double start, double end, juce::Colour colour, float vertZoom,
                         bool useHighRes);
    void paintWarpedWaveform(juce::Graphics& g, const magda::ClipInfo& clip,
                             juce::Rectangle<int> waveformRect, juce::Colour waveColour,
                             float vertZoom);
    void paintTransientMarkers(juce::Graphics& g, const magda::ClipInfo& clip);
    void paintWarpMarkers(juce::Graphics& g, const magda::ClipInfo& clip);
    void paintClipBoundaries(juce::Graphics& g);
    void paintNoClipMessage(juce::Graphics& g);
    void showContextMenu(const juce::MouseEvent& event);

    // Hit testing helpers
    bool isNearLeftEdge(int x, const magda::ClipInfo& clip) const;
    bool isNearRightEdge(int x, const magda::ClipInfo& clip) const;
    bool isNearPhaseMarker(int x, const magda::ClipInfo& clip) const;
    bool isInsideWaveform(int x, const magda::ClipInfo& clip) const;

    // Warp marker helpers
    int findMarkerAtPixel(int x) const;
    double snapToNearestTransient(double time) const;
    static constexpr int WARP_MARKER_HIT_DISTANCE = 5;

    // Display start time for the full source file.
    double getSampleStartPositionSeconds() const;
    double getDisplayStartTime() const;
    double getDrawableTimelineLength() const;
    static void debugLogGeometry(const char* context);

    // Get current clip
    const magda::ClipInfo* getClip() const;

    // Listen on the clip's audio thumbnail while it is still loading so the
    // waveform repaints as data streams in; drop the listener once fully loaded.
    void updateWaveformLoadListener(const juce::String& audioFilePath);
    juce::String waveformListenerPath_;  // thumbnail path we are listening to (or empty)

    bool spectrogramShown_ = false;
    bool transientsShown_ = true;
    void spectrogramChanged(const juce::String& filePath) override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WaveformGridComponent)
};

}  // namespace magda::daw::ui
