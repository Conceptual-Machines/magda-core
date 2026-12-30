// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TimelineComponent.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <utility>

#include "../../themes/ActiveTheme.hpp"
#include "../../themes/CursorManager.hpp"
#include "../../themes/FontManager.hpp"
#include "Config.hpp"
#include "LoopStripRenderer.hpp"
#include "core/GestureRouter.hpp"
#include "core/TempoUtils.hpp"
#include "project/ProjectManager.hpp"

namespace magda {

namespace {

juce::Range<int> getVisibleXRange(const juce::Graphics& g, int componentWidth) {
    auto clip = g.getClipBounds();
    int left = juce::jlimit(0, componentWidth, clip.getX());
    int right = juce::jlimit(0, componentWidth, clip.getRight());
    return {left, right};
}

juce::Rectangle<int> getVisibleRect(const juce::Graphics& g, int componentWidth, int startX,
                                    int endX, int y, int height) {
    auto visibleX = getVisibleXRange(g, componentWidth);
    int left = juce::jmax(startX, visibleX.getStart());
    int right = juce::jmin(endX, visibleX.getEnd());

    if (right <= left || height <= 0)
        return {};

    return {left, y, right - left, height};
}

/// The punch line in the loop row, below the loop bar.
constexpr int kPunchCentre = 7;
constexpr int kDiamondRadius = 3;

/// How near a change's bar number another label may come, and the room its dot takes.
constexpr int kChangeLabelClearance = 24;
constexpr int kSignatureDotSpace = 8;

juce::String signatureText(int numerator, int denominator) {
    return juce::String(numerator) + "/" + juce::String(denominator);
}

bool isXVisible(const juce::Graphics& g, int componentWidth, int x) {
    auto visibleX = getVisibleXRange(g, componentWidth);
    return x >= visibleX.getStart() && x <= visibleX.getEnd();
}

}  // namespace

TimelineComponent::TimelineComponent() {
    // Load the project value at the default time signature.
    timelineLengthBeats_ =
        ProjectManager::getInstance().getCurrentProjectInfo().timelineLengthBars *
        TempoState{}.beatsPerBar();

    setMouseCursor(juce::MouseCursor::NormalCursor);
    setWantsKeyboardFocus(false);
    setSize(800, 40);

    // Arrangement sections are empty by default - can be added via addSectionBeats()
    arrangementLocked = true;

    signatureEditor_.setComponentID("timeSignatureEditor");
    signatureEditor_.setJustification(juce::Justification::centred);
    signatureEditor_.setSelectAllWhenFocused(true);
    signatureEditor_.setInputRestrictions(5, "0123456789/");
    signatureEditor_.onReturnKey = [this] { commitSignatureEditor(); };
    signatureEditor_.onEscapeKey = [this] { closeSignatureEditor(); };
    signatureEditor_.onFocusLost = [this] {
        if (editedChangeBar_ != 0 && !commitSignatureEditor())
            closeSignatureEditor();
    };
    addChildComponent(signatureEditor_);
}

TimelineComponent::~TimelineComponent() = default;

void TimelineComponent::setController(TimelineController* controller) {
    timelineListener_.reset(controller);

    if (controller) {
        // Sync initial state
        const auto& state = controller->getState();
        timelineLengthBeats_ = state.timelineLengthBeats;
        pixelsPerBeat = state.zoom.horizontalZoom;
        scrollX_ = state.zoom.scrollX;
        playheadPositionBeats = state.playhead.getCurrentPositionBeats();
        displayMode = state.display.timeDisplayMode;
        tempoBPM = state.tempo.bpm;
        timeSignatures_ = state.tempo.timeSignatures();
        snapEnabled = state.display.snapEnabled;
        arrangementLocked = state.display.arrangementLocked;
        gridQuantize = state.display.gridQuantize;
        markers_ = state.markers;

        // Sync loop region
        if (state.loop.isValid()) {
            loopInteraction_.setLoopRange(state.loop.startBeats, state.loop.endBeats,
                                          state.loop.enabled);
        }

        // Initialize loop interaction helper
        initLoopInteraction();

        punch_ = state.punch;

        // Sync time selection (only if visually active)
        if (state.selection.isVisuallyActive()) {
            timeSelectionStartBeats = state.selection.startBeats;
            timeSelectionEndBeats = state.selection.endBeats;
        } else {
            timeSelectionStartBeats = -1.0;
            timeSelectionEndBeats = -1.0;
        }

        repaint();
    }
}

// ===== TimelineStateListener Implementation =====

void TimelineComponent::timelineStateChanged(const TimelineState& state, ChangeFlags changes) {
    bool needsRepaint = false;

    // Zoom/scroll changes
    if (hasFlag(changes, ChangeFlags::Zoom) || hasFlag(changes, ChangeFlags::Scroll)) {
        pixelsPerBeat = state.zoom.horizontalZoom;
        scrollX_ = state.zoom.scrollX;
        needsRepaint = true;
    }

    // Loop changes
    if (hasFlag(changes, ChangeFlags::Loop)) {
        if (state.loop.isValid()) {
            loopInteraction_.setLoopRange(state.loop.startBeats, state.loop.endBeats,
                                          state.loop.enabled);
        } else {
            loopInteraction_.setLoopRange(-1.0, -1.0, false);
        }
        needsRepaint = true;
    }

    // Compared, since a new timeline length moves punch without the Punch flag.
    if (punch_ != state.punch) {
        punch_ = state.punch;
        needsRepaint = true;
    }

    // Selection changes
    if (hasFlag(changes, ChangeFlags::Selection)) {
        if (state.selection.isVisuallyActive()) {
            timeSelectionStartBeats = state.selection.startBeats;
            timeSelectionEndBeats = state.selection.endBeats;
        } else {
            timeSelectionStartBeats = -1.0;
            timeSelectionEndBeats = -1.0;
        }
        needsRepaint = true;
    }

    // General cache sync (timeline length, display mode, snap, arrangement lock, grid quantize)
    if (timelineLengthBeats_ != state.timelineLengthBeats) {
        timelineLengthBeats_ = state.timelineLengthBeats;
        needsRepaint = true;
    }
    if (displayMode != state.display.timeDisplayMode) {
        displayMode = state.display.timeDisplayMode;
        needsRepaint = true;
    }
    if (snapEnabled != state.display.snapEnabled) {
        snapEnabled = state.display.snapEnabled;
        needsRepaint = true;
    }
    if (arrangementLocked != state.display.arrangementLocked) {
        arrangementLocked = state.display.arrangementLocked;
        needsRepaint = true;
    }
    if (hasFlag(changes, ChangeFlags::Markers)) {
        markers_ = state.markers;
        needsRepaint = true;
    }
    if (gridQuantize.autoGrid != state.display.gridQuantize.autoGrid ||
        gridQuantize.numerator != state.display.gridQuantize.numerator ||
        gridQuantize.denominator != state.display.gridQuantize.denominator) {
        gridQuantize = state.display.gridQuantize;
        needsRepaint = true;
    }

    // The ruler draws no playhead (MainView's playhead component does), so a move repaints nothing.
    if (hasFlag(changes, ChangeFlags::Playhead))
        playheadPositionBeats = state.playhead.getCurrentPositionBeats();
    tempoBPM = state.tempo.bpm;
    if (hasFlag(changes, ChangeFlags::Tempo)) {
        auto signatures = state.tempo.timeSignatures();
        // Another project can have the same signatures.
        if (signatures != timeSignatures_ || hasFlag(changes, ChangeFlags::Project)) {
            ++changesRevision_;
            closeSignatureEditor();
            if (!isDraggingChange_)
                pressedChangeBar_ = 0;
        }
        if (isDraggingChange_ && state.tempo.movingChangeBar == 0) {
            pressedChangeBar_ = 0;
            isDraggingChange_ = false;
        }
        timeSignatures_ = std::move(signatures);
        needsRepaint = true;
    }

    if (needsRepaint) {
        placeSignatureEditor();
        repaint();
    }
}

void TimelineComponent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::TIMELINE_BACKGROUND));

    // Get layout configuration
    auto& layout = LayoutConfig::getInstance();
    int chordHeight = layout.chordRowHeight;
    int arrangementHeight = layout.arrangementBarHeight;
    int arrangementTop = chordHeight;  // Arrangement starts below chord row

    auto visibleX = getVisibleXRange(g, getWidth());
    const auto visibleLeft = static_cast<float>(visibleX.getStart());
    const auto visibleRight = static_cast<float>(visibleX.getEnd());

    // Draw border for the repainted slice only.
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    if (visibleX.getLength() > 0) {
        g.drawLine(visibleLeft, 0.0f, visibleRight, 0.0f, 1.0f);
        g.drawLine(visibleLeft, static_cast<float>(getHeight() - 1), visibleRight,
                   static_cast<float>(getHeight() - 1), 1.0f);
    }
    // The content edges: the timeline start and the end of the scrollable width.
    const int leftEdge = beatToX(0.0) - LayoutConfig::TIMELINE_LEFT_PADDING;
    if (isXVisible(g, getWidth(), leftEdge))
        g.drawLine(static_cast<float>(leftEdge), 0.0f, static_cast<float>(leftEdge),
                   static_cast<float>(getHeight()), 1.0f);
    const double rightEdge = mapping().contentRightX(getTimelineLengthBeats(), getWidth()) - 1.0;
    if (rightEdge < getWidth() && isXVisible(g, getWidth(), static_cast<int>(rightEdge))) {
        const auto fx = static_cast<float>(rightEdge);
        g.drawLine(fx, 0.0f, fx, static_cast<float>(getHeight()), 1.0f);
    }

    // Show visual feedback when actively zooming
    if (isZooming) {
        // Slightly brighten the background when zooming
        g.setColour(ActiveTheme::getColour(ActiveTheme::TIMELINE_BACKGROUND).brighter(0.1f));
        g.fillRect(g.getClipBounds());
    }

    drawMarkerGuides(g);

    // Draw arrangement sections
    drawArrangementSections(g);

    // Draw time markers (in time ruler section) - ON TOP of loop region
    drawTimeMarkers(g);
    drawTimeSignatureChanges(g);

    // Draw separator line between arrangement and time ruler only when the
    // optional arrangement strip has visible height.
    if (arrangementHeight > 0) {
        g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER).brighter(0.3f));
        g.drawLine(visibleLeft, static_cast<float>(arrangementTop + arrangementHeight),
                   visibleRight, static_cast<float>(arrangementTop + arrangementHeight), 1.0f);
    }

    // Row separators are drawn by drawTimeMarkers (bars/seconds/loop/playhead).

    // Draw the neutral time-range strip on top of the ticks so it reads as a
    // clean bar in the range row directly beneath the loop.
    drawTimeSelection(g);

    drawLoopMarkerFlags(g);
    drawPunchLine(g);

    // Note: Playhead is now drawn by MainView's unified playhead component
}

void TimelineComponent::resized() {
    // The loop row is measured from the bottom, so a new height moves it.
    initLoopInteraction();
    placeSignatureEditor();
}

void TimelineComponent::setTimelineLengthBeats(double lengthBeats) {
    timelineLengthBeats_ = lengthBeats;
    resized();
    repaint();
}

void TimelineComponent::setPlayheadPositionBeats(double positionBeats) {
    playheadPositionBeats = juce::jlimit(0.0, getTimelineLengthBeats(), positionBeats);
    // Don't repaint - timeline doesn't draw playhead anymore
}

void TimelineComponent::setZoom(double pixelsPerBeatIn) {
    pixelsPerBeat = pixelsPerBeatIn;
    repaint();
}

void TimelineComponent::setScrollX(double scrollX) {
    scrollX_ = scrollX;
    repaint();
}

void TimelineComponent::setViewportWidth(int width) {
    viewportWidth = width;
}

void TimelineComponent::setTimeDisplayMode(TimeDisplayMode mode) {
    displayMode = mode;
    repaint();
}

void TimelineComponent::setTempo(double bpm) {
    tempoBPM = clampBpm(bpm);
}

juce::String TimelineComponent::getTooltip() {
    const auto& layout = LayoutConfig::getInstance();
    const auto at = getMouseXYRelative();
    if (at.y <= layout.chordRowHeight + layout.arrangementBarHeight)
        return {};
    if (changeBarAt(at) != 0)
        return "Time signature change. Double-click to edit it. Drag to move it to another bar. "
               "Right-click to delete it.";

    const juce::String add = showsTimeSignatureChanges()
                                 ? "Right-click to add a marker or time signature, or set the "
                                   "punch range."
                                 : "Right-click to add a marker or set the punch range.";
    const auto rows = rulerRows();
    if (at.y >= rows.playheadTop)
        return "Click to move the playhead. Drag to select a time range on all tracks. " + add;
    if (punchPartAt(at) != PunchPart::None)
        return "Punch: drag a diamond to move it, or drag the line to move both ends.";
    if (at.y >= rows.loopTop && at.y < rows.loopBottom &&
        loopInteraction_.getCursor(at.x, at.y) != juce::MouseCursor::NormalCursor)
        return "Loop: drag an end to change its length, or drag the bar to move it.";
    return "Click to move the playhead. Drag up or down to zoom. Double-click to zoom to the "
           "loop. " +
           add;
}

void TimelineComponent::mouseDown(const juce::MouseEvent& event) {
    focusArrangement();

    const int changeBar = changeBarAt(event.getPosition());
    if (changeBar != 0) {
        if (event.mods.isPopupMenu()) {
            showTimeSignatureChangeMenu(changeBar, event.getScreenPosition());
        } else {
            isChangePress_ = true;
            pressedChangeBar_ = changeBar;
            changesAtPress_ = timeSignatureChanges();
            mouseDownX = event.x;
        }
        return;
    }

    // Right-click anywhere on the ruler: add a marker or move a punch edge to
    // the clicked position.
    if (event.mods.isPopupMenu()) {
        double beats = juce::jlimit(0.0, getTimelineLengthBeats(), pixelToBeats(event.x));
        if (snapEnabled)
            beats = snapBeatsToGrid(beats);

        // Don't offer Add Marker where one already sits (positions are unique).
        const bool markerHere = std::any_of(markers_.begin(), markers_.end(), [&](const auto& m) {
            return std::abs(m.positionBeats - beats) <= 1e-6;
        });

        // A signature starts with the clicked bar. Bar 1's is the project's own, set in the
        // transport bar.
        const int bar = timeSignatures_.barAt(pixelToBeats(event.x)) + 1;
        const auto changes = timeSignatureChanges();
        const bool canAddSignature = showsTimeSignatureChanges() && bar > 1 &&
                                     timeSignatures_.barStart(bar - 1) < getTimelineLengthBeats() &&
                                     changeOnBar(changes, bar) == nullptr;

        enum MenuId { IdAddMarker = 1, IdAddSignature, IdPunchIn, IdPunchOut };
        juce::PopupMenu menu;
        if (!markerHere)
            menu.addItem(IdAddMarker, "Add Marker");
        if (canAddSignature)
            menu.addItem(IdAddSignature, "Add Time Signature at Bar " + juce::String(bar));
        menu.addItem(IdPunchIn, "Set Punch In Here");
        menu.addItem(IdPunchOut, "Set Punch Out Here");
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
                               {event.getScreenX(), event.getScreenY(), 1, 1}),
                           [safeThis = juce::Component::SafePointer<TimelineComponent>(this), beats,
                            bar, revision = changesRevision_](int result) {
                               auto* tc = safeThis != nullptr ? safeThis->getController() : nullptr;
                               if (tc == nullptr)
                                   return;
                               // The other edge stays where it is when it is on the right side
                               // of the click, otherwise it sits a bar away. Setting a range
                               // with neither toggle on arms both, so the other one is put back.
                               const auto punch = tc->getState().punch;
                               const double barLength = tc->getState().tempo.barLengthAt(beats);
                               if (result == IdAddMarker) {
                                   tc->dispatch(AddMarkerBeatsEvent{beats});
                               } else if (result == IdAddSignature) {
                                   if (safeThis->changesRevision_ == revision)
                                       safeThis->editTimeSignatureAt(bar);
                               } else if (result == IdPunchIn) {
                                   const double end = punch.isValid() && punch.endBeats > beats
                                                          ? punch.endBeats
                                                          : beats + barLength;
                                   tc->dispatch(SetPunchRegionBeatsEvent{beats, end});
                                   tc->dispatch(SetPunchInEnabledEvent{true});
                                   tc->dispatch(SetPunchOutEnabledEvent{punch.punchOutEnabled});
                               } else if (result == IdPunchOut) {
                                   const double start = punch.isValid() && punch.startBeats < beats
                                                            ? punch.startBeats
                                                            : juce::jmax(0.0, beats - barLength);
                                   tc->dispatch(SetPunchRegionBeatsEvent{start, beats});
                                   tc->dispatch(SetPunchOutEnabledEvent{true});
                                   tc->dispatch(SetPunchInEnabledEvent{punch.punchInEnabled});
                               }
                           });
        return;
    }

    // Store initial mouse position for drag detection
    mouseDownX = event.x;
    mouseDownY = event.y;
    zoomStartValue = pixelsPerBeat;
    isZooming = false;
    zoomDragAxis = GestureAxis::Vertical;
    isPendingPlayheadClick = false;
    isDraggingTimeSelection = false;

    // Get layout configuration for zone calculations
    auto& layout = LayoutConfig::getInstance();
    int chordHeight = layout.chordRowHeight;
    int arrangementHeight = layout.arrangementBarHeight;
    int timeRulerHeight = layout.timeRulerHeight;
    (void)timeRulerHeight;
    int arrangementBottom = chordHeight + arrangementHeight;
    const auto rows = rulerRows();
    int timeRulerEnd = getHeight();

    // Zones follow the row layout: the playhead row (bottom) is the time
    // selection / scrub zone, the loop row drags the loop, everything above is
    // the zoom/playhead-click area.
    bool inSectionsArea = event.y >= chordHeight && event.y <= arrangementBottom;
    bool inTimeRulerArea = event.y > arrangementBottom && event.y < rows.playheadTop;
    // The strip beneath the loop marker area: dragging here selects a time range
    // across ALL tracks (all clips) via onRulerTimeSelectionChanged.
    bool inAllTracksSelectionStrip = event.y >= rows.playheadTop && event.y <= timeRulerEnd;

    draggedPunch_ = punchPartAt(event.getPosition());
    if (draggedPunch_ != PunchPart::None) {
        punchAtPress_ = punch_;
        return;
    }

    // Check for loop marker dragging — only within the loop row.
    if (event.y >= rows.loopTop && event.y < rows.loopBottom) {
        if (loopInteraction_.mouseDown(event.x, event.y))
            return;
    }

    // Zone 1a: the all-tracks selection strip - start a full-height time selection
    if (inAllTracksSelectionStrip) {
        // If an active selection exists and the click lands on an endpoint
        // handle, resize that edge instead of starting a fresh selection. A
        // resize is just a drag anchored at the opposite edge, so the existing
        // mouseDrag machinery handles the rest.
        bool grabEndEdge = false;
        if (hitTimeSelectionEdge(event.x, grabEndEdge)) {
            isDraggingTimeSelection = true;
            timeSelectionResizing_ = true;  // resize: don't move the playhead
            timeSelectionDragStartBeats =
                grabEndEdge ? timeSelectionStartBeats : timeSelectionEndBeats;
            return;
        }

        isDraggingTimeSelection = true;
        timeSelectionResizing_ = false;  // fresh selection: snap playhead to start
        double startBeats = pixelToBeats(event.x);
        startBeats = juce::jlimit(0.0, getTimelineLengthBeats(), startBeats);
        if (snapEnabled) {
            startBeats = snapBeatsToGrid(startBeats);
        }
        timeSelectionDragStartBeats = startBeats;
        timeSelectionStartBeats = startBeats;
        timeSelectionEndBeats = startBeats;
        repaint();
        return;
    }

    // Zone 1b: Upper ruler area - prepare for click (playhead) or drag (zoom)
    // Don't set playhead yet - wait for mouseUp to distinguish click from drag
    if (inTimeRulerArea) {
        isPendingPlayheadClick = true;
        return;
    }

    // Zone 2: Sections area handling (arrangement bar)
    if (!arrangementLocked && inSectionsArea) {
        int sectionIndex = findSectionAtPosition(event.x, event.y);

        if (sectionIndex >= 0) {
            selectedSectionIndex = sectionIndex;

            // Check if clicking on section edge for resizing
            bool isStartEdge = false;
            if (isOnSectionEdge(event.x, sectionIndex, isStartEdge)) {
                isDraggingEdge = true;
                isDraggingStart = isStartEdge;
                repaint();
                return;
            } else {
                isDraggingSection = true;
                repaint();
                return;
            }
        }
        // If no section found, fall through to allow zoom
    }

    // Zone 3: Empty area - prepare for zoom dragging
}

void TimelineComponent::mouseExit(const juce::MouseEvent&) {
    setHoveredChange(0);
}

void TimelineComponent::mouseMove(const juce::MouseEvent& event) {
    setHoveredChange(changeBarAt(event.getPosition()));
    if (hoveredChangeBar_ != 0) {
        setMouseCursor(juce::MouseCursor::DraggingHandCursor);
        return;
    }

    // Update cursor based on zone
    auto& layout = LayoutConfig::getInstance();
    int chordHeight = layout.chordRowHeight;
    int arrangementHeight = layout.arrangementBarHeight;
    int arrangementBottom = chordHeight + arrangementHeight;

    const auto rows = rulerRows();
    int loopStripTop = rows.loopTop;
    int tickAreaTop = rows.loopBottom;

    if (event.y >= chordHeight && event.y <= arrangementBottom) {
        // In arrangement area - check for section edges if not locked
        if (!arrangementLocked) {
            int sectionIndex = findSectionAtPosition(event.x, event.y);
            if (sectionIndex >= 0) {
                bool isStartEdge = false;
                if (isOnSectionEdge(event.x, sectionIndex, isStartEdge)) {
                    setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
                    return;
                }
            }
        }
        setMouseCursor(juce::MouseCursor::NormalCursor);
    } else {
        if (const auto part = punchPartAt(event.getPosition()); part != PunchPart::None) {
            setMouseCursor(part == PunchPart::Line ? juce::MouseCursor::DraggingHandCursor
                                                   : juce::MouseCursor::LeftRightResizeCursor);
            return;
        }

        // In time ruler area — check loop markers only within the loop strip
        if (event.y >= loopStripTop && event.y < tickAreaTop) {
            auto loopCursor = loopInteraction_.getCursor(event.x, event.y);
            if (loopCursor != juce::MouseCursor::NormalCursor) {
                setMouseCursor(loopCursor);
                return;
            }
        }

        // The bottom playhead row is the time-selection zone; everything above it
        // zooms. Use the SAME boundary as mouseDown (rows.playheadTop) so the
        // I-beam never appears over an area where a drag actually zooms.
        if (event.y >= rows.playheadTop) {
            bool overEndEdge = false;
            if (hitTimeSelectionEdge(event.x, overEndEdge))
                setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
            else
                setMouseCursor(juce::MouseCursor::IBeamCursor);
        } else {
            setMouseCursor(CursorManager::getInstance().getZoomCursor());
        }
    }
}

void TimelineComponent::mouseDrag(const juce::MouseEvent& event) {
    if (isChangePress_) {
        dragTimeSignatureChange(event);
        return;
    }

    if (draggedPunch_ != PunchPart::None) {
        dragPunch(event);
        return;
    }

    // Handle time selection dragging first
    if (isDraggingTimeSelection) {
        double currentBeats = pixelToBeats(event.x);
        currentBeats = juce::jlimit(0.0, getTimelineLengthBeats(), currentBeats);
        if (snapEnabled) {
            currentBeats = snapBeatsToGrid(currentBeats);
        }

        // Update selection based on drag direction
        if (currentBeats < timeSelectionDragStartBeats) {
            timeSelectionStartBeats = currentBeats;
            timeSelectionEndBeats = timeSelectionDragStartBeats;
        } else {
            timeSelectionStartBeats = timeSelectionDragStartBeats;
            timeSelectionEndBeats = currentBeats;
        }

        if (onRulerTimeSelectionChanged) {
            onRulerTimeSelectionChanged(timeSelectionStartBeats, timeSelectionEndBeats,
                                        !timeSelectionResizing_);
        }
        repaint();
        return;
    }

    // Handle loop marker dragging
    if (loopInteraction_.mouseDrag(event.x, event.y))
        return;

    // Handle section dragging
    if (!arrangementLocked && isDraggingSection && selectedSectionIndex >= 0) {
        // Move entire section
        auto& section = *sections[selectedSectionIndex];
        double sectionDurationBeats = section.getDurationBeats();
        double newStartBeats = juce::jmax(0.0, pixelToBeats(event.x));
        double newEndBeats =
            juce::jmin(getTimelineLengthBeats(), newStartBeats + sectionDurationBeats);

        section.setFromBeats(newStartBeats, newEndBeats, tempoBPM);

        if (onSectionChanged) {
            onSectionChanged(selectedSectionIndex, section);
        }
        repaint();
        return;
    }

    if (!arrangementLocked && isDraggingEdge && selectedSectionIndex >= 0) {
        // Resize section
        auto& section = *sections[selectedSectionIndex];
        double newBeats =
            juce::jmax(0.0, juce::jmin(getTimelineLengthBeats(), pixelToBeats(event.x)));
        constexpr double minDurationBeats = 1.0;

        if (isDraggingStart) {
            section.setFromBeats(juce::jmin(newBeats, section.endBeats - minDurationBeats),
                                 section.endBeats, tempoBPM);
        } else {
            section.setFromBeats(section.startBeats,
                                 juce::jmax(newBeats, section.startBeats + minDurationBeats),
                                 tempoBPM);
        }

        if (onSectionChanged) {
            onSectionChanged(selectedSectionIndex, section);
        }
        repaint();
        return;
    }

    const int deltaX = std::abs(event.x - mouseDownX);
    const int deltaY = std::abs(event.y - mouseDownY);

    if (juce::jmax(deltaX, deltaY) > DRAG_THRESHOLD) {
        auto dragAxis = isZooming
                            ? zoomDragAxis
                            : (deltaX > deltaY ? GestureAxis::Horizontal : GestureAxis::Vertical);
        auto dragDelta =
            dragAxis == GestureAxis::Horizontal ? event.x - mouseDownX : mouseDownY - event.y;
        auto gesture = GestureRouter::getInstance().resolveDrag(
            GestureContext::Arrangement, GestureArea::Ruler, dragAxis, event.mods,
            static_cast<float>(dragDelta), {mouseDownX, mouseDownY});

        if (!isZooming && gesture.type != GestureActionType::ZoomHorizontal) {
            const auto alternateAxis = dragAxis == GestureAxis::Horizontal
                                           ? GestureAxis::Vertical
                                           : GestureAxis::Horizontal;
            const int alternateDelta = alternateAxis == GestureAxis::Horizontal
                                           ? event.x - mouseDownX
                                           : mouseDownY - event.y;
            const auto alternateGesture = GestureRouter::getInstance().resolveDrag(
                GestureContext::Arrangement, GestureArea::Ruler, alternateAxis, event.mods,
                static_cast<float>(alternateDelta), {mouseDownX, mouseDownY});
            if (alternateGesture.type == GestureActionType::ZoomHorizontal) {
                dragAxis = alternateAxis;
                dragDelta = alternateDelta;
                gesture = alternateGesture;
            }
        }

        if (gesture.type != GestureActionType::ZoomHorizontal)
            return;

        // Vertical drag detected - this is a zoom operation
        if (!isZooming) {
            isZooming = true;
            zoomDragAxis = dragAxis;
            isPendingPlayheadClick = false;  // Cancel any pending playhead click
            // Capture the beat position under the mouse at zoom start (using initial zoom level)
            zoomAnchorBeats = pixelToBeats(mouseDownX);
            zoomAnchorBeats = juce::jlimit(0.0, getTimelineLengthBeats(), zoomAnchorBeats);
            // Capture the screen X position where the mouse is (relative to this component)
            zoomAnchorScreenX = mouseDownX;
            repaint();
        }

        double newZoom = zoomStartValue * std::pow(2.0, gesture.magnitude);

        // Calculate minimum zoom based on timeline length and viewport width
        // Allow zooming out to 1/4 of the fit-to-viewport level
        auto& config = magda::Config::getInstance();
        const double minZoomLevel = config.getMinZoomLevel();
        const double maxZoomLevel = config.getMaxZoomLevel();
        double minZoom = minZoomLevel;
        if (timelineLengthBeats_ > 0 && viewportWidth > 0) {
            double availableWidth = viewportWidth - 50.0;
            minZoom = (availableWidth / timelineLengthBeats_) * 0.25;
            minZoom = juce::jmax(minZoom, minZoomLevel);
        }

        // Apply limits
        if (std::isnan(newZoom) || newZoom < minZoom) {
            newZoom = minZoom;
        } else if (newZoom > maxZoomLevel) {
            newZoom = maxZoomLevel;
        }

        // Call the callback with zoom value, anchor beat, and screen position
        if (onZoomChanged) {
            onZoomChanged(newZoom, zoomAnchorBeats, zoomAnchorScreenX);
        }
    }
}

void TimelineComponent::mouseDoubleClick(const juce::MouseEvent& event) {
    if (const int bar = changeBarAt(event.getPosition()); bar != 0) {
        editTimeSignatureAt(bar);
        return;
    }

    auto& layout = LayoutConfig::getInstance();
    int rulerTop = layout.chordRowHeight + layout.arrangementBarHeight;

    // Check if double-click is in the ruler area (below chord and arrangement)
    if (event.y >= rulerTop) {
        // Double-click in ruler area - zoom to fit loop if enabled
        if (loopInteraction_.isEnabled() && loopInteraction_.getStartPosition() >= 0 &&
            loopInteraction_.getEndPosition() > loopInteraction_.getStartPosition()) {
            if (onZoomToFitBeatsRequested) {
                onZoomToFitBeatsRequested(loopInteraction_.getStartPosition(),
                                          loopInteraction_.getEndPosition());
            }
            return;
        }
    }

    // Handle section editing in arrangement bar
    if (!arrangementLocked) {
        int sectionIndex = findSectionAtPosition(event.x, event.y);
        if (sectionIndex >= 0) {
            // Edit section name (simplified - in real app would show text editor)
            auto& section = *sections[sectionIndex];
            juce::String newName = "Section " + juce::String(sectionIndex + 1);
            section.name = std::move(newName);

            if (onSectionChanged) {
                onSectionChanged(sectionIndex, section);
            }
            repaint();
        }
    }
}

void TimelineComponent::mouseUp(const juce::MouseEvent& event) {
    if (std::exchange(isChangePress_, false)) {
        dropTimeSignatureChange();
        return;
    }

    if (std::exchange(draggedPunch_, PunchPart::None) != PunchPart::None)
        return;

    // Finalize time selection if we were dragging
    if (isDraggingTimeSelection) {
        // If selection is too small (just a click), move playhead instead
        if (std::abs(timeSelectionEndBeats - timeSelectionStartBeats) < 0.01) {
            // Clear the selection
            timeSelectionStartBeats = -1.0;
            timeSelectionEndBeats = -1.0;
            if (onRulerTimeSelectionChanged) {
                onRulerTimeSelectionChanged(-1.0, -1.0, false);
            }
            // Move playhead to click position
            double clickBeats = pixelToBeats(event.x);
            clickBeats = juce::jlimit(0.0, getTimelineLengthBeats(), clickBeats);
            if (snapEnabled && !event.mods.isAltDown()) {
                clickBeats = snapBeatsToGrid(clickBeats);
            }
            setPlayheadPositionBeats(clickBeats);
            if (onPlayheadPositionBeatsChanged)
                onPlayheadPositionBeatsChanged(clickBeats, event.mods.isAltDown());
        }
        isDraggingTimeSelection = false;
        repaint();
        return;
    }

    // Reset all dragging states
    isDraggingSection = false;
    isDraggingEdge = false;
    isDraggingStart = false;
    loopInteraction_.mouseUp(event.x, event.y);

    // End zoom operation
    if (isZooming && onZoomEnd) {
        onZoomEnd();
    }

    // Handle pending playhead click - if we didn't zoom, set the playhead
    // Skip if this is a double-click (getNumberOfClicks() > 1) to allow zoom-to-fit
    if (isPendingPlayheadClick && !isZooming && event.getNumberOfClicks() == 1) {
        // Check if we haven't moved much (it's a click, not a drag)
        int deltaX = std::abs(event.x - mouseDownX);
        int deltaY = std::abs(event.y - mouseDownY);

        if (deltaX <= DRAG_THRESHOLD && deltaY <= DRAG_THRESHOLD) {
            // It was a click - set playhead position
            double clickBeats = pixelToBeats(mouseDownX);
            clickBeats = juce::jlimit(0.0, getTimelineLengthBeats(), clickBeats);
            if (snapEnabled && !event.mods.isAltDown()) {
                clickBeats = snapBeatsToGrid(clickBeats);
            }
            setPlayheadPositionBeats(clickBeats);

            if (onPlayheadPositionBeatsChanged)
                onPlayheadPositionBeatsChanged(clickBeats, event.mods.isAltDown());
        }
    }

    isPendingPlayheadClick = false;
    isZooming = false;
    zoomDragAxis = GestureAxis::Vertical;

    repaint();
}

void TimelineComponent::mouseWheelMove(const juce::MouseEvent& event,
                                       const juce::MouseWheelDetails& wheel) {
    // The ruler's own bindings, apart from the track content's (#3706). The ruler is
    // viewport-wide, so its position is the zoom anchor.
    const auto gesture = GestureRouter::getInstance().resolve(
        GestureContext::Arrangement, GestureArea::Ruler, wheel, event.mods, event.getPosition());

    if (!gesture.isNone() && onArrangementGesture) {
        onArrangementGesture(gesture);
    }
}

void TimelineComponent::addSectionBeats(const juce::String& name, double startBeats,
                                        double endBeats, juce::Colour colour) {
    auto section = std::make_unique<ArrangementSection>(0.0, 0.0, name, colour);
    section->setFromBeats(startBeats, endBeats, tempoBPM);
    sections.push_back(std::move(section));
    repaint();
}

void TimelineComponent::removeSection(int index) {
    if (index >= 0 && index < static_cast<int>(sections.size())) {
        sections.erase(sections.begin() + index);
        if (selectedSectionIndex == index) {
            selectedSectionIndex = -1;
        } else if (selectedSectionIndex > index) {
            selectedSectionIndex--;
        }
        repaint();
    }
}

void TimelineComponent::clearSections() {
    sections.clear();
    selectedSectionIndex = -1;
    repaint();
}

HorizontalMapping TimelineComponent::mapping() const {
    return {pixelsPerBeat, scrollX_, LayoutConfig::TIMELINE_LEFT_PADDING};
}

int TimelineComponent::beatToX(double beats) const {
    return mapping().beatToPixel(beats, getWidth());
}

double TimelineComponent::pixelToBeats(int pixel) const {
    return mapping().xToBeat(pixel);
}

bool TimelineComponent::isTickInView(int x) const {
    // A tick just outside still shows half its centred label.
    return x >= -kLabelHalfWidth && x < getWidth() + kLabelHalfWidth;
}

double TimelineComponent::secondsToBeats(double timeInSeconds) const {
    return timeInSeconds * tempoBPM / 60.0;
}

double TimelineComponent::beatsToSeconds(double beats) const {
    if (tempoBPM > 0)
        return beats * 60.0 / tempoBPM;
    return 0.0;
}

double TimelineComponent::getTimelineLengthBeats() const {
    return timelineLengthBeats_;
}

double TimelineComponent::snapBeatsToGrid(double beats) const {
    if (!snapEnabled)
        return beats;

    // Only a seconds grid goes through seconds, so a beat snapped to any other is exact.
    double intervalBeats = 0.0;
    if (displayMode == TimeDisplayMode::Seconds && gridQuantize.autoGrid)
        intervalBeats = secondsToBeats(getSnapInterval());
    if (intervalBeats <= 0.0)
        return GridConstants::nearestGridLine(timeSignatures_, gridQuantize, pixelsPerBeat,
                                              LayoutConfig::getInstance().minGridPixelSpacing,
                                              beats);

    return std::round(beats / intervalBeats) * intervalBeats;
}

int TimelineComponent::secondsDurationToPixels(double durationSeconds) const {
    double beats = secondsToBeats(durationSeconds);
    return static_cast<int>(std::round(beats * pixelsPerBeat));
}

void TimelineComponent::drawMarkerGuides(juce::Graphics& g) {
    if (markers_.empty() || !markerLaneVisible_)
        return;

    const int rulerTop = LayoutConfig::getInstance().chordRowHeight +
                         LayoutConfig::getInstance().arrangementBarHeight;
    const int rulerBottom = getHeight();

    auto visibleX = getVisibleXRange(g, getWidth());
    // Span the bars ruler from the label row down to the ticks.
    const auto top = static_cast<float>(rulerTop);
    const auto bottom = static_cast<float>(rulerBottom);
    const int selectedMarkerId =
        timelineListener_.get() ? timelineListener_.get()->getState().selectedMarkerId : 0;

    for (const auto& marker : markers_) {
        const int x = beatToX(marker.positionBeats);
        if (x < visibleX.getStart() - 2 || x > visibleX.getEnd() + 2)
            continue;

        const bool selected = marker.id == selectedMarkerId;
        g.setColour(marker.colour.withAlpha(selected ? 0.55f : 0.4f));

        // Dashed so it reads as a guide instead of slashing a solid line
        // through the bar-number labels it passes behind.
        const float thickness = selected ? 1.4f : 1.0f;
        constexpr float dash = 2.0f;
        constexpr float gap = 3.0f;
        for (float y = top; y < bottom; y += dash + gap) {
            g.drawLine(static_cast<float>(x), y, static_cast<float>(x),
                       juce::jmin(bottom, y + dash), thickness);
        }
    }
}

void TimelineComponent::drawBarNumberLabel(juce::Graphics& g, const juce::String& text, int x,
                                           int labelY, int labelHeight, bool strong) {
    auto font = FontManager::getInstance().getUIFont(barLabelFontSize());
    if (strong)
        font = font.boldened();
    g.setFont(font);

    // If a marker guide passes near this number, lay an opaque background chip
    // (a bit wider than the text) behind it so the dashed line breaks cleanly
    // around the digits instead of slashing through them.
    if (markerLaneVisible_) {
        juce::GlyphArrangement ga;
        ga.addLineOfText(font, text, 0.0f, 0.0f);
        constexpr float hPad = 11.0f;  // padding each side of the digits
        constexpr float vPad = 5.0f;
        const float boxW = ga.getBoundingBox(0, -1, true).getWidth() + hPad * 2.0f;
        const float boxH = font.getHeight() + vPad * 2.0f;
        for (const auto& marker : markers_) {
            const int mx = beatToX(marker.positionBeats);
            if (std::abs(mx - x) <= boxW / 2.0f + 1.0f) {
                auto bg = ActiveTheme::getColour(ActiveTheme::TIMELINE_BACKGROUND);
                g.setColour(isZooming ? bg.brighter(0.1f) : bg);
                g.fillRoundedRectangle(static_cast<float>(x) - boxW / 2.0f,
                                       static_cast<float>(labelY) - vPad, boxW, boxH, 3.0f);
                break;
            }
        }
    }

    g.setColour(
        ActiveTheme::getColour(strong ? ActiveTheme::TEXT_PRIMARY : ActiveTheme::TEXT_SECONDARY));
    g.drawText(text, x - 35, labelY, 70, labelHeight, juce::Justification::centredTop);
}

bool TimelineComponent::secondsRowShown() const {
    return secondsRulerVisible_ && displayMode == TimeDisplayMode::BarsBeats;
}

float TimelineComponent::barLabelFontSize() const {
    return secondsRowShown() ? 12.0f : 14.0f;
}

TimelineComponent::RulerRows TimelineComponent::rulerRows() const {
    auto& layout = LayoutConfig::getInstance();
    RulerRows r;
    r.hasSeconds = secondsRowShown();
    const int secH = r.hasSeconds ? layout.secondsRowHeight : 0;

    // Rows stack from the bottom: playhead and loop have fixed heights; the
    // seconds row sits above the loop; the bars row takes whatever is left (so
    // it grows to fill the seconds space when seconds is hidden).
    r.playheadBottom = getHeight();
    r.playheadTop = r.playheadBottom - layout.playheadRowHeight;
    r.loopBottom = r.playheadTop;
    r.loopTop = r.loopBottom - LayoutConfig::arrangementLoopRowHeight;
    r.secondsBottom = r.loopTop;
    r.secondsTop = r.secondsBottom - secH;
    r.barsBottom = r.secondsTop;
    r.barsTop = layout.chordRowHeight + layout.arrangementBarHeight;
    return r;
}

void TimelineComponent::drawSecondsBandLabel(juce::Graphics& g, int x, const juce::String& text,
                                             bool isFirstBar) {
    const auto rows = rulerRows();

    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    g.setFont(FontManager::getInstance().getUIFont(9.0f));

    // Bar 1 is pinned at the left padding (you can't scroll past it), so its
    // wide "0:00" would clip when centred; left-align it nudged to the edge.
    // Every other bar can be scrolled into view, so it stays centred.
    const int h = rows.secondsBottom - rows.secondsTop;
    if (isFirstBar) {
        g.drawText(text, x - LayoutConfig::TIMELINE_LEFT_PADDING + 2, rows.secondsTop, 70, h,
                   juce::Justification::centredLeft);
    } else {
        g.drawText(text, x - 35, rows.secondsTop, 70, h, juce::Justification::centred);
    }
}

void TimelineComponent::drawTimeMarkers(juce::Graphics& g) {
    // Get layout configuration
    auto& layout = LayoutConfig::getInstance();

    const bool showSecondsRow = secondsRowShown();
    const auto rows = rulerRows();

    // Labels sit in the bars row; ticks stay in the playhead row so the loop and selection
    // strips above run unbroken.
    int rulerBottom = rows.playheadBottom;
    int labelFontSize = layout.rulerLabelFontSize;
    const int barFontH =
        static_cast<int>(FontManager::getInstance().getUIFont(barLabelFontSize()).getHeight());
    int labelY = barLabelY();
    int labelHeight = juce::jmax(barFontH, rows.barsBottom - labelY);
    int tickBottom = rulerBottom;
    int majorTickHeight = rows.playheadBottom - rows.playheadTop;
    const int mediumTickHeight = juce::jmin(majorTickHeight, 6);
    int minorTickHeight = juce::jmin(majorTickHeight, 4);

    // Loop edges are marked only by the triangular flags in the loop strip; the
    // ruler ticks are never recoloured at loop boundaries.

    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    g.setFont(FontManager::getInstance().getUIFont(static_cast<float>(labelFontSize)));

    const int minPixelSpacing = layout.minGridPixelSpacing;

    if (displayMode == TimeDisplayMode::Seconds) {
        // ===== SECONDS MODE =====
        // Extended intervals for deep zoom (down to 100 microseconds)
        const double intervals[] = {
            0.0001, 0.0002, 0.0005,       // Sub-millisecond (100μs, 200μs, 500μs)
            0.001,  0.002,  0.005,        // Milliseconds (1ms, 2ms, 5ms)
            0.01,   0.02,   0.05,         // Centiseconds (10ms, 20ms, 50ms)
            0.1,    0.2,    0.25,   0.5,  // Deciseconds
            1.0,    2.0,    5.0,    10.0, 15.0, 30.0, 60.0};  // Seconds and minutes

        double markerInterval = 1.0;
        for (double interval : intervals) {
            if (secondsDurationToPixels(interval) >= minPixelSpacing) {
                markerInterval = interval;
                break;
            }
        }

        // Compute visible time range from clip bounds to avoid iterating the entire timeline
        auto clipBounds = g.getClipBounds();
        const double timelineLength = beatsToSeconds(timelineLengthBeats_);
        double visibleStartTime = juce::jmax(0.0, beatsToSeconds(pixelToBeats(clipBounds.getX())));
        double visibleEndTime =
            juce::jmin(timelineLength, beatsToSeconds(pixelToBeats(clipBounds.getRight())));
        double endTime = juce::jmin(timelineLength, visibleEndTime + markerInterval);

        // Majors every 1s, 0.1s, 10ms or 1ms, counted in steps: fmod on decimals misses them.
        const double majorStep = markerInterval >= 1.0     ? markerInterval
                                 : markerInterval >= 0.1   ? 1.0
                                 : markerInterval >= 0.01  ? 0.1
                                 : markerInterval >= 0.001 ? 0.01
                                                           : 0.001;
        const auto majorEvery = std::max<long long>(1, std::llround(majorStep / markerInterval));
        const int decimals =
            majorStep >= 1.0 ? 0 : static_cast<int>(std::lround(-std::log10(majorStep)));

        // Draw ticks and labels
        for (auto step = static_cast<long long>(std::floor(visibleStartTime / markerInterval));;
             ++step) {
            const double time = step * markerInterval;
            if (time > endTime)
                break;
            int x = beatToX(secondsToBeats(time));
            if (isTickInView(x)) {
                const bool isMajor = step % majorEvery == 0;
                int tickHeight = isMajor ? majorTickHeight : minorTickHeight;

                g.setColour(ActiveTheme::getColour(isMajor ? ActiveTheme::TEXT_SECONDARY
                                                           : ActiveTheme::TEXT_DIM));
                g.drawLine(static_cast<float>(x), static_cast<float>(tickBottom - tickHeight),
                           static_cast<float>(x), static_cast<float>(tickBottom), 1.0f);

                if (isMajor) {
                    juce::String timeStr;
                    if (decimals == 0) {
                        const auto whole = static_cast<int>(std::llround(time));
                        timeStr = whole >= 60
                                      ? juce::String::formatted("%d:%02d", whole / 60, whole % 60)
                                      : juce::String(whole) + "s";
                    } else if (time >= 60.0) {
                        const int minutes = static_cast<int>(time / 60.0);
                        const juce::String ss(time - minutes * 60.0, decimals);
                        timeStr = juce::String(minutes) + ":" + ss.paddedLeft('0', decimals + 3);
                    } else if (time >= 1.0) {
                        timeStr = juce::String(time, decimals) + "s";
                    } else {
                        timeStr = juce::String(static_cast<int>(std::lround(time * 1000.0))) + "ms";
                    }

                    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                    g.drawText(timeStr, x - 35, labelY, 70, labelHeight,
                               juce::Justification::centredTop);
                }
            }
        }
    } else {
        // ===== BARS/BEATS MODE =====
        // Everything in beats — zoom is pixels per beat (ppb)
        const auto clipBounds = g.getClipBounds().expanded(kLabelHalfWidth, 0);
        const double clipStartBeat = juce::jmax(0.0, pixelToBeats(clipBounds.getX()));
        const double clipEndBeat = pixelToBeats(clipBounds.getRight());
        for (const auto& section : timeSignatures_.sections()) {
            // Compute visible beat range from clip bounds — native beats, no seconds
            const double visStartBeat = juce::jmax(section.startBeat, clipStartBeat);
            const double visEndBeat = juce::jmin(timelineLengthBeats_, clipEndBeat);
            if (visStartBeat >= section.endBeat || visEndBeat < section.startBeat)
                continue;
            // The next section draws the bar it starts on.
            const auto inSection = [&section](double beat) {
                return beat > section.startBeat - 1.0e-6 && beat < section.endBeat - 1.0e-6;
            };

            const double barLengthBeats = section.barLength();
            const double sigBeat = section.beatLength();
            double markerIntervalBeats = GridConstants::computeGridInterval(
                gridQuantize, pixelsPerBeat, section, minPixelSpacing);

            // Check if grid interval aligns with bar and beat boundaries
            bool alignsWithBars =
                GridConstants::gridAlignsWithBars(markerIntervalBeats, barLengthBeats);
            bool alignsWithBeats = GridConstants::gridAlignsWithBeats(markerIntervalBeats, sigBeat);
            bool gridAligned = alignsWithBars && alignsWithBeats;

            // Pixel spacings directly from zoom (no seconds conversion)
            double beatPixelSpacing = pixelsPerBeat * sigBeat;
            double pixelsPerBar = pixelsPerBeat * barLengthBeats;
            double pixelsPerSubdiv = pixelsPerBeat * markerIntervalBeats;

            // Determine bar label interval: show a label at every grid line that
            // falls on a bar boundary.  When the grid interval spans multiple bars
            // (e.g. 2 bars, 4 bars) we use that as the label interval so every
            // visible grid line gets a label.
            int gridBarMultiple = 1;
            if (markerIntervalBeats >= barLengthBeats)
                gridBarMultiple =
                    static_cast<int>(std::round(markerIntervalBeats / barLengthBeats));

            int barLabelInterval = gridBarMultiple;
            // If individual bars are very narrow and the grid is at single-bar
            // resolution, thin out labels to avoid overlap
            if (gridBarMultiple <= 1) {
                if (pixelsPerBar < 20)
                    barLabelInterval = 8;
                else if (pixelsPerBar < 30)
                    barLabelInterval = 4;
                else if (pixelsPerBar < 40)
                    barLabelInterval = 2;
            }

            // Format a bar's absolute beat position as m:ss for the optional seconds
            // sub-label. Precision adapts to the spacing between labelled bars so
            // adjacent labels never read identical at high zoom.
            const double secLabelStep =
                barLabelInterval * barLengthBeats * 60.0 / juce::jmax(1.0, tempoBPM);
            const int secDecimals = secLabelStep >= 10.0 ? 0 : (secLabelStep >= 1.0 ? 1 : 2);
            auto secondsLabelFor = [this, showSecondsRow,
                                    secDecimals](double beatValue) -> juce::String {
                if (!showSecondsRow)
                    return {};
                const double t = beatValue * 60.0 / juce::jmax(1.0, tempoBPM);
                if (secDecimals == 0) {
                    const int total = static_cast<int>(std::llround(t));
                    return juce::String::formatted("%d:%02d", total / 60, total % 60);
                }
                const int mins = static_cast<int>(t / 60.0);
                const double secs = t - mins * 60.0;
                juce::String ss = juce::String(secs, secDecimals);
                if (secs < 10.0)
                    ss = "0" + ss;
                return juce::String(mins) + ":" + ss;
            };

            // A change's own bar always has its number, whatever the zoom thins out, and other
            // labels keep clear of it.
            const auto isLabelled = [this, &section, barLabelInterval](int bar, int x) {
                return (bar - 1) % barLabelInterval == 0 &&
                       (section.firstBar == 0 || bar - 1 != section.firstBar) &&
                       !isCrowdedByChange(x);
            };
            if (const int x = beatToX(section.startBeat); section.firstBar > 0 && isTickInView(x)) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                g.drawLine(static_cast<float>(x), static_cast<float>(tickBottom - majorTickHeight),
                           static_cast<float>(x), static_cast<float>(tickBottom), 1.0f);
                if (showsChangeNumber(section)) {
                    drawBarNumberLabel(g, juce::String(section.firstBar + 1), x, labelY,
                                       labelHeight, section.firstBar % (barLabelInterval * 4) == 0);
                    if (showSecondsRow)
                        drawSecondsBandLabel(g, x, secondsLabelFor(section.startBeat), false);
                }
            }

            const double origin = section.gridOrigin(markerIntervalBeats);
            const double startBeat =
                origin +
                std::floor((visStartBeat - origin) / markerIntervalBeats) * markerIntervalBeats;
            const double endBeat =
                juce::jmin(timelineLengthBeats_, visEndBeat + markerIntervalBeats);

            // Between multi-bar grid lines, dim quarter ticks so a position reads between labels.
            if (markerIntervalBeats >= barLengthBeats) {
                const double quarter = markerIntervalBeats / 4.0;
                if (quarter * pixelsPerBeat >= 10.0) {
                    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM).withAlpha(0.6f));
                    for (double beat = startBeat; beat <= endBeat; beat += quarter) {
                        const int x = beatToX(beat);
                        if (inSection(beat) && isTickInView(x))
                            g.drawLine(static_cast<float>(x),
                                       static_cast<float>(tickBottom - minorTickHeight),
                                       static_cast<float>(x), static_cast<float>(tickBottom), 1.0f);
                    }
                }
            }

            // Pass 1: Draw grid ticks — iterate in beats
            for (double beat = startBeat; beat <= endBeat; beat += markerIntervalBeats) {
                int x = beatToX(beat);
                if (!inSection(beat) || !isTickInView(x))
                    continue;

                if (gridAligned) {
                    // Grid aligns — classify and draw with hierarchy
                    double totalBeats = beat - section.startBeat;
                    double beatInBarFractional = std::fmod(totalBeats, barLengthBeats);

                    const double eps = GridConstants::toleranceFor(markerIntervalBeats);
                    auto [isBarStart, isBeatStart] = GridConstants::classifyBeatPosition(
                        beatInBarFractional, barLengthBeats, sigBeat, eps);

                    int bar = section.firstBar + static_cast<int>(totalBeats / barLengthBeats) + 1;
                    int beatInBar = static_cast<int>(beatInBarFractional / sigBeat) + 1;
                    if (beatInBarFractional > (barLengthBeats - eps)) {
                        bar += 1;
                        beatInBar = 1;
                    }

                    bool isMajor = isBarStart;
                    bool isMedium = !isBarStart && isBeatStart;
                    int tickHeight =
                        isMajor ? majorTickHeight : (isMedium ? mediumTickHeight : minorTickHeight);

                    if (isMajor) {
                        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                    } else if (isMedium) {
                        g.setColour(
                            ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY).withAlpha(0.7f));
                    } else {
                        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
                    }
                    g.drawLine(static_cast<float>(x), static_cast<float>(tickBottom - tickHeight),
                               static_cast<float>(x), static_cast<float>(tickBottom), 1.0f);

                    // Labels: bar.beat.16th — fixed 16th-note resolution
                    // Only bars, beats, and 16th notes get labels. Finer ticks = no label.
                    constexpr double k16th = 0.25;
                    double subdivInBeat = std::fmod(beatInBarFractional, sigBeat);

                    // Check if this tick falls on a 16th-note boundary
                    double pos16th = subdivInBeat / k16th;
                    int sixteenth = static_cast<int>(std::round(pos16th));
                    bool isOn16th = std::abs(pos16th - sixteenth) < eps / k16th && sixteenth > 0;

                    if (isBarStart && isLabelled(bar, x)) {
                        drawBarNumberLabel(g, juce::String(bar), x, labelY, labelHeight,
                                           (bar - 1) % (barLabelInterval * 4) == 0);
                        if (showSecondsRow)
                            drawSecondsBandLabel(g, x, secondsLabelFor(beat), bar == 1);
                    } else if (isBeatStart && !isBarStart && beatPixelSpacing >= 50) {
                        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                        g.setFont(FontManager::getInstance().getUIFont(10.0f));
                        g.drawText(juce::String(bar) + "." + juce::String(beatInBar), x - 25,
                                   labelY, 50, labelHeight, juce::Justification::centredTop);
                    } else if (isOn16th && pixelsPerSubdiv >= 30) {
                        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
                        g.setFont(FontManager::getInstance().getUIFont(8.0f));
                        g.drawText(juce::String(bar) + "." + juce::String(beatInBar) + "." +
                                       juce::String(sixteenth + 1),
                                   x - 30, labelY + 2, 60, labelHeight,
                                   juce::Justification::centredTop);
                    }
                    // Finer ticks (32nd, 64th, etc.) get tick marks but no labels
                } else {
                    // Grid doesn't align with bars/beats — draw minor ticks only
                    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
                    g.drawLine(static_cast<float>(x),
                               static_cast<float>(tickBottom - minorTickHeight),
                               static_cast<float>(x), static_cast<float>(tickBottom), 1.0f);
                }
            }

            // Pass 2: For non-aligned grids, draw bar/beat reference ticks and labels on top
            if (!gridAligned) {
                const double refStartBeat =
                    section.startBeat +
                    std::floor((visStartBeat - section.startBeat) / sigBeat) * sigBeat;
                double refEndBeat = std::ceil(visEndBeat);
                for (double beat = refStartBeat; beat <= refEndBeat && inSection(beat);
                     beat += sigBeat) {
                    int x = beatToX(beat);
                    if (!isTickInView(x))
                        continue;

                    const double totalBeats = beat - section.startBeat;
                    double barRemainder = std::fmod(totalBeats, barLengthBeats);
                    bool isBarStart = barRemainder < 0.001 || barRemainder > barLengthBeats - 0.001;
                    int bar = section.firstBar +
                              static_cast<int>((totalBeats + 0.001) / barLengthBeats) + 1;
                    int beatInBar = static_cast<int>(std::round(barRemainder / sigBeat)) + 1;

                    if (isBarStart) {
                        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                        g.drawLine(static_cast<float>(x),
                                   static_cast<float>(tickBottom - majorTickHeight),
                                   static_cast<float>(x), static_cast<float>(tickBottom), 1.0f);
                    } else {
                        g.setColour(
                            ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY).withAlpha(0.7f));
                        int mediumTickH = mediumTickHeight;
                        g.drawLine(static_cast<float>(x),
                                   static_cast<float>(tickBottom - mediumTickH),
                                   static_cast<float>(x), static_cast<float>(tickBottom), 1.0f);
                    }
                    // Labels
                    if (isBarStart) {
                        if (isLabelled(bar, x)) {
                            drawBarNumberLabel(g, juce::String(bar), x, labelY, labelHeight,
                                               (bar - 1) % (barLabelInterval * 4) == 0);
                            if (showSecondsRow)
                                drawSecondsBandLabel(g, x, secondsLabelFor(beat), bar == 1);
                        }
                    } else {
                        if (beatPixelSpacing >= 50) {
                            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                            g.setFont(FontManager::getInstance().getUIFont(10.0f));
                            g.drawText(juce::String(bar) + "." + juce::String(beatInBar), x - 25,
                                       labelY, 50, labelHeight, juce::Justification::centredTop);
                        }
                    }
                }
            }
        }
    }
}

// ===== Time signature changes =====

TimeSignatureChanges TimelineComponent::timeSignatureChanges() const {
    TimeSignatureChanges changes;
    for (const auto& section : timeSignatures_.sections())
        if (section.firstBar > 0)
            changes.push_back({section.firstBar + 1, section.numerator, section.denominator});
    return changes;
}

int TimelineComponent::barLabelY() const {
    const auto rows = rulerRows();
    const int height =
        static_cast<int>(FontManager::getInstance().getUIFont(barLabelFontSize()).getHeight());
    return rows.barsTop + juce::jmax(0, (rows.barsBottom - rows.barsTop - height) / 2);
}

bool TimelineComponent::showsChangeNumber(const TimeSignatureSection& section) const {
    const auto& previous = timeSignatures_.atBar(section.firstBar - 1);
    return previous.firstBar == 0 ||
           beatToX(section.startBeat) - beatToX(previous.startBeat) >= kChangeLabelClearance;
}

bool TimelineComponent::isCrowdedByChange(int x) const {
    return std::ranges::any_of(timeSignatures_.sections(), [this, x](const auto& section) {
        return section.firstBar > 0 &&
               std::abs(beatToX(section.startBeat) - x) < kChangeLabelClearance;
    });
}

juce::Rectangle<int> TimelineComponent::signatureTagBounds(
    const TimeSignatureSection& section) const {
    const auto font = FontManager::getInstance().getUIFont(barLabelFontSize());
    const auto widthOf = [](const juce::Font& f, const juce::String& text) {
        return juce::GlyphArrangement::getStringWidthInt(f, text);
    };
    const int numberWidth = widthOf(font.boldened(), juce::String(section.firstBar + 1));
    const int width = widthOf(font, signatureText(section.numerator, section.denominator)) + 6;
    return {beatToX(section.startBeat) + (numberWidth + 1) / 2 + 2, barLabelY() - 1, width,
            static_cast<int>(font.getHeight()) + 2};
}

int TimelineComponent::changeBarAt(juce::Point<int> position) const {
    const auto rows = rulerRows();
    if (!showsTimeSignatureChanges() || position.y < rows.barsTop || position.y >= rows.barsBottom)
        return 0;

    // The signature under the mouse is on top; then a number; then the nearest dot.
    int nearestDot = 0;
    int dotDistance = kSignatureDotSpace;
    int numberBar = 0;
    for (const auto& section : timeSignatures_.sections()) {
        if (section.firstBar == 0)
            continue;
        const int bar = section.firstBar + 1;
        const auto tag = signatureTagBounds(section);
        const int numberLeft = 2 * beatToX(section.startBeat) - tag.getX();
        const bool numberShown = showsChangeNumber(section);
        if (hoveredChangeBar_ == bar && position.x < tag.getRight() &&
            position.x >= (numberShown ? numberLeft : tag.getX()))
            return bar;
        if (numberShown && position.x >= numberLeft && position.x < tag.getX())
            numberBar = bar;
        const int distance = std::abs(position.x - (tag.getX() + 3));
        if (position.x >= tag.getX() && distance < dotDistance) {
            nearestDot = bar;
            dotDistance = distance;
        }
    }
    return numberBar != 0 ? numberBar : nearestDot;
}

void TimelineComponent::setHoveredChange(int bar) {
    if (hoveredChangeBar_ == bar)
        return;
    hoveredChangeBar_ = bar;
    repaint();
}

void TimelineComponent::drawTimeSignatureChanges(juce::Graphics& g) {
    if (!showsTimeSignatureChanges())
        return;

    const int shownBar = isDraggingChange_ ? pressedChangeBar_ : hoveredChangeBar_;
    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY_SOFT);
    const TimeSignatureSection* shown = nullptr;
    for (const auto& section : timeSignatures_.sections()) {
        const int bar = section.firstBar + 1;
        if (bar == 1 || bar == editedChangeBar_)
            continue;
        if (bar == shownBar) {
            shown = &section;
            continue;
        }
        const auto tag = signatureTagBounds(section);
        g.setColour(accent);
        g.fillEllipse(static_cast<float>(tag.getX() + 1), static_cast<float>(tag.getCentreY() - 2),
                      4.0f, 4.0f);
    }
    if (shown == nullptr)
        return;

    if (isDraggingChange_) {
        g.setColour(accent);
        g.fillRect(beatToX(shown->startBeat), rulerRows().barsBottom, 1, getHeight());
    }
    const auto tag = signatureTagBounds(*shown);
    g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE_HOVER));
    g.fillRoundedRectangle(tag.toFloat(), 3.0f);
    g.setColour(accent);
    g.setFont(FontManager::getInstance().getUIFont(barLabelFontSize()));
    g.drawText(signatureText(shown->numerator, shown->denominator), tag,
               juce::Justification::centred, false);
}

void TimelineComponent::dragTimeSignatureChange(const juce::MouseEvent& event) {
    auto* controller = getController();
    const auto changes = timeSignatureChanges();
    const auto* dragged = changeOnBar(changes, pressedChangeBar_);
    if (controller == nullptr || dragged == nullptr)
        return;
    if (!isDraggingChange_ && std::abs(event.x - mouseDownX) <= DRAG_THRESHOLD)
        return;
    isDraggingChange_ = true;

    auto moved = *dragged;
    const auto others = withoutChange(changes, pressedChangeBar_);
    const auto& first = timeSignatures_.sections().front();
    const auto bar =
        nearestFreeBar(first.numerator, first.denominator, others, pixelToBeats(event.x),
                       timeSignatures_.firstBarFrom(getTimelineLengthBeats()));
    if (!bar)
        return;
    moved.bar = *bar;
    pressedChangeBar_ = *bar;
    controller->dispatch(PreviewTimeSignatureChangesEvent{withChange(others, moved), *bar});
}

void TimelineComponent::dropTimeSignatureChange() {
    const bool dragged = std::exchange(isDraggingChange_, false);
    pressedChangeBar_ = 0;
    const auto before = std::exchange(changesAtPress_, {});
    auto* controller = getController();
    if (!dragged || controller == nullptr)
        return;

    auto after = timeSignatureChanges();
    const bool applied = after != before && onTimeSignatureChangesEdited != nullptr;
    if (applied)
        onTimeSignatureChangesEdited(after);
    controller->dispatch(PreviewTimeSignatureChangesEvent{applied ? std::move(after) : before, 0});
    setHoveredChange(changeBarAt(getMouseXYRelative()));
}

void TimelineComponent::applyTimeSignatureChanges(TimeSignatureChanges changes) {
    if (onTimeSignatureChangesEdited)
        onTimeSignatureChangesEdited(std::move(changes));
}

void TimelineComponent::showTimeSignatureChangeMenu(int bar, juce::Point<int> screenPosition) {
    enum MenuId { IdEdit = 1, IdDelete };
    juce::PopupMenu menu;
    menu.addItem(IdEdit, "Edit Time Signature");
    menu.addItem(IdDelete, "Delete Time Signature");
    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetScreenArea({screenPosition.x, screenPosition.y, 1, 1}),
        [safeThis = juce::Component::SafePointer<TimelineComponent>(this), bar,
         revision = changesRevision_](int result) {
            if (safeThis == nullptr || safeThis->changesRevision_ != revision)
                return;
            if (result == IdEdit)
                safeThis->editTimeSignatureAt(bar);
            else if (result == IdDelete)
                safeThis->applyTimeSignatureChanges(
                    withoutChange(safeThis->timeSignatureChanges(), bar));
        });
}

void TimelineComponent::editTimeSignatureAt(int bar) {
    // On a bar without a change this is the signature already in force there.
    const auto& section = timeSignatures_.atBar(bar - 1);
    editedChangeBar_ = bar;
    setHoveredChange(0);

    signatureEditor_.setFont(FontManager::getInstance().getUIFont(12.0f));
    const auto text = ActiveTheme::getTextColour();
    const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
    signatureEditor_.setColour(juce::TextEditor::backgroundColourId,
                               ActiveTheme::getColour(ActiveTheme::INPUT_BACKGROUND));
    signatureEditor_.setColour(juce::TextEditor::textColourId, text);
    signatureEditor_.setColour(juce::CaretComponent::caretColourId, text);
    signatureEditor_.setColour(juce::TextEditor::highlightColourId, accent.withAlpha(0.4f));
    signatureEditor_.setColour(juce::TextEditor::outlineColourId, accent);
    signatureEditor_.setColour(juce::TextEditor::focusedOutlineColourId, accent);
    signatureEditor_.setText(signatureText(section.numerator, section.denominator),
                             juce::dontSendNotification);
    signatureEditor_.applyColourToAllText(text);
    placeSignatureEditor();
    signatureEditor_.setVisible(true);
    if (isShowing())
        signatureEditor_.grabKeyboardFocus();
    signatureEditor_.selectAll();
    repaint();
}

void TimelineComponent::placeSignatureEditor() {
    if (editedChangeBar_ == 0)
        return;
    const int bar = editedChangeBar_ - 1;
    const auto tag =
        signatureTagBounds({.startBeat = timeSignatures_.barStart(bar), .firstBar = bar});
    constexpr int kWidth = 46;
    // The bar can start off screen when the click was further into it.
    const int x = juce::jlimit(0, juce::jmax(0, getWidth() - kWidth), tag.getX());
    signatureEditor_.setBounds(tag.withX(x).withWidth(kWidth).expanded(0, 1));
}

bool TimelineComponent::commitSignatureEditor() {
    if (editedChangeBar_ == 0)
        return true;
    const auto typed = parseTimeSignature(signatureEditor_.getText());
    if (!typed) {
        const auto error = ActiveTheme::getColour(ActiveTheme::STATUS_ERROR);
        signatureEditor_.setColour(juce::TextEditor::focusedOutlineColourId, error);
        signatureEditor_.repaint();
        return false;
    }
    const ProjectTimeSignatureChange change{editedChangeBar_, typed->numerator, typed->denominator};
    closeSignatureEditor();
    applyTimeSignatureChanges(withChange(timeSignatureChanges(), change));
    return true;
}

void TimelineComponent::closeSignatureEditor() {
    if (std::exchange(editedChangeBar_, 0) == 0)
        return;
    const bool hadFocus = signatureEditor_.hasKeyboardFocus(true);
    signatureEditor_.setVisible(false);
    if (hadFocus)
        focusArrangement();
    repaint();
}

void TimelineComponent::focusArrangement() {
    // The ruler takes no focus itself, so shortcuts need the nearest parent that does.
    for (auto* parent = getParentComponent(); parent != nullptr;
         parent = parent->getParentComponent())
        if (parent->getWantsKeyboardFocus()) {
            parent->grabKeyboardFocus();
            return;
        }
}

void TimelineComponent::drawPlayhead(juce::Graphics& g) {
    int playheadX = beatToX(playheadPositionBeats);
    if (playheadX >= 0 && playheadX < getWidth()) {
        // Draw shadow for better visibility
        g.setColour(juce::Colours::black.withAlpha(0.6f));
        g.drawLine(playheadX + 1, 0, playheadX + 1, getHeight(), 5.0f);
        // Draw main playhead line
        g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY));
        g.drawLine(playheadX, 0, playheadX, getHeight(), 4.0f);
    }
}

void TimelineComponent::drawArrangementSections(juce::Graphics& g) {
    for (size_t i = 0; i < sections.size(); ++i) {
        drawSection(g, *sections[i], static_cast<int>(i) == selectedSectionIndex);
    }
}

void TimelineComponent::drawSection(juce::Graphics& g, const ArrangementSection& section,
                                    bool isSelected) const {
    int startX = beatToX(section.startBeats);
    int endX = beatToX(section.endBeats);

    if (endX <= startX) {
        return;
    }

    // Draw section background using arrangement bar height from LayoutConfig
    auto& layout = LayoutConfig::getInstance();
    int chordHeight = layout.chordRowHeight;
    int arrangementHeight = layout.arrangementBarHeight;
    auto sectionArea = getVisibleRect(g, getWidth(), startX, endX, chordHeight, arrangementHeight);

    if (sectionArea.isEmpty())
        return;

    // Section background - dimmed if locked
    float alpha = arrangementLocked ? 0.2f : 0.3f;
    g.setColour(section.colour.withAlpha(alpha));
    g.fillRect(sectionArea);

    // Section border - different style if locked
    if (arrangementLocked) {
        g.setColour(section.colour.withAlpha(0.5f));
        // Draw dotted border to indicate locked state
        const float dashLengths[] = {2.0f, 2.0f};
        auto sectionTop = static_cast<float>(chordHeight);
        auto sectionBottom = static_cast<float>(sectionArea.getBottom());

        if (isXVisible(g, getWidth(), startX)) {
            g.drawDashedLine(juce::Line<float>(static_cast<float>(startX), sectionTop,
                                               static_cast<float>(startX), sectionBottom),
                             dashLengths, 2, 1.0f);
        }
        if (isXVisible(g, getWidth(), endX)) {
            g.drawDashedLine(juce::Line<float>(static_cast<float>(endX), sectionTop,
                                               static_cast<float>(endX), sectionBottom),
                             dashLengths, 2, 1.0f);
        }

        g.drawDashedLine(juce::Line<float>(static_cast<float>(sectionArea.getX()), sectionTop,
                                           static_cast<float>(sectionArea.getRight()), sectionTop),
                         dashLengths, 2, 1.0f);
        g.drawDashedLine(juce::Line<float>(static_cast<float>(sectionArea.getX()), sectionBottom,
                                           static_cast<float>(sectionArea.getRight()),
                                           sectionBottom),
                         dashLengths, 2, 1.0f);
    } else {
        g.setColour(isSelected ? section.colour.brighter(0.5f) : section.colour);
        g.drawRect(sectionArea, isSelected ? 2 : 1);
    }

    // Section name
    if (sectionArea.getWidth() > 40) {  // Only draw text if there's enough space
        g.setColour(arrangementLocked ? ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY)
                                      : ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
        g.setFont(FontManager::getInstance().getUIFont(10.0f));

        // Draw section name without lock symbol (lock will be shown elsewhere)
        g.drawText(section.name, sectionArea.reduced(2), juce::Justification::centred, true);
    }
}

int TimelineComponent::findSectionAtPosition(int x, int y) const {
    // Check the arrangement section area using LayoutConfig
    auto& layout = LayoutConfig::getInstance();
    int chordHeight = layout.chordRowHeight;
    int arrangementHeight = layout.arrangementBarHeight;
    // Section area is between chord row and time ruler
    if (y < chordHeight || y > chordHeight + arrangementHeight) {
        return -1;
    }

    double beats = pixelToBeats(x);
    for (size_t i = 0; i < sections.size(); ++i) {
        const auto& section = *sections[i];
        if (beats >= section.startBeats && beats <= section.endBeats) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool TimelineComponent::isOnSectionEdge(int x, int sectionIndex, bool& isStartEdge) const {
    if (sectionIndex < 0 || sectionIndex >= static_cast<int>(sections.size())) {
        return false;
    }

    const auto& section = *sections[sectionIndex];
    int startX = beatToX(section.startBeats);
    int endX = beatToX(section.endBeats);

    const int edgeThreshold = 5;  // 5 pixels from edge

    if (std::abs(x - startX) <= edgeThreshold) {
        isStartEdge = true;
        return true;
    } else if (std::abs(x - endX) <= edgeThreshold) {
        isStartEdge = false;
        return true;
    }

    return false;
}

juce::String TimelineComponent::getDefaultSectionName() const {
    return "Section " + juce::String(sections.size() + 1);
}

void TimelineComponent::setLoopRegionBeats(double startBeats, double endBeats) {
    double s = juce::jmax(0.0, startBeats);
    double e = juce::jmin(getTimelineLengthBeats(), endBeats);
    bool valid = (s >= 0 && e > s);
    loopInteraction_.setLoopRange(s, e, valid);

    if (onLoopRegionBeatsChanged) {
        onLoopRegionBeatsChanged(s, e);
    }

    repaint();
}

void TimelineComponent::clearLoopRegion() {
    loopInteraction_.setLoopRange(-1.0, -1.0, false);

    if (onLoopRegionBeatsChanged) {
        onLoopRegionBeatsChanged(-1.0, -1.0);
    }

    repaint();
}

void TimelineComponent::setLoopEnabled(bool enabled) {
    double s = loopInteraction_.getStartPosition();
    double e = loopInteraction_.getEndPosition();
    if (s >= 0 && e > s) {
        loopInteraction_.setLoopRange(s, e, enabled);
        repaint();
    }
}

void TimelineComponent::drawLoopMarkerFlags(juce::Graphics& g) {
    const double loopStartBeats = loopInteraction_.getStartPosition();
    const double loopEndBeats = loopInteraction_.getEndPosition();
    if (loopStartBeats < 0 || loopEndBeats <= loopStartBeats) {
        return;
    }

    const int stripTop = rulerRows().loopTop;
    const auto startX = static_cast<float>(beatToX(loopStartBeats));
    const auto endX = static_cast<float>(beatToX(loopEndBeats));

    LoopStripRenderer::draw(g, startX, endX, stripTop, LayoutConfig::arrangementLoopRowHeight,
                            getWidth(), loopInteraction_.isEnabled());
}

void TimelineComponent::drawPunchLine(juce::Graphics& g) {
    if (!punch_.isValid() || !punch_.isEnabled())
        return;

    const int y = rulerRows().loopTop + kPunchCentre;
    const int inX = beatToX(punch_.startBeats);
    const int outX = beatToX(punch_.endBeats);

    g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_MODULATION));
    // With one end off, the other end's position is only a default.
    if (punch_.punchInEnabled && punch_.punchOutEnabled)
        g.fillRect(getVisibleRect(g, getWidth(), inX, outX, y - 1, 2));

    const auto diamond = [&](int x) {
        if (x < -kDiamondRadius || x > getWidth() + kDiamondRadius)
            return;
        juce::Path path;
        path.addQuadrilateral(static_cast<float>(x - kDiamondRadius), static_cast<float>(y),
                              static_cast<float>(x), static_cast<float>(y - kDiamondRadius),
                              static_cast<float>(x + kDiamondRadius), static_cast<float>(y),
                              static_cast<float>(x), static_cast<float>(y + kDiamondRadius));
        g.fillPath(path);
    };
    if (punch_.punchInEnabled)
        diamond(inX);
    if (punch_.punchOutEnabled)
        diamond(outX);
}

TimelineComponent::PunchPart TimelineComponent::punchPartAt(juce::Point<int> at) const {
    const auto rows = rulerRows();
    // Above the diamonds the row is the loop's.
    if (!punch_.isValid() || !punch_.isEnabled() ||
        at.y < rows.loopTop + kPunchCentre - kDiamondRadius || at.y >= rows.loopBottom)
        return PunchPart::None;

    constexpr int kReach = 6;
    const int inX = beatToX(punch_.startBeats);
    const int outX = beatToX(punch_.endBeats);
    const bool onIn = punch_.punchInEnabled && std::abs(at.x - inX) <= kReach;
    const bool onOut = punch_.punchOutEnabled && std::abs(at.x - outX) <= kReach;
    if (onIn && onOut)
        return at.x - inX < outX - at.x ? PunchPart::In : PunchPart::Out;
    if (onIn)
        return PunchPart::In;
    if (onOut)
        return PunchPart::Out;
    const bool onLine =
        punch_.punchInEnabled && punch_.punchOutEnabled && at.x > inX && at.x < outX;
    return onLine ? PunchPart::Line : PunchPart::None;
}

void TimelineComponent::dragPunch(const juce::MouseEvent& event) {
    auto* controller = getController();
    if (controller == nullptr)
        return;

    const int moved = event.x - mouseDownX;
    const auto movedFrom = [&](double beats) {
        if (std::abs(moved) <= DRAG_THRESHOLD)
            return beats;
        const double to = beats + moved / pixelsPerBeat;
        return snapEnabled && !event.mods.isAltDown() ? snapBeatsToGrid(to) : to;
    };
    const double songEnd = getTimelineLengthBeats();
    double start = punchAtPress_.startBeats;
    double end = punchAtPress_.endBeats;
    const double length = end - start;
    if (draggedPunch_ == PunchPart::In) {
        start = juce::jlimit(0.0, songEnd, movedFrom(start));
        // An end that is off is pushed along, not in the way.
        if (!punch_.punchOutEnabled && start >= end)
            end = start + length;
    } else if (draggedPunch_ == PunchPart::Out) {
        end = juce::jlimit(0.0, songEnd, movedFrom(end));
        if (!punch_.punchInEnabled && end <= start)
            start = juce::jmax(0.0, end - length);
    } else {
        start = juce::jlimit(0.0, juce::jmax(0.0, songEnd - length), movedFrom(start));
        end = start + length;
    }
    // With both on, an end stops short of the other one.
    if (end <= start || (start == punch_.startBeats && end == punch_.endBeats))
        return;
    const auto before = punch_;
    controller->dispatch(SetPunchRegionBeatsEvent{start, end});
    // Too short a range is lengthened at its end, which moving punch in must not do.
    if (draggedPunch_ == PunchPart::In && punch_.punchOutEnabled && punch_.endBeats > end)
        controller->dispatch(SetPunchRegionBeatsEvent{before.startBeats, before.endBeats});
}

void TimelineComponent::initLoopInteraction() {
    LoopMarkerInteraction::Host host;
    host.pixelToPosition = [this](int pixel) { return pixelToBeats(pixel); };
    host.positionToPixel = [this](double beats) { return beatToX(beats); };
    host.snapPosition = [this](double beats) -> double {
        if (snapEnabled)
            return snapBeatsToGrid(beats);
        return beats;
    };
    host.onLoopChanged = [this](double start, double end) {
        if (onLoopRegionBeatsChanged)
            onLoopRegionBeatsChanged(start, end);
    };
    host.onRepaint = [this]() { repaint(); };
    host.maxPosition = getTimelineLengthBeats();
    host.topBorderY = rulerRows().loopTop;
    host.topBorderThreshold = LayoutConfig::arrangementLoopRowHeight;
    loopInteraction_.setHost(std::move(host));
}

double TimelineComponent::getSnapInterval() const {
    // Seconds mode - snap to time divisions
    const int minPixelSpacing = LayoutConfig::getInstance().minGridPixelSpacing;
    const double intervals[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1,  0.2, 0.25,
                                0.5,   1.0,   2.0,   5.0,  10.0, 15.0, 30.0, 60.0};
    for (double interval : intervals) {
        if (secondsDurationToPixels(interval) >= minPixelSpacing)
            return interval;
    }
    return 1.0;  // Default to 1 second
}

void TimelineComponent::setTimeSelectionBeats(double startBeats, double endBeats) {
    timeSelectionStartBeats = startBeats;
    timeSelectionEndBeats = endBeats;
    repaint();
}

void TimelineComponent::clearTimeSelection() {
    timeSelectionStartBeats = -1.0;
    timeSelectionEndBeats = -1.0;
    repaint();
}

bool TimelineComponent::hitTimeSelectionEdge(int x, bool& isEndEdge) const {
    if (timeSelectionStartBeats < 0.0 || timeSelectionEndBeats <= timeSelectionStartBeats)
        return false;

    const int startX = beatToX(timeSelectionStartBeats);
    const int endX = beatToX(timeSelectionEndBeats);
    constexpr int threshold = 6;
    const int dStart = std::abs(x - startX);
    const int dEnd = std::abs(x - endX);

    if (dStart <= threshold && dStart <= dEnd) {
        isEndEdge = false;
        return true;
    }
    if (dEnd <= threshold) {
        isEndEdge = true;
        return true;
    }
    return false;
}

void TimelineComponent::drawTimeSelection(juce::Graphics& g) {
    if (timeSelectionStartBeats < 0 || timeSelectionEndBeats < 0 ||
        timeSelectionEndBeats <= timeSelectionStartBeats) {
        return;
    }

    int startX = beatToX(timeSelectionStartBeats);
    int endX = beatToX(timeSelectionEndBeats);

    const auto rows = rulerRows();
    const int height = rows.playheadBottom - rows.playheadTop;
    const auto strip = getVisibleRect(g, getWidth(), startX, endX, rows.playheadTop, height);
    if (strip.isEmpty())
        return;

    const auto colour = ActiveTheme::getColour(ActiveTheme::TIME_SELECTION);
    g.setColour(colour.withAlpha(0.14f));
    g.fillRect(strip);

    // The ends are the drag handles (see hitTimeSelectionEdge).
    const int handleWidth = juce::jmin(2, endX - startX);
    g.setColour(colour.withAlpha(0.85f));
    for (const int x : {startX, endX - handleWidth})
        g.fillRect(getVisibleRect(g, getWidth(), x, x + handleWidth, rows.playheadTop, height));
}

}  // namespace magda
