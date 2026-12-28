// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TimeRuler.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "ActiveTheme.hpp"
#include "CursorManager.hpp"
#include "FontManager.hpp"
#include "LayoutConfig.hpp"
#include "LoopStripRenderer.hpp"
#include "TimelineState.hpp"
#include "core/TempoUtils.hpp"

namespace magda {

TimeRuler::TimeRuler() {
    setOpaque(true);
}

TimeRuler::~TimeRuler() {
    stopTimer();
}

void TimeRuler::paint(juce::Graphics& g) {
    // Background
    g.fillAll(
        ActiveTheme::getColour(compact_ ? ActiveTheme::MIDI_LANE : ActiveTheme::BACKGROUND_ALT));

    int height = getHeight();
    int tickAreaTop = height - tickHeightMajor();

    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));

    // Border line above ticks
    if (!compact_)
        g.fillRect(0, tickAreaTop, getWidth(), 1);

    // Bottom border line
    g.fillRect(0, height - 1, getWidth(), 1);

    // Draw based on mode
    if (displayMode == DisplayMode::Seconds) {
        drawSecondsMode(g);
        drawClipMarkers(g);
    } else {
        drawBarsBeatsMode(g);
    }
}

void TimeRuler::setClipMarkersEnabled(bool enabled) {
    if (clipMarkersEnabled_ != enabled) {
        clipMarkersEnabled_ = enabled;
        repaint();
    }
}

TimeRuler::ClipEdge TimeRuler::clipEdgeAt(int x, int y) const {
    if (!clipMarkersEnabled_ || markerEnd() <= markerStart() ||
        y < getHeight() - CLIP_FLAG_SIZE - 3)
        return ClipEdge::None;
    const int startX = positionToPixel(markerStart());
    const int endX = positionToPixel(markerEnd());
    const int toStart = std::abs(x - startX);
    const int toEnd = std::abs(x - endX);
    constexpr int reach = 6;
    if (toStart > reach && toEnd > reach)
        return ClipEdge::None;
    return toStart <= toEnd ? ClipEdge::Start : ClipEdge::End;
}

void TimeRuler::setOtherClipSpans(std::vector<std::pair<double, double>> spans) {
    if (otherClipSpans_ != spans) {
        otherClipSpans_ = std::move(spans);
        repaint();
    }
}

void TimeRuler::clearTickUnder(juce::Graphics& g, int x) const {
    const int top = getHeight() - tickHeightMajor();
    g.setColour(
        ActiveTheme::getColour(compact_ ? ActiveTheme::MIDI_LANE : ActiveTheme::BACKGROUND_ALT));
    g.fillRect(x, top, 1, getHeight() - 1 - top);
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.fillRect(x, getHeight() - 1, 1, 1);
}

void TimeRuler::drawClipMarkers(juce::Graphics& g) const {
    // A downward triangle at each edge, the playhead's shape and place so the playhead hides it.
    const auto bottom = static_cast<float>(getHeight() - 1);
    const auto top = static_cast<float>(getHeight() - tickHeightMajor());
    const auto flag = static_cast<float>(CLIP_FLAG_SIZE);
    const auto width = static_cast<float>(getWidth());
    const auto colour = ActiveTheme::getColour(ActiveTheme::CLIP_BOUNDARY);
    const auto drawFlags = [&](double start, double end, float alpha) {
        // Opaque, so a tick under a flag never shows through it.
        const auto background =
            ActiveTheme::getColour(compact_ ? ActiveTheme::MIDI_LANE : ActiveTheme::BACKGROUND_ALT);
        const auto fill = background.interpolatedWith(colour.withAlpha(1.0f), alpha);
        for (const double time : {start, end}) {
            const int column = positionToPixel(time);
            const auto x = static_cast<float>(column);
            if (x < -flag || x > width + flag)
                continue;
            clearTickUnder(g, column);
            g.setColour(fill);
            juce::Path triangle;
            triangle.addTriangle(x - flag, top, x + flag, top, x, bottom);
            g.fillPath(triangle);
        }
    };

    for (const auto& [start, end] : otherClipSpans_)
        drawFlags(start, end, 0.45f);

    if (!clipMarkersEnabled_ || markerEnd() <= markerStart())
        return;
    const bool dragging = clipEdgeDrag_ != ClipEdge::None;
    drawFlags(dragging ? clipDragStart_ : markerStart(), dragging ? clipDragEnd_ : markerEnd(),
              1.0f);
}

void TimeRuler::resized() {
    initLoopInteraction();
}

void TimeRuler::setUnit(Unit unit) {
    unit_ = unit;
    initLoopInteraction();
    repaint();
}

void TimeRuler::setZoom(double pixelsPerBeat) {
    zoom = pixelsPerBeat;
    repaint();
}

void TimeRuler::setTimelineLength(double length) {
    timelineLength = length;
    repaint();
}

void TimeRuler::setDisplayMode(DisplayMode mode) {
    displayMode = mode;
    repaint();
}

void TimeRuler::setScrollOffset(int offsetPixels) {
    scrollOffset = offsetPixels;
    repaint();
}

void TimeRuler::setTempo(double bpm) {
    // No repaint — callers (e.g. WaveformEditorContent) already repaint
    // after adjusting zoom/scroll in response to tempo changes.
    tempo = clampBpm(bpm);
}

void TimeRuler::setTimeSignature(int numerator, int denominator) {
    timeSigNumerator = clampTimeSignatureValue(numerator);
    timeSigDenominator = clampTimeSignatureValue(denominator);
    repaint();
}

void TimeRuler::setGridResolution(double beatsPerGridLine) {
    gridResolutionBeats = beatsPerGridLine;
    repaint();
}

void TimeRuler::setSnapEnabled(bool enabled) {
    snapEnabled = enabled;
}

void TimeRuler::setTimeOffset(double offset) {
    timeOffset = offset;
    repaint();
}

void TimeRuler::setBarOrigin(double origin) {
    if (barOrigin != origin) {
        barOrigin = origin;
        repaint();
    }
}

void TimeRuler::setRelativeMode(bool relative) {
    relativeMode = relative;
    repaint();
}

void TimeRuler::setClipLength(double length) {
    clipLength = length;
    repaint();
}

void TimeRuler::setPlayheadPosition(double position) {
    if (playheadPosition != position) {
        playheadPosition = position;
        repaint();
    }
}

void TimeRuler::setPlayheadHandlePosition(double position) {
    if (playheadHandlePosition_ != position) {
        playheadHandlePosition_ = position;
        repaint();
    }
}

void TimeRuler::setEditCursorPosition(double position, bool blinkVisible) {
    editCursorPosition_ = position;
    editCursorVisible_ = blinkVisible;
    repaint();
}

void TimeRuler::setLeftPadding(int padding) {
    leftPadding = padding;
    repaint();
}

void TimeRuler::setLoopRegion(double offset, double length, bool enabled, bool active) {
    loopOffset = offset;
    loopLength = length;
    loopEnabled = enabled;
    loopActive = active;

    // Sync loop interaction helper with absolute pixel coordinates
    // Don't reset during an active drag — it causes feedback loops
    if (!loopInteraction_.isDragging()) {
        if (enabled && length > 0.0) {
            double loopStartTime = relativeMode ? loopOffset : (timeOffset + loopOffset);
            double loopEndTime = loopStartTime + loopLength;
            loopInteraction_.setLoopRange(loopStartTime, loopEndTime, true);
            initLoopInteraction();
        } else {
            loopInteraction_.setLoopRange(-1.0, -1.0, false);
        }
    }

    repaint();
}

void TimeRuler::setLoopPhaseMarker(double position, bool visible) {
    loopPhasePosition = position;
    loopPhaseVisible = visible;
    // No phase: the marker sits on the loop start, revealed on hover.
    loopPhaseHoverOnly = !visible && loopEnabled && (position == 0.0 || position == loopOffset);
    repaint();
}

void TimeRuler::setLinkedViewport(juce::Viewport* viewport) {
    linkedViewport = viewport;
    if (linkedViewport) {
        // Start timer for real-time scroll sync (60fps)
        startTimerHz(60);
        lastViewportX = linkedViewport->getViewPositionX();
    } else {
        stopTimer();
    }
}

void TimeRuler::timerCallback() {
    if (linkedViewport) {
        int currentX = linkedViewport->getViewPositionX();
        if (currentX != lastViewportX) {
            lastViewportX = currentX;
            repaint();
        }
    }
}

int TimeRuler::getPreferredHeight() {
    return LayoutConfig::getInstance().timeRulerHeight;
}

juce::String TimeRuler::getTooltip() {
    const auto at = getMouseXYRelative();
    if (const auto edge = clipEdgeAt(at.x, at.y); edge != ClipEdge::None)
        return edge == ClipEdge::Start ? "Drag to change where the clip starts."
                                       : "Drag to change where the clip ends.";
    if (loopInteraction_.getCursor(at.x, at.y) != juce::MouseCursor::NormalCursor)
        return "Loop: drag an end to change its length, or drag the bar to move it.";

    juce::String text = "Drag up or down to zoom. Drag left or right to scroll.";
    if (onTicks(at.y)) {
        if (onEditCursorRequested)
            text << " Double-click to place the edit cursor.";
    } else if (onZoomToLoopRequested) {
        text << (loopEnabled ? " Double-click to zoom to the loop."
                             : " Double-click to zoom to the clip.");
    }
    return text;
}

void TimeRuler::mouseDown(const juce::MouseEvent& event) {
    pressOnTicks_ = onTicks(event.y);

    // Alt+click near phase marker → start phase drag
    if (event.mods.isAltDown() && loopEnabled && (loopPhaseVisible || loopPhaseHoverOnly)) {
        double phaseTime = relativeMode ? loopPhasePosition : (timeOffset + loopPhasePosition);
        int phaseX = positionToPixel(phaseTime);
        if (std::abs(event.x - phaseX) <= 8) {
            dragMode = DragMode::PhaseDrag;
            setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
            return;
        }
    }

    if (const auto edge = clipEdgeAt(event.x, event.y); edge != ClipEdge::None) {
        clipEdgeDrag_ = edge;
        clipDragStart_ = markerStart();
        clipDragEnd_ = markerEnd();
        clipDragMin_ = clipStartFloor_.value_or(relativeMode ? -timeOffset : 0.0);
        clipDragFrom_ = edge == ClipEdge::Start ? clipDragStart_ : clipDragEnd_;
        clipDragReported_ = false;
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        return;
    }

    // Try loop marker interaction first
    if (loopInteraction_.mouseDown(event.x, event.y))
        return;

    mouseDownX = event.x;
    mouseDownY = event.y;
    lastDragX = event.x;
    zoomStartValue = zoom;
    dragMode = DragMode::None;
    dragGestureAxis = GestureAxis::Vertical;

    // Capture anchor time at mouse position
    zoomAnchor = pixelToPosition(event.x);
    zoomAnchor = juce::jlimit(0.0, timelineLength, zoomAnchor);
}

void TimeRuler::mouseDrag(const juce::MouseEvent& event) {
    // Phase marker drag
    if (dragMode == DragMode::PhaseDrag) {
        double newPhaseTime = pixelToPosition(event.x);
        // Convert to relative time if needed
        if (!relativeMode) {
            newPhaseTime -= timeOffset;
        }
        newPhaseTime = juce::jmax(0.0, newPhaseTime);
        newPhaseTime = snapPosition(newPhaseTime);
        // Clamp to loop length
        if (loopLength > 0.0) {
            newPhaseTime = juce::jmin(newPhaseTime, loopOffset + loopLength);
        }
        if (onPhaseMarkerChanged) {
            onPhaseMarkerChanged(newPhaseTime);
        }
        return;
    }

    if (clipEdgeDrag_ != ClipEdge::None) {
        // A clip keeps at least a sixteenth, and its start stays on the timeline.
        const double minLength = fromBeats(0.25);
        const double time = snappedPositionAt(event.x);
        const bool startEdge = clipEdgeDrag_ == ClipEdge::Start;
        auto& edge = startEdge ? clipDragStart_ : clipDragEnd_;
        const double moved = startEdge ? juce::jlimit(clipDragMin_, clipDragEnd_ - minLength, time)
                                       : juce::jmax(clipDragStart_ + minLength, time);
        if (std::abs(moved - edge) > 1e-9) {
            edge = moved;
            repaint();
            clipDragReported_ = true;
            if (onClipEdgeDragged)
                onClipEdgeDragged(startEdge, edge, false);
        }
        return;
    }

    // Try loop marker interaction first
    if (loopInteraction_.mouseDrag(event.x, event.y))
        return;

    const int deltaX = std::abs(event.x - mouseDownX);
    const int deltaY = std::abs(event.y - mouseDownY);

    // Determine drag mode if not yet set
    if (dragMode == DragMode::None) {
        if (deltaX > DRAG_THRESHOLD || deltaY > DRAG_THRESHOLD) {
            dragGestureAxis = (deltaX > deltaY) ? GestureAxis::Horizontal : GestureAxis::Vertical;
            const int dragDelta = dragGestureAxis == GestureAxis::Horizontal ? event.x - mouseDownX
                                                                             : mouseDownY - event.y;
            const auto gesture = GestureRouter::getInstance().resolveDrag(
                gestureContext_, GestureArea::Ruler, dragGestureAxis, event.mods,
                static_cast<float>(dragDelta), {mouseDownX, mouseDownY});
            dragMode = gesture.type == GestureActionType::ZoomHorizontal
                           ? DragMode::Zooming
                           : (dragGestureAxis == GestureAxis::Horizontal ? DragMode::Scrolling
                                                                         : DragMode::None);
        }
    }

    if (dragMode == DragMode::Zooming) {
        const int dragDelta = dragGestureAxis == GestureAxis::Horizontal ? event.x - mouseDownX
                                                                         : mouseDownY - event.y;
        const auto gesture = GestureRouter::getInstance().resolveDrag(
            gestureContext_, GestureArea::Ruler, dragGestureAxis, event.mods,
            static_cast<float>(dragDelta), {mouseDownX, mouseDownY});
        if (gesture.type != GestureActionType::ZoomHorizontal)
            return;

        double newZoom = zoomStartValue * std::pow(2.0, gesture.magnitude);

        // Clamp zoom to reasonable limits (pixels per beat)
        newZoom = juce::jlimit(1.0, 50000.0, newZoom);

        if (dragDelta > 0) {
            setMouseCursor(CursorManager::getInstance().getZoomInCursor());
        } else if (dragDelta < 0) {
            setMouseCursor(CursorManager::getInstance().getZoomOutCursor());
        }

        if (onZoomChanged) {
            onZoomChanged(newZoom, zoomAnchor, mouseDownX);
        }
    } else if (dragMode == DragMode::Scrolling) {
        // Calculate scroll delta (inverted - drag right scrolls left)
        int scrollDelta = lastDragX - event.x;
        lastDragX = event.x;

        if (onScrollRequested && scrollDelta != 0) {
            onScrollRequested(scrollDelta);
        }
    }
}

void TimeRuler::mouseUp(const juce::MouseEvent& event) {
    // A drag can end anywhere; only a later move off the ticks starts the lens delay.
    wasOnTicks_ = overTicks(event.y);

    if (dragMode == DragMode::PhaseDrag) {
        if (onPhaseDragEnded) {
            double finalPhaseTime = pixelToPosition(event.x);
            if (!relativeMode)
                finalPhaseTime -= timeOffset;
            finalPhaseTime = juce::jmax(0.0, finalPhaseTime);
            finalPhaseTime = snapPosition(finalPhaseTime);
            if (loopLength > 0.0)
                finalPhaseTime = juce::jmin(finalPhaseTime, loopOffset + loopLength);
            onPhaseDragEnded(finalPhaseTime);
        }
        dragMode = DragMode::None;
        setMouseCursor(cursorAt(event.x, event.y, event.mods));
        return;
    }

    if (clipEdgeDrag_ != ClipEdge::None) {
        const bool startEdge = clipEdgeDrag_ == ClipEdge::Start;
        const double edge = startEdge ? clipDragStart_ : clipDragEnd_;
        clipEdgeDrag_ = ClipEdge::None;
        // A drag that moved and came back still finishes: the live updates changed the clip.
        if ((clipDragReported_ || std::abs(edge - clipDragFrom_) > 1e-9) && onClipEdgeDragged)
            onClipEdgeDragged(startEdge, edge, true);
        setMouseCursor(cursorAt(event.x, event.y, event.mods));
        repaint();
        return;
    }

    // Complete loop marker interaction
    if (loopInteraction_.mouseUp(event.x, event.y)) {
        if (onLoopDragEnded)
            onLoopDragEnded(loopInteraction_.getStartPosition(), loopInteraction_.getEndPosition());
        return;
    }

    // If it was a click (not a drag), handle playhead positioning
    if (dragMode == DragMode::None) {
        int deltaX = std::abs(event.x - mouseDownX);
        int deltaY = std::abs(event.y - mouseDownY);

        if (deltaX <= DRAG_THRESHOLD && deltaY <= DRAG_THRESHOLD) {
            double time = pixelToPosition(event.x);
            if (time >= 0.0 && time <= timelineLength) {
                const bool bypassSnap = event.mods.isAltDown();
                if (!bypassSnap)
                    time = snappedPositionAt(event.x);
                // The lens area above only zooms; a click there places nothing.
                if (pressOnTicks_ && onPlayheadPositionClicked)
                    onPlayheadPositionClicked(time, bypassSnap);
            }
        }
    }

    dragMode = DragMode::None;
    setMouseCursor(cursorAt(event.x, event.y, event.mods));
}

void TimeRuler::mouseDoubleClick(const juce::MouseEvent& event) {
    // Above the ticks, a double-click fits the view to the loop, or to the clip when it
    // does not loop.
    if (!pressOnTicks_) {
        const double origin = relativeMode ? 0.0 : timeOffset;
        if (onZoomToLoopRequested && loopEnabled && loopLength > 0.0)
            onZoomToLoopRequested(origin + loopOffset, origin + loopOffset + loopLength);
        else if (onZoomToLoopRequested && clipLength > 0.0)
            onZoomToLoopRequested(origin, origin + clipLength);
        return;
    }

    // A double-click on the time ticks places the edit cursor.
    double time = pixelToPosition(event.x);
    if (time >= 0.0 && time <= timelineLength) {
        const bool bypassSnap = event.mods.isAltDown();
        if (!bypassSnap)
            time = snappedPositionAt(event.x);
        if (onEditCursorRequested)
            onEditCursorRequested(time, bypassSnap);
    }
}

bool TimeRuler::onTicks(int y) const {
    return overTicks(y) || tickHold_;
}

void TimeRuler::trackTickZone(int y) {
    if (overTicks(y)) {
        wasOnTicks_ = true;
        tickHold_ = false;
        lensDelay_.stopTimer();
    } else if (wasOnTicks_) {
        wasOnTicks_ = false;
        tickHold_ = true;
        lensDelay_.startTimer(LENS_DELAY_MS);
    }
}

void TimeRuler::endTickHold() {
    lensDelay_.stopTimer();
    tickHold_ = false;
    if (isMouseOver() && !isMouseButtonDown()) {
        const auto pos = getMouseXYRelative();
        setMouseCursor(cursorAt(pos.x, pos.y, juce::ModifierKeys::getCurrentModifiers()));
    }
}

juce::MouseCursor TimeRuler::cursorAt(int x, int y, juce::ModifierKeys mods) const {
    juce::MouseCursor desiredCursor =
        onTicks(y) ? juce::MouseCursor::IBeamCursor : CursorManager::getInstance().getZoomCursor();

    // Alt+hover near phase marker shows resize cursor
    if (mods.isAltDown() && loopEnabled && (loopPhaseVisible || loopPhaseHoverOnly)) {
        double phaseTime = relativeMode ? loopPhasePosition : (timeOffset + loopPhasePosition);
        int phaseX = positionToPixel(phaseTime);
        if (std::abs(x - phaseX) <= 8) {
            desiredCursor = juce::MouseCursor::LeftRightResizeCursor;
        }
    }

    if (clipEdgeAt(x, y) != ClipEdge::None)
        return juce::MouseCursor::LeftRightResizeCursor;

    // Always consult loopInteraction for the cursor — its hit-zone may extend
    // a few pixels above the visible strip, and previously gating on a strict
    // inLoopStrip check left the zoom cursor showing in that band even though
    // a click there got captured as a loop-region drag.
    if (desiredCursor == CursorManager::getInstance().getZoomCursor() ||
        desiredCursor == juce::MouseCursor::IBeamCursor) {
        auto loopCursor = loopInteraction_.getCursor(x, y);
        if (loopCursor != juce::MouseCursor::NormalCursor)
            desiredCursor = std::move(loopCursor);
    }
    return desiredCursor;
}

void TimeRuler::mouseMove(const juce::MouseEvent& event) {
    trackTickZone(event.y);
    setMouseCursor(cursorAt(event.x, event.y, event.mods));

    // Check proximity to phase marker for hover display
    if (loopPhaseHoverOnly) {
        double phaseTime = relativeMode ? loopPhasePosition : (timeOffset + loopPhasePosition);
        int phaseX = positionToPixel(phaseTime);
        bool wasHovered = loopPhaseHovered;
        loopPhaseHovered = std::abs(event.x - phaseX) <= 8;
        if (loopPhaseHovered != wasHovered) {
            repaint();
        }
    }
}

void TimeRuler::mouseExit(const juce::MouseEvent& /*event*/) {
    wasOnTicks_ = false;
    endTickHold();
    setMouseCursor(juce::MouseCursor::NormalCursor);
    if (loopPhaseHovered) {
        loopPhaseHovered = false;
        repaint();
    }
}

void TimeRuler::mouseWheelMove(const juce::MouseEvent& event,
                               const juce::MouseWheelDetails& wheel) {
    const auto gesture = GestureRouter::getInstance().resolve(
        gestureContext_, GestureArea::Ruler, wheel, event.mods, event.getPosition());
    if (gesture.type != GestureActionType::ScrollHorizontal || !onScrollRequested)
        return;

    const int scrollAmount = static_cast<int>(-gesture.magnitude);
    if (scrollAmount != 0)
        onScrollRequested(scrollAmount);
}

void TimeRuler::drawSecondsMode(juce::Graphics& g) {
    const int height = getHeight();
    const int width = getWidth();
    int tickBottom = height;

    // Calculate marker interval based on zoom
    double interval = calculateMarkerInterval();

    // Labels are seconds at the ruler's tempo, whatever its unit.
    const double secondsPerBeat = 60.0 / tempo;
    double startTime = pixelToBeats(0) * secondsPerBeat;
    startTime = std::floor(startTime / interval) * interval;
    startTime = std::max<double>(startTime, 0);
    const double endTime = toBeats(timelineLength) * secondsPerBeat;

    // Draw markers
    g.setFont(FontManager::getInstance().getUIFont(11.0f));

    for (double time = startTime; time <= endTime; time += interval) {
        int x = beatsToPixel(time / secondsPerBeat);

        if (x < 0)
            continue;
        if (x > width)
            break;

        // Determine if this is a major marker (every 5 intervals or at round numbers)
        bool isMajor = std::fmod(time, interval * 5) < 0.001 || std::fmod(time, 1.0) < 0.001;

        int tickHeight = isMajor ? tickHeightMajor() : tickHeightMinor();

        // Draw tick
        g.setColour(
            ActiveTheme::getColour(isMajor ? ActiveTheme::TEXT_SECONDARY : ActiveTheme::TEXT_DIM));
        g.drawVerticalLine(x, static_cast<float>(tickBottom - tickHeight),
                           static_cast<float>(tickBottom));

        // Draw label for major ticks
        if (isMajor) {
            bool hasLoop = loopEnabled && loopLength > 0.0;
            int loopSpace = hasLoop && !compact_ ? loopStripHeight() : 0;
            int lblBottom = tickBottom - tickHeightMajor() - loopSpace;
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
            juce::String label = formatTimeLabel(time, interval);
            g.drawText(label, x - 30, 1, 60, lblBottom - 1, juce::Justification::centredTop, false);
        }
    }
}

void TimeRuler::drawBarsBeatsMode(juce::Graphics& g) {
    const int height = getHeight();
    const int width = getWidth();

    // Display interval in beats. Match the arrangement exactly
    // (GridConstants::computeGridInterval): adapt to zoom so lines stay at least
    // ~50px apart, growing to multi-bar steps when zoomed out. A finer snap grid
    // still snaps but never forces the display denser than the adaptive interval.
    constexpr int minPixelSpacing = 50;  // matches LayoutConfig::minGridPixelSpacing
    const double barLengthBeats = getBeatsPerBar();
    const double sigBeat = signatureBeatLength(timeSigDenominator);
    const double frac = GridConstants::findBeatSubdivision(zoom, sigBeat, minPixelSpacing);
    double intervalBeats =
        (frac > 0.0) ? frac
                     : barLengthBeats *
                           GridConstants::findBarMultiple(zoom, barLengthBeats, minPixelSpacing);
    intervalBeats = std::max(intervalBeats, gridResolutionBeats);

    double pixelsPerBeat = zoom * sigBeat;
    double pixelsPerBar = zoom * barLengthBeats;

    // Check if grid interval aligns with bar and beat boundaries
    bool alignsWithBars = GridConstants::gridAlignsWithBars(intervalBeats, barLengthBeats);
    bool alignsWithBeats = GridConstants::gridAlignsWithBeats(intervalBeats, sigBeat);
    bool gridAligned = alignsWithBars && alignsWithBeats;

    int tickBottom = height;
    bool hasLoopStrip = loopEnabled && loopLength > 0.0;
    int loopStripSpace = hasLoopStrip && !compact_ ? loopStripHeight() : 0;
    int labelY = compact_ && hasLoopStrip ? loopStripHeight() : 1;
    int labelBottom = tickBottom - tickHeightMajor() - loopStripSpace;
    const auto labelBox = [&](int x, int halfWidth) {
        return juce::Rectangle<int>(x - halfWidth, labelY, halfWidth * 2, labelBottom - labelY);
    };
    const auto labelJustification = juce::Justification::centred;
    int mediumTickHeight = tickHeightMajor() * 2 / 3;

    // Determine bar label interval. When the display interval already spans
    // multiple bars (zoomed out), label every grid line so labels match the
    // lines, exactly as the arrangement does. Only thin by pixel width when the
    // grid is still at single-bar (or finer) resolution.
    int gridBarMultiple = 1;
    if (intervalBeats >= barLengthBeats)
        gridBarMultiple = static_cast<int>(std::round(intervalBeats / barLengthBeats));
    int barLabelInterval = gridBarMultiple;
    if (gridBarMultiple <= 1) {
        if (pixelsPerBar < 40)
            barLabelInterval = 8;
        else if (pixelsPerBar < 60)
            barLabelInterval = 4;
        else if (pixelsPerBar < 90)
            barLabelInterval = 2;
    }

    int currentScrollOffset = linkedViewport ? linkedViewport->getViewPositionX() : scrollOffset;
    double barOriginBeats = toBeats(barOrigin);

    // Bars count from the origin; those before it read 0, -1, ... back to the timeline's start.
    const double firstVisibleBeat = std::max(0.0, (currentScrollOffset - leftPadding) / zoom);
    const auto startStep =
        static_cast<long long>(std::floor((firstVisibleBeat - barOriginBeats) / intervalBeats));

    double totalTimelineBeats = toBeats(timelineLength);
    // Determine which musical subdivision level to label (must be power-of-2 division of a beat).
    // We pick the coarsest level where labels fit without overlap (~65px per label).
    // Levels: 1/2 beat, 1/4, 1/8, 1/16, 1/32 — we never label finer than 1/32.
    double subdivLabelBeats = 0.0;  // 0 = don't show subdivision labels
    {
        const double subdivLevels[] = {0.5, 0.25, 0.125, 0.0625, 0.03125};
        for (double level : subdivLevels) {
            if (level >= sigBeat)
                continue;
            double pixelsPerLevel = level * zoom;
            if (pixelsPerLevel >= 65.0) {
                subdivLabelBeats = level;
            } else {
                break;  // finer levels won't fit either
            }
        }
    }

    // Musical subdivision names: "+" for upbeats (1/2), "e" "+" "a" for 1/4 subdivisions
    // For finer subdivisions, use numeric index within the subdivision level.

    // Compute beat label interval: use power-of-2 steps so labels are evenly spaced
    // (e.g. show every beat, every 2nd beat, every 4th beat)
    int beatLabelInterval = 1;
    if (pixelsPerBeat >= 20 && pixelsPerBeat < 60) {
        int raw = std::max(1, static_cast<int>(std::ceil(55.0 / pixelsPerBeat)));
        // Round up to next power of 2 for even spacing
        beatLabelInterval = 1;
        while (beatLabelInterval < raw)
            beatLabelInterval *= 2;
    }

    // Pass 1: Draw grid ticks only (no labels)
    for (long long step = startStep;; ++step) {
        double beat = barOriginBeats + step * intervalBeats;
        if (beat > totalTimelineBeats)
            break;

        int x = static_cast<int>(std::round(beat * zoom)) - currentScrollOffset + leftPadding;
        if (x > width)
            break;
        if (x < 0 || beat < 0.0)
            continue;

        if (gridAligned) {
            double beatsFromOrigin = step * intervalBeats;
            auto [isBarStart, isBeatStart] =
                GridConstants::classifyBeatPosition(beatsFromOrigin, barLengthBeats, sigBeat);

            if (isBarStart) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                g.drawVerticalLine(x, static_cast<float>(tickBottom - tickHeightMajor()),
                                   static_cast<float>(tickBottom));
            } else if (isBeatStart) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY).withAlpha(0.7f));
                g.drawVerticalLine(x, static_cast<float>(tickBottom - mediumTickHeight),
                                   static_cast<float>(tickBottom));
            } else {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
                g.drawVerticalLine(x, static_cast<float>(tickBottom - tickHeightMinor()),
                                   static_cast<float>(tickBottom));
            }
        } else {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.drawVerticalLine(x, static_cast<float>(tickBottom - tickHeightMinor()),
                               static_cast<float>(tickBottom));
        }
    }

    // Pass 2: Bar labels (highest priority — always drawn when interval allows)
    {
        // Iterate by bar
        const auto startBarStep = static_cast<long long>(
            std::floor((firstVisibleBeat - barOriginBeats) / barLengthBeats));

        for (long long barStep = startBarStep;; ++barStep) {
            double beat = barOriginBeats + barStep * barLengthBeats;
            if (beat > totalTimelineBeats)
                break;

            int x = static_cast<int>(std::round(beat * zoom)) - currentScrollOffset + leftPadding;
            if (x > width)
                break;
            if (x < 0 || beat < 0.0)
                continue;

            int bar = static_cast<int>(barStep) + 1;
            if ((bar - 1) % barLabelInterval == 0) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
                g.setFont(FontManager::getInstance().getUIFont(12.0f).boldened());
                g.drawText(juce::String(bar), labelBox(x, 35), labelJustification);
            }

            // Also draw bar tick for non-aligned grids (aligned grids drew it in pass 1)
            if (!gridAligned) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                g.drawVerticalLine(x, static_cast<float>(tickBottom - tickHeightMajor()),
                                   static_cast<float>(tickBottom));
            }
        }
    }

    // Pass 3: Beat labels (skip beat 1 = bar start, check overlap with bar labels)
    if (pixelsPerBeat >= 20) {
        const auto startBeatStep =
            static_cast<long long>(std::floor((firstVisibleBeat - barOriginBeats) / sigBeat));

        for (long long beatStep = startBeatStep;; ++beatStep) {
            double beat = barOriginBeats + static_cast<double>(beatStep) * sigBeat;
            if (beat > totalTimelineBeats)
                break;

            int x = static_cast<int>(std::round(beat * zoom)) - currentScrollOffset + leftPadding;
            if (x > width)
                break;
            if (x < 0 || beat < 0.0)
                continue;

            auto beatsFromOrigin = static_cast<double>(beatStep) * sigBeat;
            const double barIndex = std::floor((beatsFromOrigin + 0.001) / barLengthBeats);
            double barRemainder = beatsFromOrigin - barIndex * barLengthBeats;
            bool isBarStart = barRemainder < 0.001 || barRemainder > barLengthBeats - 0.001;
            if (isBarStart)
                continue;

            int bar = static_cast<int>(barIndex) + 1;
            int beatInBar = static_cast<int>(std::round(barRemainder / sigBeat)) + 1;

            // Uniform interval: show every Nth beat within each bar (0-based index)
            if ((beatInBar - 1) % beatLabelInterval != 0)
                continue;

            // Check overlap with nearest bar label
            double barBeat = barOriginBeats + static_cast<double>(bar - 1) * barLengthBeats;
            int barX =
                static_cast<int>(std::round(barBeat * zoom)) - currentScrollOffset + leftPadding;
            if (std::abs(x - barX) < 40)
                continue;

            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
            g.setFont(FontManager::getInstance().getUIFont(10.0f));
            g.drawText(juce::String(bar) + "." + juce::String(beatInBar), labelBox(x, 25),
                       labelJustification);

            // Also draw beat tick for non-aligned grids
            if (!gridAligned) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY).withAlpha(0.7f));
                g.drawVerticalLine(x, static_cast<float>(tickBottom - mediumTickHeight),
                                   static_cast<float>(tickBottom));
            }
        }
    }

    // Pass 4: Subdivision labels at musically meaningful positions
    if (subdivLabelBeats > 0.0 && gridAligned) {
        // Iterate at the subdivision label level (not at grid resolution)
        const auto startSubdivStep = static_cast<long long>(
            std::floor((firstVisibleBeat - barOriginBeats) / subdivLabelBeats));

        for (long long subdivStep = startSubdivStep;; ++subdivStep) {
            double beatsFromOrigin = subdivStep * subdivLabelBeats;
            double beat = barOriginBeats + beatsFromOrigin;
            if (beat > totalTimelineBeats)
                break;

            int x = static_cast<int>(std::round(beat * zoom)) - currentScrollOffset + leftPadding;
            if (x > width)
                break;
            if (x < 0 || beat < 0.0)
                continue;

            // Skip positions that are bar or beat starts (already labeled)
            auto [isBarStart, isBeatStart] =
                GridConstants::classifyBeatPosition(beatsFromOrigin, barLengthBeats, sigBeat);
            if (isBarStart || isBeatStart)
                continue;

            const double barIndex = std::floor(beatsFromOrigin / barLengthBeats);
            double beatsInBar = beatsFromOrigin - barIndex * barLengthBeats;

            int bar = static_cast<int>(barIndex) + 1;
            int beatInBar = static_cast<int>(beatsInBar / sigBeat) + 1;
            double subdivInBeat = std::fmod(beatsInBar, sigBeat);

            // Check overlap with nearest bar label
            double barBeat = barOriginBeats + static_cast<double>(bar - 1) * barLengthBeats;
            int barX =
                static_cast<int>(std::round(barBeat * zoom)) - currentScrollOffset + leftPadding;
            if (std::abs(x - barX) < 45)
                continue;

            // Check overlap with nearest beat labels
            double beatBeat = barOriginBeats + std::floor(beatsFromOrigin / sigBeat) * sigBeat;
            int beatX =
                static_cast<int>(std::round(beatBeat * zoom)) - currentScrollOffset + leftPadding;
            double nextBeatBeat = beatBeat + sigBeat;
            int nextBeatX = static_cast<int>(std::round(nextBeatBeat * zoom)) -
                            currentScrollOffset + leftPadding;
            if (std::abs(x - beatX) < 35 || std::abs(x - nextBeatX) < 35)
                continue;

            // bar.beat.16th — fixed 16th-note labels only
            constexpr double k16th = 0.25;
            constexpr double eps = 0.001;
            double pos16th = subdivInBeat / k16th;
            int sixteenth = static_cast<int>(std::round(pos16th));
            bool isOn16th = std::abs(pos16th - sixteenth) < eps && sixteenth > 0;

            if (isOn16th) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
                g.setFont(FontManager::getInstance().getUIFont(8.0f));
                g.drawText(juce::String(bar) + "." + juce::String(beatInBar) + "." +
                               juce::String(sixteenth + 1),
                           labelBox(x, 30), labelJustification);
            }
        }
    }

    // Draw loop region strip between labels and ticks. Uses the shared
    // LoopStripRenderer so it matches the arrangement and every clip editor.
    if (loopEnabled && loopLength > 0.0) {
        double loopStartTime = relativeMode ? loopOffset : (timeOffset + loopOffset);
        double loopEndTime = loopStartTime + loopLength;

        int loopStartX = positionToPixel(loopStartTime);
        int loopEndX = positionToPixel(loopEndTime);

        if (loopEndX >= 0 && loopStartX <= width) {
            LoopStripRenderer::draw(g, static_cast<float>(loopStartX), static_cast<float>(loopEndX),
                                    loopStripTop(), loopStripHeight(), width, loopActive);
        }
    }

    // Clip markers sit behind the phase marker, the edit cursor and the playhead.
    drawClipMarkers(g);

    // Draw loop phase marker (yellow)
    if ((loopPhaseVisible || loopPhaseHovered) && loopEnabled) {
        double phaseTime = relativeMode ? loopPhasePosition : (timeOffset + loopPhasePosition);
        int phaseX = positionToPixel(phaseTime);
        if (phaseX >= 0 && phaseX <= width) {
            auto col = ActiveTheme::getColour(ActiveTheme::OFFSET_MARKER);
            float alpha = loopPhaseVisible ? 1.0f : 0.4f;
            int tickAreaTop = height - tickHeightMajor();
            g.setColour(col.withAlpha(alpha));
            g.fillRect(phaseX - 1, tickAreaTop, 2, tickHeightMajor());
            // Downward triangle at top of tick area
            juce::Path flag;
            auto fx = static_cast<float>(phaseX);
            auto triTop = static_cast<float>(tickAreaTop);
            flag.addTriangle(fx - 5.0f, triTop, fx + 5.0f, triTop, fx, triTop + 8.0f);
            g.fillPath(flag);
        }
    }

    // Draw edit cursor line (blinking white)
    if (editCursorPosition_ >= 0.0 && editCursorVisible_) {
        double displayTime =
            relativeMode ? (editCursorPosition_ - timeOffset) : editCursorPosition_;
        int cursorX = positionToPixel(displayTime);
        if (cursorX >= 0 && cursorX <= width) {
            g.setColour(juce::Colours::black.withAlpha(0.5f));
            g.drawLine(static_cast<float>(cursorX - 1), 0.f, static_cast<float>(cursorX - 1),
                       static_cast<float>(height), 1.f);
            g.drawLine(static_cast<float>(cursorX + 1), 0.f, static_cast<float>(cursorX + 1),
                       static_cast<float>(height), 1.f);
            g.setColour(juce::Colours::white);
            g.drawLine(static_cast<float>(cursorX), 0.f, static_cast<float>(cursorX),
                       static_cast<float>(height), 2.f);
        }
    }

    // Draw global playhead/edit handle in the lower strip.
    if (playheadHandlePosition_ >= 0.0) {
        int handleX = positionToPixel(playheadHandlePosition_);
        if (handleX >= 0 && handleX <= width) {
            int tickAreaTop = height - tickHeightMajor();
            clearTickUnder(g, handleX);
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));

            // Size the triangle to the playhead band (the tick area below the
            // label divider) so it fills that rectangle instead of poking past
            // the ruler bottom into the grid.
            // Centred on x, as the editor's playhead and clip edge lines below it are.
            juce::Path triangle;
            const auto x = static_cast<float>(handleX);
            const auto yTop = static_cast<float>(tickAreaTop);
            const auto yTip = static_cast<float>(height - 1);
            triangle.addTriangle(x - 6.0f, yTop, x + 6.0f, yTop, x, yTip);
            g.fillPath(triangle);
        }
    }

    // Playhead tick if playing; the owner has already placed it on this ruler's axis. Editor
    // rulers leave it to the editor's playback line, as the arrangement does.
    if (playheadPosition >= 0.0 && !compact_) {
        int playheadX = positionToPixel(playheadPosition);
        if (playheadX >= 0 && playheadX <= width) {
            int tickAreaTop = height - tickHeightMajor();
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
            g.fillRect(playheadX - 1, tickAreaTop, 2, tickHeightMajor());
        }
    }
}

double TimeRuler::calculateMarkerInterval() const {
    // Target roughly 80-120 pixels between major markers
    // zoom is ppb, convert to pps for seconds-mode interval calculation
    double pps = zoom * tempo / 60.0;
    double targetPixels = 100.0;
    double targetInterval = (pps > 0) ? targetPixels / pps : 1.0;

    // Round to nice intervals: 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, etc.
    static const double niceIntervals[] = {0.01, 0.02, 0.05, 0.1,  0.2,  0.5,   1.0,   2.0,
                                           5.0,  10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0};

    for (double interval : niceIntervals) {
        if (interval >= targetInterval * 0.5) {
            return interval;
        }
    }

    return 600.0;  // 10 minutes
}

juce::String TimeRuler::formatTimeLabel(double time, double interval) {
    int totalSeconds = static_cast<int>(time);
    int minutes = totalSeconds / 60;
    int seconds = totalSeconds % 60;

    if (interval < 1.0) {
        // Show milliseconds
        int ms = static_cast<int>((time - totalSeconds) * 1000);
        if (minutes > 0) {
            return juce::String::formatted("%d:%02d.%03d", minutes, seconds, ms);
        }
        return juce::String::formatted("%d.%03d", seconds, ms);
    } else if (interval < 60.0) {
        // Show seconds
        if (minutes > 0) {
            return juce::String::formatted("%d:%02d", minutes, seconds);
        }
        return juce::String::formatted("%ds", seconds);
    } else {
        // Show minutes
        return juce::String::formatted("%d:%02d", minutes, seconds);
    }
}

double TimeRuler::toBeats(double position) const {
    return unit_ == Unit::Beats ? position : position * tempo / 60.0;
}

double TimeRuler::fromBeats(double beats) const {
    return unit_ == Unit::Beats ? beats : beats * 60.0 / tempo;
}

double TimeRuler::pixelToBeats(int pixel) const {
    // Use linked viewport's position for real-time scroll sync
    int currentScrollOffset = linkedViewport ? linkedViewport->getViewPositionX() : scrollOffset;
    return zoom > 0 ? (pixel + currentScrollOffset - leftPadding) / zoom : 0.0;
}

int TimeRuler::beatsToPixel(double beats) const {
    int currentScrollOffset = linkedViewport ? linkedViewport->getViewPositionX() : scrollOffset;
    return static_cast<int>(std::round(beats * zoom)) - currentScrollOffset + leftPadding;
}

double TimeRuler::pixelToPosition(int pixel) const {
    return fromBeats(pixelToBeats(pixel));
}

int TimeRuler::positionToPixel(double position) const {
    return beatsToPixel(toBeats(position));
}

double TimeRuler::snapBeatsToGrid(double beats) const {
    if (!snapEnabled)
        return beats;

    // The grid counts from the bar origin, where the drawn lines start.
    const double origin = toBeats(barOrigin);
    const double grid = gridResolutionBeats > 0.0 ? gridResolutionBeats : 1.0;
    return origin + std::round((beats - origin) / grid) * grid;
}

double TimeRuler::snapPosition(double position) const {
    if (!snapEnabled)
        return position;
    return fromBeats(snapBeatsToGrid(toBeats(position)));
}

double TimeRuler::snappedPositionAt(int pixel) const {
    return fromBeats(snapBeatsToGrid(pixelToBeats(pixel)));
}

void TimeRuler::initLoopInteraction() {
    LoopMarkerInteraction::Host host;
    host.pixelToPosition = [this](int pixel) { return pixelToPosition(pixel); };
    host.positionToPixel = [this](double position) { return positionToPixel(position); };
    host.snapPosition = [this](double position) -> double { return snapPosition(position); };
    host.onLoopChanged = [this](double start, double end) {
        if (onLoopRegionChanged)
            onLoopRegionChanged(start, end);
    };
    host.onRepaint = [this]() { repaint(); };
    host.maxPosition = timelineLength;
    host.topBorderY = loopStripTop();
    host.topBorderThreshold = loopStripHeight();
    loopInteraction_.setHost(std::move(host));
}

}  // namespace magda
