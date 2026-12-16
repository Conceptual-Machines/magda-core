// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <utility>
#include <vector>

#include "../../layout/LayoutConfig.hpp"
#include "LoopMarkerInteraction.hpp"
#include "core/GestureRouter.hpp"
#include "core/TempoUtils.hpp"

namespace magda {

/**
 * Time ruler component displaying time markers and labels.
 * Supports both time-based (seconds) and musical (bars/beats) display modes.
 */
class TimeRuler : public juce::Component, private juce::Timer {
  public:
    enum class DisplayMode { Seconds, BarsBeats };

    TimeRuler();
    ~TimeRuler() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // Configuration
    void setZoom(double pixelsPerBeat);
    void setTimelineLength(double lengthInSeconds);
    void setDisplayMode(DisplayMode mode);
    /** 22px editor ruler: short ticks and the loop strip on top. */
    void setCompact(bool compact) {
        compact_ = compact;
        initLoopInteraction();
        repaint();
    }
    void setScrollOffset(int offsetPixels);

    // For bars/beats mode
    void setTempo(double bpm);
    double getTempo() const {
        return tempo;
    }
    void setTimeSignature(int numerator, int denominator);
    double getBeatsPerBar() const {
        return beatsPerBar(timeSigNumerator, timeSigDenominator);
    }
    int getTimeSigDenominator() const {
        return timeSigDenominator;
    }

    // Grid resolution for subdivision alignment (in beats, e.g. 0.25 = 1/16)
    void setGridResolution(double beatsPerGridLine);
    double getGridResolution() const {
        return gridResolutionBeats;
    }
    void setSnapEnabled(bool enabled);
    bool isSnapEnabled() const {
        return snapEnabled;
    }

    // Time offset for piano roll (absolute vs relative mode)
    // When set, displayed times are offset by this amount (e.g., clip starts at bar 5)
    void setTimeOffset(double offsetSeconds);
    double getTimeOffset() const {
        return timeOffset;
    }

    // Bar origin offset (shifts bar 1 to a different time position)
    void setBarOrigin(double originSeconds);
    double getBarOrigin() const {
        return barOriginSeconds;
    }

    // For relative mode display (shows 1, 2, 3... instead of 5, 6, 7...)
    void setRelativeMode(bool relative);
    bool isRelativeMode() const {
        return relativeMode;
    }

    void setGestureContext(GestureContext context) {
        gestureContext_ = context;
    }

    // Clip boundary marker (shows where clip content starts/ends)
    void setClipLength(double lengthSeconds);
    double getClipLength() const {
        return clipLength;
    }
    void setClipContentOffset(double offsetSeconds);
    double getClipContentOffset() const {
        return clipContentOffset;
    }

    /// Flags at the clip's start and end on the tick strip; dragging one moves that edge.
    void setClipMarkersEnabled(bool enabled);
    /// How far left of the clip start, in display seconds, its start marker may go. Unset
    /// leaves it at the timeline's start.
    void setClipStartFloor(std::optional<double> seconds) {
        clipStartFloor_ = seconds;
    }
    /// Where the markers sit, in display seconds, when not at the clip's own start and length:
    /// a looped Session clip's start and loop end.
    void setClipMarkerSpan(std::optional<std::pair<double, double>> span) {
        clipMarkerSpan_ = span;
        repaint();
    }
    bool areClipMarkersEnabled() const {
        return clipMarkersEnabled_;
    }
    /// The other clips the editor shows, as [start, end] display seconds: marked, not draggable.
    void setOtherClipSpans(std::vector<std::pair<double, double>> spans);

    // Loop region markers (shows loop boundaries on the ruler)
    // enabled: show markers at all; active: loop is actually on (green vs grey)
    void setLoopRegion(double offsetSeconds, double lengthSeconds, bool enabled,
                       bool active = true);

    // Loop phase marker (shows where playback phase is within the loop)
    void setLoopPhaseMarker(double positionSeconds, bool visible);

    // Playhead line position in this ruler's display seconds; negative hides it.
    void setPlayheadPosition(double positionSeconds);
    double getPlayheadPosition() const {
        return playheadPosition;
    }

    // Edit/playhead handle position, in this ruler's display-time domain.
    void setPlayheadHandlePosition(double positionSeconds);

    // Edit cursor position (for drawing blinking edit cursor line)
    void setEditCursorPosition(double positionSeconds, bool blinkVisible);

    // Left padding (for alignment - can be set to 0 for piano roll)
    void setLeftPadding(int padding);
    int getLeftPadding() const {
        return leftPadding;
    }

    // Link to a viewport for real-time scroll sync
    void setLinkedViewport(juce::Viewport* viewport);
    juce::Viewport* getLinkedViewport() const {
        return linkedViewport;
    }

    // Get preferred height (from LayoutConfig)
    static int getPreferredHeight();

    // Mouse interaction - click to set playhead, drag to zoom, wheel to scroll
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;

    // Callbacks
    std::function<void(double, bool)> onEditCursorRequested;  // Time ticks double-clicked
    std::function<void(double, bool)>
        onPlayheadPositionClicked;                            // Lower tick/playhead strip clicked
    std::function<void(double, double, int)> onZoomChanged;   // newZoom, anchorTime, anchorScreenX
    std::function<void(int)> onScrollRequested;               // deltaX scroll amount
    std::function<void(double, double)> onLoopRegionChanged;  // Loop start/end preview during drag
    std::function<void(double, double)> onLoopDragEnded;      // Loop start/end committed on mouseUp
    std::function<void(double)> onPhaseMarkerChanged;         // Phase preview during drag (seconds)
    std::function<void(double)> onPhaseDragEnded;  // Phase committed on mouseUp (seconds)
    std::function<void(double, double)> onZoomToLoopRequested;  // Loop, else clip (seconds)
    /// A clip edge dragged to a display time, the frame fixed at mouseDown; finished on mouseUp.
    std::function<void(bool startEdge, double time, bool finished)> onClipEdgeDragged;

  private:
    // Display state
    DisplayMode displayMode = DisplayMode::Seconds;
    double zoom = 10.0;             // pixels per beat
    double timelineLength = 300.0;  // seconds
    int scrollOffset = 0;           // pixels

    // Musical time settings
    double tempo = DEFAULT_BPM;  // BPM
    int timeSigNumerator = DEFAULT_TIME_SIGNATURE_NUMERATOR;
    int timeSigDenominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;
    double gridResolutionBeats = 0.0;  // 0 = auto-compute from zoom
    bool snapEnabled = false;

    // Offset and relative mode (for piano roll)
    double timeOffset = 0.0;    // seconds - absolute position of content start
    bool relativeMode = false;  // true = show relative time (1, 2, 3...), false = show absolute
    GestureContext gestureContext_ = GestureContext::PianoRoll;
    double barOriginSeconds = 0.0;  // time position where bar 1 starts
    double clipLength = 0.0;        // seconds - length of clip (0 = no boundary marker)
    double clipContentOffset =
        0.0;  // seconds - source offset in timeline seconds (shifts boundaries)
    double playheadPosition = -1.0;  // seconds - current playback position (-1 = not playing)
    double playheadHandlePosition_ = -1.0;  // seconds in display domain (-1 = hidden)

    // Edit cursor
    double editCursorPosition_ = -1.0;  // seconds - edit cursor position (-1 = hidden)
    bool editCursorVisible_ = true;     // blink state

    // Loop region
    double loopOffset = 0.0;   // seconds - loop start offset within clip
    double loopLength = 0.0;   // seconds - loop length
    bool loopEnabled = false;  // whether loop markers are visible
    bool loopActive = false;   // whether loop is actually enabled (green vs grey)

    // Loop phase marker
    double loopPhasePosition = 0.0;   // phase marker position in timeline seconds
    bool loopPhaseVisible = false;    // always visible (phase > 0)
    bool loopPhaseHoverOnly = false;  // show only on hover (phase == 0)
    bool loopPhaseHovered = false;    // mouse is near the phase marker

    // Layout
    int leftPadding = LayoutConfig::TIMELINE_LEFT_PADDING;
    juce::Viewport* linkedViewport = nullptr;  // For real-time scroll sync
    static constexpr int LABEL_MARGIN = 4;
    static constexpr int LOOP_STRIP_HEIGHT = LayoutConfig::loopStripHeight;

    // Tick heights sourced from LayoutConfig for consistency with TimelineComponent
    int tickHeightMajor() const {
        return compact_ ? 6 : LayoutConfig::getInstance().rulerMajorTickHeight;
    }
    int tickHeightMinor() const {
        return compact_ ? 3 : LayoutConfig::getInstance().rulerMinorTickHeight;
    }
    int loopStripHeight() const {
        return compact_ ? 6 : LOOP_STRIP_HEIGHT;
    }
    // Compact rulers carry the loop strip along the top edge, above the labels.
    int loopStripTop() const {
        return compact_ ? 0 : getHeight() - tickHeightMajor() - LOOP_STRIP_HEIGHT;
    }
    bool compact_ = false;

    // Drawing helpers
    void drawSecondsMode(juce::Graphics& g);
    void drawBarsBeatsMode(juce::Graphics& g);
    double calculateMarkerInterval() const;
    static juce::String formatTimeLabel(double time, double interval);
    juce::String formatBarsBeatsLabel(double time) const;

    // Coordinate conversion; the ruler is beat-linear at its one tempo.
    double pixelToBeats(int pixel) const;
    double beatsToTime(double beats) const;
    double pixelToTime(int pixel) const;
    int timeToPixel(double time) const;
    double snapBeatsToGrid(double beats) const;
    double snapTimeToGrid(double time) const;
    double snappedTimeAt(int pixel) const;

    // Timer callback for real-time scroll sync
    void timerCallback() override;
    int lastViewportX = 0;  // Track last position to detect changes

    // Clip start and end markers, in this ruler's display seconds while dragged.
    enum class ClipEdge { None, Start, End };
    static constexpr int CLIP_FLAG_SIZE = 6;  // the compact ruler's tick strip, under its labels
    bool clipMarkersEnabled_ = false;
    std::vector<std::pair<double, double>> otherClipSpans_;
    ClipEdge clipEdgeDrag_ = ClipEdge::None;
    double clipDragStart_ = 0.0;
    double clipDragEnd_ = 0.0;
    double clipDragMin_ = 0.0;
    std::optional<double> clipStartFloor_;
    std::optional<std::pair<double, double>> clipMarkerSpan_;
    double markerStart() const {
        return clipMarkerSpan_ ? clipMarkerSpan_->first : clipStartDisplay();
    }
    double markerEnd() const {
        return clipMarkerSpan_ ? clipMarkerSpan_->second : clipStartDisplay() + clipLength;
    }
    double clipDragFrom_ = 0.0;
    bool clipDragReported_ = false;
    double clipStartDisplay() const {
        return relativeMode ? 0.0 : timeOffset;
    }
    ClipEdge clipEdgeAt(int x, int y) const;
    void drawClipMarkers(juce::Graphics& g) const;
    /// Clears the tick at pixel column x under a marker triangle, so none of it shows by the tip.
    void clearTickUnder(juce::Graphics& g, int x) const;

    // Loop marker interaction
    LoopMarkerInteraction loopInteraction_;
    void initLoopInteraction();

    // Drag state (zoom or scroll)
    enum class DragMode { None, Zooming, Scrolling, PhaseDrag };
    DragMode dragMode = DragMode::None;
    GestureAxis dragGestureAxis = GestureAxis::Vertical;
    int mouseDownX = 0;
    int mouseDownY = 0;
    int lastDragX = 0;
    double zoomStartValue = 0.0;
    double zoomAnchorTime = 0.0;
    static constexpr int DRAG_THRESHOLD = 3;

    // Tick zone vs. lens. Leaving the ticks upward holds the tick zone for LENS_DELAY_MS,
    // cursor and clicks alike, so the lens shows only when the pointer stays up there (#3341).
    static constexpr int LENS_DELAY_MS = 250;
    bool overTicks(int y) const {
        return y >= getHeight() - tickHeightMajor();
    }
    bool onTicks(int y) const;
    void trackTickZone(int y);
    void endTickHold();
    juce::MouseCursor cursorAt(int x, int y, juce::ModifierKeys mods) const;
    bool wasOnTicks_ = false;
    bool tickHold_ = false;
    bool pressOnTicks_ = false;  // where the current click landed, for mouseUp/mouseDoubleClick
    juce::TimedCallback lensDelay_{[this] { endTickHold(); }};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TimeRuler)
};

}  // namespace magda
