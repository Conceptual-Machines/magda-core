// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MidiEditorContent.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>

#include "audio/MidiBridge.hpp"
#include "core/ClipCommands.hpp"
#include "core/ClipOperations.hpp"
#include "core/ClipPropertyCommands.hpp"
#include "core/MidiNoteCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "engine/AudioEngine.hpp"
#include "ui/components/common/SvgButton.hpp"
#include "ui/components/pianoroll/MidiDrawerComponent.hpp"
#include "ui/components/pianoroll/PhaseMarker.hpp"
#include "ui/components/pianoroll/VelocityLaneComponent.hpp"
#include "ui/components/timeline/TimeRuler.hpp"
#include "ui/state/TimelineController.hpp"
#include "ui/state/TimelineEvents.hpp"
#include "ui/state/TimelineState.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/CursorManager.hpp"

namespace magda::daw::ui {

namespace {

double projectSignatureBeat() {
    if (auto* controller = magda::TimelineController::getCurrent())
        return controller->getState().tempo.signatureBeatLength();
    return 1.0;
}

}  // namespace

// Static members — persist across editor switches
bool MidiEditorContent::velocityDrawerOpen_ = true;
magda::MidiDrawerComponent::LaneMode MidiEditorContent::laneMode_ =
    magda::MidiDrawerComponent::LaneMode::Velocity;
bool MidiEditorContent::foldEnabled_ = false;
bool MidiEditorContent::notePreviewEnabled_ = false;
std::vector<magda::TrackId> MidiEditorContent::overlayTrackIds_;

std::vector<int> MidiEditorContent::collectUsedPitches() const {
    std::set<int> used;
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        if (const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_))
            std::ranges::copy(clip->midiNotes | std::views::transform(&magda::MidiNote::noteNumber),
                              std::inserter(used, used.end()));
    }
    return {used.begin(), used.end()};
}

void MidiEditorContent::rebuildFoldMap() {
    foldMap_.rebuild(collectUsedPitches());
    onFoldMapChanged();
}

void MidiEditorContent::songKeyChanged() {
    if (foldEnabled_)
        applyFold();
    repaint();
}

void MidiEditorContent::applyFold() {
    foldMap_.setEnabled(foldEnabled_);
    rebuildFoldMap();
    updateGridSize();
    recenterOnNotes();
}

namespace {
// Route clip timeline-seconds through the position-aware tempo facade when
// wired (message thread); fall back to the constant-tempo bpm before injection.
double facadeTimelineStart(const magda::ClipInfo& c, double bpm) {
    if (auto* tc = magda::TimelineController::getCurrent(); tc && tc->tempoMap())
        return c.getTimelineStart(*tc->tempoMap());
    return c.getTimelineStart(bpm);
}
double facadeTimelineLength(const magda::ClipInfo& c, double bpm) {
    if (auto* tc = magda::TimelineController::getCurrent(); tc && tc->tempoMap())
        return c.getTimelineLength(*tc->tempoMap());
    return c.getTimelineLength(bpm);
}

// A looped or session clip's ruler shows its content from zero; otherwise it shows the timeline.
bool rulerShowsTimeline(const magda::ClipInfo& clip, bool relativeMode) {
    return !relativeMode && !clip.loopEnabled && clip.view != magda::ClipView::Session;
}

double rulerOriginBeats(const magda::ClipInfo& clip, bool relativeMode) {
    const double timelineOrigin =
        rulerShowsTimeline(clip, relativeMode) ? clip.placement.startBeat : 0.0;
    return timelineOrigin - magda::ClipOperations::getMidiVisibleRange(clip).startBeat;
}

// Where the ruler draws the content heard at a timeline beat; nullopt outside the clip.
std::optional<double> rulerSecondsForTimelineBeat(double timelineBeat, const magda::ClipInfo& clip,
                                                  double bpm, bool relativeMode) {
    const auto contentBeat =
        magda::ClipOperations::contentBeatAtTimelineBeat(clip, timelineBeat, bpm);
    if (!contentBeat)
        return std::nullopt;
    return (rulerOriginBeats(clip, relativeMode) + *contentBeat) * 60.0 / bpm;
}

// Where the ruler draws the content heard at a Session clip-elapsed beat.
std::optional<double> rulerSecondsForSessionBeat(double elapsedBeat, const magda::ClipInfo& clip,
                                                 double bpm, bool relativeMode) {
    const auto contentBeat =
        magda::ClipOperations::contentBeatAtSessionBeat(clip, elapsedBeat, bpm);
    if (!contentBeat)
        return std::nullopt;
    return (rulerOriginBeats(clip, relativeMode) + *contentBeat) * 60.0 / bpm;
}

double timelineBeatForRulerSeconds(double rulerSeconds, double nearTimelineBeat,
                                   const magda::ClipInfo& clip, double bpm, bool relativeMode) {
    const double contentBeat = rulerSeconds * bpm / 60.0 - rulerOriginBeats(clip, relativeMode);
    return magda::ClipOperations::timelineBeatForContentBeat(clip, contentBeat, nearTimelineBeat,
                                                             bpm);
}

// The edit-position handle stays on a timeline ruler outside the clip, and hides on a content one.
double rulerHandleSeconds(double timelineBeat, const magda::ClipInfo* clip, double bpm,
                          bool relativeMode) {
    if (clip == nullptr)
        return timelineBeat * 60.0 / bpm;
    if (const auto seconds = rulerSecondsForTimelineBeat(timelineBeat, *clip, bpm, relativeMode))
        return *seconds;
    return rulerShowsTimeline(*clip, relativeMode) ? timelineBeat * 60.0 / bpm : -1.0;
}
}  // namespace

VerticalZoomStrip::VerticalZoomStrip(int minValue, int maxValue)
    : minValue_(minValue), maxValue_(maxValue) {
    setName("VerticalZoomStrip");
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
}

void VerticalZoomStrip::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds();
    g.fillAll(magda::ActiveTheme::getColour(magda::ActiveTheme::BACKGROUND_ALT));

    g.setColour(magda::ActiveTheme::getColour(magda::ActiveTheme::SEPARATOR));
    g.drawVerticalLine(bounds.getX(), 0.0f, static_cast<float>(bounds.getBottom()));
    g.drawVerticalLine(bounds.getRight() - 1, 0.0f, static_cast<float>(bounds.getBottom()));

    const int centreX = bounds.getCentreX();
    const int centreY = bounds.getCentreY();
    g.setColour(magda::ActiveTheme::getColour(magda::ActiveTheme::TEXT_DIM));
    for (int y = centreY - 18; y <= centreY + 18; y += 9)
        g.fillEllipse(static_cast<float>(centreX - 1), static_cast<float>(y - 1), 2.0f, 2.0f);
}

void VerticalZoomStrip::mouseDown(const juce::MouseEvent& event) {
    mouseDownX_ = event.x;
    mouseDownY_ = event.y;
    startValue_ = juce::jlimit(minValue_, maxValue_, getValue ? getValue() : minValue_);
    lastSentValue_ = startValue_;
    dragging_ = false;
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
}

void VerticalZoomStrip::mouseDrag(const juce::MouseEvent& event) {
    const int deltaX = event.x - mouseDownX_;
    const int deltaY = mouseDownY_ - event.y;
    const auto axis = std::abs(deltaX) > std::abs(deltaY) ? magda::GestureAxis::Horizontal
                                                          : magda::GestureAxis::Vertical;
    const int dragDelta = axis == magda::GestureAxis::Horizontal ? deltaX : deltaY;
    if (std::abs(dragDelta) > 3)
        dragging_ = true;

    if (!dragging_)
        return;

    const auto gesture = magda::GestureRouter::getInstance().resolveDrag(
        gestureContext_, magda::GestureArea::ZoomStrip, axis, event.mods,
        static_cast<float>(dragDelta), {mouseDownX_, mouseDownY_});
    if (gesture.type != magda::GestureActionType::ZoomVertical)
        return;

    const int rawValue = static_cast<int>(
        std::round(static_cast<double>(startValue_) * std::pow(2.0, gesture.magnitude)));
    const int newValue = juce::jlimit(minValue_, maxValue_, rawValue);
    if (newValue == lastSentValue_)
        return;

    lastSentValue_ = newValue;

    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);

    if (onZoomChanged)
        onZoomChanged(newValue, mouseDownY_);
}

void VerticalZoomStrip::mouseUp(const juce::MouseEvent& /*event*/) {
    dragging_ = false;
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
}

void VerticalZoomStrip::mouseMove(const juce::MouseEvent& /*event*/) {
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
}

void VerticalZoomStrip::mouseExit(const juce::MouseEvent& /*event*/) {
    setMouseCursor(juce::MouseCursor::NormalCursor);
}

MidiEditorContent::MidiEditorContent() {
    // Create time ruler
    timeRuler_ = std::make_unique<magda::TimeRuler>();
    timeRuler_->setDisplayMode(magda::TimeRuler::DisplayMode::BarsBeats);
    timeRuler_->setCompact(true);
    timeRuler_->setLeftPadding(GRID_LEFT_PADDING);
    timeRuler_->setRelativeMode(relativeTimeMode_);
    addAndMakeVisible(timeRuler_.get());

    // Create viewport
    viewport_ = std::make_unique<MidiEditorViewport>();
    viewport_->onScrolled = [this](int x, int y) {
        timeRuler_->setScrollOffset(x);
        onScrollPositionChanged(x, y);
    };
    viewport_->componentsToRepaint.push_back(timeRuler_.get());
    viewport_->setScrollBarsShown(true, true);
    addAndMakeVisible(viewport_.get());

    // Link TimeRuler to viewport for real-time scroll sync
    timeRuler_->setLinkedViewport(viewport_.get());

    // TimeRuler zoom callback (drag up/down to zoom)
    timeRuler_->onZoomChanged = [this](double newZoom, double anchorTime, int anchorScreenX) {
        performAnchorPointZoom(newZoom, anchorTime, anchorScreenX);
    };

    // TimeRuler scroll callback (drag left/right to scroll)
    timeRuler_->onScrollRequested = [this](int deltaX) {
        int newScrollX = viewport_->getViewPositionX() + deltaX;
        newScrollX = juce::jmax(0, newScrollX);
        viewport_->setViewPosition(newScrollX, viewport_->getViewPositionY());
    };

    // A double-click on the ruler's ticks sets the local edit cursor (independent from arrangement)
    timeRuler_->onEditCursorRequested = [this](double time, bool) { setLocalEditCursor(time); };

    // TimeRuler lower strip click callback — set the global arrangement playhead.
    timeRuler_->onPlayheadPositionClicked = [this](double time, bool bypassSnap) {
        auto* controller = magda::TimelineController::getCurrent();
        if (!controller)
            return;

        double tempo = controller->getState().tempo.bpm;
        if (!isValidBpm(tempo))
            tempo = DEFAULT_BPM;

        const auto& state = controller->getState();
        const auto* clip = editingClipId_ != magda::INVALID_CLIP_ID
                               ? magda::ClipManager::getInstance().getClip(editingClipId_)
                               : nullptr;
        double positionBeats =
            clip ? timelineBeatForRulerSeconds(time, state.playhead.getCurrentPositionBeats(),
                                               *clip, tempo, relativeTimeMode_)
                 : time * tempo / 60.0;
        positionBeats = juce::jmax(0.0, positionBeats);
        if (!bypassSnap)
            positionBeats = snapBeatToGrid(positionBeats);
        controller->dispatch(magda::SetPlayheadPositionBeatsEvent{positionBeats});
    };

    // TimeRuler double-click on loop strip → zoom to loop region
    timeRuler_->onZoomToLoopRequested = [this](double startTime, double endTime) {
        zoomToTimeRange(startTime, endTime);
    };

    // TimeRuler loop region drag callback — visual preview only (no ClipManager commit)
    timeRuler_->onLoopRegionChanged = [this](double displayStart, double displayEnd) {
        if (editingClipId_ == magda::INVALID_CLIP_ID)
            return;
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (!clip || !clip->loopEnabled)
            return;

        double bpm = 120.0;
        if (auto* controller = magda::TimelineController::getCurrent())
            bpm = controller->getState().tempo.bpm;

        double newLoopStart =
            relativeTimeMode_ ? displayStart : (displayStart - facadeTimelineStart(*clip, bpm));
        double newLoopLength = displayEnd - displayStart;

        // Update TimeRuler's loop state so the background tint follows the drag
        timeRuler_->setLoopRegion(newLoopStart, newLoopLength, true);
        // The end flag is the loop end; a loop end at or before the start takes the start.
        const double anchor = clip->midiFold().anchorBeats * 60.0 / bpm;
        const double loopEnd = newLoopStart + newLoopLength;
        timeRuler_->setClipMarkerSpan(
            std::pair{loopEnd <= anchor ? newLoopStart : anchor, loopEnd});

        // Update grid loop region visually (lightweight — no note rebuild)
        double beatsPerSecond = bpm / 60.0;

        previewLoopStartBeats_ = newLoopStart * beatsPerSecond;
        previewLoopLengthBeats_ = newLoopLength * beatsPerSecond;
        draggingLoopRegion_ = true;

        updateGridLoopRegion();
    };

    // TimeRuler loop drag ended — commit to ClipManager
    timeRuler_->onLoopDragEnded = [this](double displayStart, double displayEnd) {
        draggingLoopRegion_ = false;

        if (editingClipId_ == magda::INVALID_CLIP_ID)
            return;
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (!clip || !clip->loopEnabled)
            return;

        double bpm = 120.0;
        if (auto* controller = magda::TimelineController::getCurrent())
            bpm = controller->getState().tempo.bpm;

        const double startBeat = rulerBeat(displayStart, bpm);
        const double loopStart =
            relativeTimeMode_ ? startBeat : startBeat - clip->placement.startBeat;
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetMidiClipLoopRegionBeatsCommand>(
                editingClipId_, loopStart, rulerBeat(displayEnd, bpm) - startBeat));
    };

    // A clip edge marker dragged: move that edge of the clip as it goes, notes staying where they
    // sound. The resizes of one edge merge into one undo step.
    timeRuler_->onClipEdgeDragged = [this](bool startEdge, double displayTime, bool finished) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        auto* controller = magda::TimelineController::getCurrent();
        if (clip == nullptr || controller == nullptr) {
            clipEdgeDrag_.reset();
            return;
        }
        // The ruler is beat-linear at its one tempo. A session clip's ruler counts from its own
        // start, a relative one from the clip's placement start.
        const double bpm = controller->getState().tempo.bpm;
        const bool session = clip->view == magda::ClipView::Session;
        if (clip->loopEnabled) {
            // A looped clip's ruler shows content: the start flag is its start, the end flag its
            // loop end.
            if (finished)
                clipEdgeDrag_.reset();
            const double beat = rulerBeat(displayTime, bpm);
            const auto fold = clip->midiFold();
            auto& undo = magda::UndoManager::getInstance();
            if (startEdge) {
                if (std::abs(beat - fold.anchorBeats) > 1e-9)
                    undo.executeCommand(std::make_unique<magda::SetClipLoopPhaseCommand>(
                        editingClipId_, beat - fold.loopStartBeats));
            } else if (const double length = beat - fold.loopStartBeats;
                       length > 0.0 && std::abs(length - fold.loopLengthBeats) > 1e-9) {
                undo.executeCommand(std::make_unique<magda::SetMidiClipLoopLengthBeatsCommand>(
                    editingClipId_, length));
            }
            return;
        }
        if (!clipEdgeDrag_) {
            if (session)
                clipEdgeDrag_ = ClipEdgeDragFrame{0.0, 0.0, clip->placement.lengthBeats};
            else
                clipEdgeDrag_ =
                    ClipEdgeDragFrame{relativeTimeMode_ ? clip->placement.startBeat : 0.0,
                                      clip->placement.startBeat, clip->placement.endBeat()};
        }
        const auto frame = *clipEdgeDrag_;
        const double beat = frame.originBeat + rulerBeat(displayTime, bpm);
        const double length = startEdge ? frame.endBeat - beat : beat - frame.startBeat;
        if (finished)
            clipEdgeDrag_.reset();
        if (std::abs(length - clip->placement.lengthBeats) <= 1e-9)
            return;
        magda::UndoManager::getInstance().executeCommand(std::make_unique<magda::ResizeClipCommand>(
            editingClipId_, magda::BeatDuration{length}, startEdge, bpm));
        // The view stays put under the drag instead of following the clip's new start.
        if (const auto* moved = magda::ClipManager::getInstance().getClip(editingClipId_))
            lastScrolledPlacementStartBeat_ = moved->placement.startBeat;
    };

    // TimeRuler phase marker drag callback — visual preview only
    timeRuler_->onPhaseMarkerChanged = [this](double phaseSeconds) {
        // Update ruler phase marker visually during drag
        timeRuler_->setLoopPhaseMarker(phaseSeconds, true);

        // Update grid phase marker preview
        auto* controller = magda::TimelineController::getCurrent();
        double bpm = controller ? controller->getState().tempo.bpm : 120.0;
        setGridPhasePreview(phaseSeconds * bpm / 60.0, true);
    };

    // Phase marker drag ended — commit to ClipManager
    timeRuler_->onPhaseDragEnded = [this](double phaseSeconds) {
        setGridPhasePreview(0.0, false);

        if (editingClipId_ == magda::INVALID_CLIP_ID)
            return;
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (!clip || !clip->loopEnabled)
            return;

        auto* controller = magda::TimelineController::getCurrent();
        double bpm = controller ? controller->getState().tempo.bpm : 120.0;
        const double phaseBeats = rulerBeat(phaseSeconds, bpm);

        // The marker is the content beat the clip's start reads.
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetClipOffsetCommand>(editingClipId_, phaseBeats));
    };

    // Edit cursor blink timer (uses local cursor, not global)
    blinkTimer_.callback = [this]() {
        editCursorBlinkVisible_ = !editCursorBlinkVisible_;

        bool visible = localEditCursorPosition_ >= 0.0;
        setGridEditCursorPosition(localEditCursorPosition_, visible && editCursorBlinkVisible_);
        if (timeRuler_) {
            timeRuler_->setEditCursorPosition(localEditCursorPosition_, editCursorBlinkVisible_);
        }
    };

    // Register as ClipManager listener
    magda::ClipManager::getInstance().addListener(this);

    // Register as TimelineController listener for playhead updates
    if (auto* controller = magda::TimelineController::getCurrent()) {
        controller->addListener(this);
    }

    // Check for already-selected MIDI clip (subclass constructors complete setup)
    magda::ClipId selectedClip = magda::ClipManager::getInstance().getSelectedClip();
    if (selectedClip != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(selectedClip);
        if (clip && clip->isMidi()) {
            editingClipId_ = selectedClip;
        }
    }

    // Initial grid resolution is applied by each subclass, once its own grid
    // component exists — onGridResolutionChanged() is virtual, and this base
    // constructor can't reach a derived override yet (#2391).
}

MidiEditorContent::~MidiEditorContent() {
    blinkTimer_.stopTimer();
    uninstallMidiNoteMonitor();  // safety net; subclasses uninstall in onDeactivated
    magda::ClipManager::getInstance().removeListener(this);

    if (auto* controller = magda::TimelineController::getCurrent()) {
        controller->removeListener(this);
    }
}

// ============================================================================
// Live MIDI note monitor (shared by PianoRoll keyboard + DrumGrid pad rows)
// ============================================================================

void MidiEditorContent::installMidiNoteMonitor() {
    if (midiNoteMonitorInstalled_)
        return;

    auto& midiBridge = magda::MidiBridge::getInstance();
    previousMidiNoteCallback_ = midiBridge.onNoteEvent;
    juce::Component::SafePointer<MidiEditorContent> safeThis(this);
    auto previousCallback = previousMidiNoteCallback_;

    midiBridge.onNoteEvent = [safeThis, previousCallback](magda::TrackId trackId,
                                                          const magda::MidiNoteEvent& event) {
        if (previousCallback)
            previousCallback(trackId, event);

        juce::MessageManager::callAsync([safeThis, trackId, event]() {
            if (auto* self = safeThis.getComponent())
                self->handleMidiNoteEvent(trackId, event);
        });
    };
    midiNoteMonitorInstalled_ = true;
}

void MidiEditorContent::uninstallMidiNoteMonitor() {
    if (midiNoteMonitorInstalled_)
        magda::MidiBridge::getInstance().onNoteEvent = previousMidiNoteCallback_;

    midiNoteMonitorInstalled_ = false;
    previousMidiNoteCallback_ = nullptr;
}

void MidiEditorContent::handleMidiNoteEvent(magda::TrackId trackId,
                                            const magda::MidiNoteEvent& event) {
    if (!midiNoteMonitorInstalled_ || editingClipId_ == magda::INVALID_CLIP_ID)
        return;

    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    if (clip == nullptr || clip->trackId != trackId)
        return;

    const bool noteOn = event.isNoteOn && event.velocity > 0;

    // Only highlight notes the track is actually monitoring — with input
    // monitoring off the note never reaches the track, so highlighting it would
    // be misleading. Note-offs always fall through to clear any existing
    // highlight, so toggling monitor off mid-hold can't strand a pressed key.
    if (noteOn) {
        const auto* track = magda::TrackManager::getInstance().getTrack(trackId);
        if (track == nullptr || track->inputMonitor == magda::InputMonitorMode::Off)
            return;
    }

    highlightMonitoredNote(event.noteNumber, noteOn);

    // Bring the played note into view only when it falls off-screen, so live
    // input stays visible without yanking the view around on every note.
    if (noteOn)
        ensureMonitoredNoteVisible(event.noteNumber);
}

// ============================================================================
// Zoom
// ============================================================================

void MidiEditorContent::performAnchorPointZoom(double newZoom, double anchorTime,
                                               int anchorScreenX) {
    double tempo = 120.0;
    if (auto* controller = magda::TimelineController::getCurrent()) {
        tempo = controller->getState().tempo.bpm;
    }
    double secondsPerBeat = 60.0 / tempo;

    double newPixelsPerBeat = juce::jlimit(MIN_HORIZONTAL_ZOOM, MAX_HORIZONTAL_ZOOM, newZoom);

    if (newPixelsPerBeat != horizontalZoom_) {
        double anchorBeat = anchorTime / secondsPerBeat;
        int savedScrollY = viewport_->getViewPositionY();

        horizontalZoom_ = newPixelsPerBeat;
        setGridPixelsPerBeat(horizontalZoom_);
        updateGridResolution();
        updateGridSize();
        updateTimeRuler();
        updateMidiDrawer();
        updateVelocityLane();

        // Adjust scroll to keep anchor position under mouse
        int newAnchorX = static_cast<int>(anchorBeat * horizontalZoom_) + GRID_LEFT_PADDING;
        int newScrollX = newAnchorX - anchorScreenX;
        newScrollX = juce::jmax(0, newScrollX);
        viewport_->setViewPosition(newScrollX, savedScrollY);
    }
}

void MidiEditorContent::performWheelZoom(double zoomFactor, int mouseXInViewport) {
    // A wheel gesture can originate left of the grid (e.g. over the piano
    // keyboard or drum row labels), giving a negative offset. Clamp so the
    // zoom anchors at the start of the visible content rather than a fictitious
    // negative beat.
    mouseXInViewport = juce::jmax(0, mouseXInViewport);
    int mouseXInContent = mouseXInViewport + viewport_->getViewPositionX();
    double anchorBeat = static_cast<double>(mouseXInContent - GRID_LEFT_PADDING) / horizontalZoom_;

    double newZoom = horizontalZoom_ * zoomFactor;
    newZoom = juce::jlimit(MIN_HORIZONTAL_ZOOM, MAX_HORIZONTAL_ZOOM, newZoom);

    if (newZoom != horizontalZoom_) {
        int savedScrollY = viewport_->getViewPositionY();

        horizontalZoom_ = newZoom;
        setGridPixelsPerBeat(horizontalZoom_);
        updateGridResolution();
        updateGridSize();
        updateTimeRuler();
        updateMidiDrawer();
        updateVelocityLane();

        // Adjust scroll position to keep anchor point under mouse
        int newAnchorX = static_cast<int>(anchorBeat * horizontalZoom_) + GRID_LEFT_PADDING;
        int newScrollX = newAnchorX - mouseXInViewport;
        newScrollX = juce::jmax(0, newScrollX);
        viewport_->setViewPosition(newScrollX, savedScrollY);
    }
}

// ============================================================================
// Zoom to time range
// ============================================================================

void MidiEditorContent::zoomToTimeRange(double startTime, double endTime) {
    if (endTime <= startTime || !viewport_)
        return;

    double tempo = 120.0;
    if (auto* controller = magda::TimelineController::getCurrent()) {
        tempo = controller->getState().tempo.bpm;
    }
    double secondsPerBeat = 60.0 / tempo;

    double startBeats = startTime / secondsPerBeat;
    double endBeats = endTime / secondsPerBeat;
    double durationBeats = endBeats - startBeats;
    double padding = durationBeats * 0.05;

    int viewWidth = viewport_->getWidth();
    double newZoom = static_cast<double>(viewWidth) / (durationBeats + padding * 2.0);
    newZoom = juce::jlimit(MIN_HORIZONTAL_ZOOM, MAX_HORIZONTAL_ZOOM, newZoom);

    horizontalZoom_ = newZoom;
    setGridPixelsPerBeat(horizontalZoom_);
    updateGridResolution();
    updateGridSize();
    updateTimeRuler();
    updateMidiDrawer();
    updateVelocityLane();

    int scrollX = static_cast<int>((startBeats - padding) * horizontalZoom_) + GRID_LEFT_PADDING;
    scrollX = juce::jmax(0, scrollX);
    viewport_->setViewPosition(scrollX, viewport_->getViewPositionY());
}

// ============================================================================
// TimeRuler
// ============================================================================

void MidiEditorContent::setLocalEditCursor(double positionSeconds) {
    localEditCursorPosition_ = positionSeconds;
    editCursorBlinkVisible_ = true;

    if (!blinkTimer_.isTimerRunning()) {
        blinkTimer_.startTimerHz(2);
    }

    setGridEditCursorPosition(positionSeconds, true);
    if (timeRuler_) {
        timeRuler_->setEditCursorPosition(positionSeconds, true);
    }
}

void MidiEditorContent::updateTimeRuler() {
    if (!timeRuler_)
        return;

    const auto* clip = editingClipId_ != magda::INVALID_CLIP_ID
                           ? magda::ClipManager::getInstance().getClip(editingClipId_)
                           : nullptr;

    // Get tempo from TimelineController
    double tempo = 120.0;
    if (auto* controller = magda::TimelineController::getCurrent()) {
        const auto& state = controller->getState();
        tempo = state.tempo.bpm;
        timeRuler_->setTimeSignature(state.tempo.timeSignatureNumerator,
                                     state.tempo.timeSignatureDenominator);
    }
    timeRuler_->setTempo(tempo);
    // In clip view, bars count from the clip's beat 1 (#3651); on the timeline, the project's.
    const double beatOneDisplay =
        clip && relativeTimeMode_ ? magda::ClipOperations::midiBeatOne(*clip) -
                                        magda::ClipOperations::getMidiVisibleRange(*clip).startBeat
                                  : 0.0;
    timeRuler_->setBarOrigin(beatOneDisplay * 60.0 / tempo);

    // Get timeline length
    double timelineLength = 300.0;
    if (auto* controller = magda::TimelineController::getCurrent()) {
        timelineLength = controller->getState().timelineLength;
    }
    timeRuler_->setTimelineLength(timelineLength);

    // Set zoom and grid resolution (pixels per beat)
    timeRuler_->setZoom(horizontalZoom_);
    timeRuler_->setGridResolution(gridResolutionBeats_);
    timeRuler_->setSnapEnabled(snapEnabled_);

    // Set clip info for boundary drawing.
    // Looped clips show the loop region starting from bar 1 — the editor
    // displays the loop content, not the timeline position.
    if (clip) {
        if (clip->loopEnabled || clip->view == magda::ClipView::Session) {
            timeRuler_->setTimeOffset(0.0);
            timeRuler_->setClipLength(facadeTimelineLength(*clip, tempo));
        } else {
            timeRuler_->setTimeOffset(facadeTimelineStart(*clip, tempo));
            timeRuler_->setClipLength(facadeTimelineLength(*clip, tempo));
        }
    } else {
        timeRuler_->setTimeOffset(0.0);
        timeRuler_->setClipLength(0.0);
    }
    // A looped clip's ruler shows its content, not its edges. On the timeline, the other clips
    // shown are marked too; a session clip's start may go back to its content's first beat.
    // A looped clip's ruler shows its content, so its markers are its start and loop end.
    const bool markers = clip != nullptr;
    const bool looped = clip != nullptr && clip->loopEnabled;
    const bool session = clip != nullptr && clip->view == magda::ClipView::Session;
    timeRuler_->setClipMarkersEnabled(markers);
    std::optional<double> startFloor;
    std::optional<std::pair<double, double>> markerSpan;
    if (looped) {
        const auto fold = clip->midiFold();
        startFloor = 0.0;
        markerSpan = std::pair{fold.anchorBeats * 60.0 / tempo,
                               (fold.loopStartBeats + fold.loopLengthBeats) * 60.0 / tempo};
    } else if (session) {
        startFloor = -std::max(0.0, clip->midiFold().anchorBeats) * 60.0 / tempo;
    }
    timeRuler_->setClipStartFloor(startFloor);
    timeRuler_->setClipMarkerSpan(markerSpan);
    std::vector<std::pair<double, double>> others;
    if (markers && !looped && !session && !relativeTimeMode_) {
        for (const auto id : shownClipIds()) {
            const auto* other = magda::ClipManager::getInstance().getClip(id);
            if (other == nullptr || id == editingClipId_)
                continue;
            const double start = facadeTimelineStart(*other, tempo);
            others.emplace_back(start, start + facadeTimelineLength(*other, tempo));
        }
    }
    timeRuler_->setOtherClipSpans(std::move(others));

    // Update relative mode
    timeRuler_->setRelativeMode(relativeTimeMode_);

    // Set loop region markers and phase marker
    if (clip) {
        // A MIDI clip's loop is clip beats, so it converts to the ruler's
        // seconds through the project tempo rather than a source rate.
        const double secondsPerBeat = 60.0 / tempo;
        const auto fold = clip->midiFold();
        timeRuler_->setLoopRegion(fold.loopStartBeats * secondsPerBeat,
                                  fold.loopLengthBeats * secondsPerBeat, clip->loopEnabled);
        // The start flag marks a looped clip's start, so the ruler draws no phase marker.
        timeRuler_->setLoopPhaseMarker(0.0, false);
    } else {
        timeRuler_->setLoopRegion(0.0, 0.0, false);
        timeRuler_->setLoopPhaseMarker(0.0, false);
    }

    if (auto* controller = magda::TimelineController::getCurrent()) {
        const auto& state = controller->getState();
        timeRuler_->setPlayheadHandlePosition(
            rulerHandleSeconds(state.playhead.editPositionBeats, clip, tempo, relativeTimeMode_));
    }
}

// ============================================================================
// Relative time mode
// ============================================================================

void MidiEditorContent::setRelativeTimeMode(bool relative) {
    if (relativeTimeMode_ != relative) {
        relativeTimeMode_ = relative;
        updateGridSize();
        updateTimeRuler();
        scrollToClipStartForTimeMode();
        repaint();
    }
}

void MidiEditorContent::scrollToClipStartForTimeMode() {
    if (!viewport_)
        return;

    int scrollX = 0;
    const auto* clip = editingClipId_ != magda::INVALID_CLIP_ID
                           ? magda::ClipManager::getInstance().getClip(editingClipId_)
                           : nullptr;

    if (!relativeTimeMode_ && clip && clip->view != magda::ClipView::Session)
        scrollX = static_cast<int>(std::round(clip->placement.startBeat * horizontalZoom_));

    viewport_->setViewPosition(scrollX, viewport_->getViewPositionY());
    lastScrolledPlacementStartBeat_ =
        clip ? clip->placement.startBeat : std::numeric_limits<double>::quiet_NaN();
}

// ============================================================================
// ClipManagerListener defaults
// ============================================================================

void MidiEditorContent::clipsChanged() {
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (!clip) {
            editingClipId_ = magda::INVALID_CLIP_ID;
        }
    }
    updateGridSize();
    updateTimeRuler();
    repaint();
}

void MidiEditorContent::clipPropertyChanged(magda::ClipId clipId) {
    if (clipId == editingClipId_) {
        juce::Component::SafePointer<MidiEditorContent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, clipId]() {
            if (auto* self = safeThis.getComponent()) {
                const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
                const bool placementMoved =
                    clip && !self->relativeTimeMode_ &&
                    (std::isnan(self->lastScrolledPlacementStartBeat_) ||
                     std::abs(clip->placement.startBeat - self->lastScrolledPlacementStartBeat_) >
                         0.0001);

                self->applyClipGridSettings();
                self->updateGridSize();
                self->updateTimeRuler();
                if (placementMoved)
                    self->scrollToClipStartForTimeMode();
                self->repaint();
            }
        });
    }
}

// ============================================================================
// Multi-track overlay (ghost notes from other tracks, #1281)
// ============================================================================

void MidiEditorContent::showOverlayTracksMenu(juce::Component* anchor,
                                              std::function<void()> onChanged) {
    constexpr int CLEAR_ALL_ID = 9001;

    auto& trackManager = magda::TrackManager::getInstance();
    auto& clipManager = magda::ClipManager::getInstance();

    // The edited clip's track renders at full strength already
    magda::TrackId activeTrackId = magda::INVALID_TRACK_ID;
    if (const auto* clip = clipManager.getClip(editingClipId_))
        activeTrackId = clip->trackId;

    juce::PopupMenu menu;
    menu.addSectionHeader("Overlay Tracks");

    // One entry per other track that has MIDI clips, in its track colour
    std::vector<magda::TrackId> menuTracks;
    for (const auto& track : trackManager.getTracks()) {
        if (track.id == activeTrackId)
            continue;

        const auto isMidiClip = [&clipManager](magda::ClipId cid) {
            const auto* clip = clipManager.getClip(cid);
            return clip != nullptr && clip->isMidi();
        };
        const auto clipIds = clipManager.getClipsOnTrack(track.id);
        if (!std::ranges::any_of(clipIds, isMidiClip))
            continue;

        juce::PopupMenu::Item item(track.name);
        item.itemID = static_cast<int>(menuTracks.size()) + 1;
        item.isTicked = std::ranges::contains(overlayTrackIds_, track.id);
        item.colour = track.colour;
        menu.addItem(item);
        menuTracks.push_back(track.id);
    }

    if (menuTracks.empty()) {
        juce::PopupMenu::Item placeholder("No other MIDI tracks");
        placeholder.itemID = -2;
        placeholder.isEnabled = false;
        menu.addItem(placeholder);
    }

    menu.addSeparator();
    menu.addItem(CLEAR_ALL_ID, "Clear All", !overlayTrackIds_.empty());

    auto safeThis = juce::Component::SafePointer<MidiEditorContent>(this);
    auto safeAnchor = juce::Component::SafePointer<juce::Component>(anchor);

    auto options = juce::PopupMenu::Options();
    if (anchor)
        options = options.withTargetComponent(anchor);

    menu.showMenuAsync(
        options, [safeThis, safeAnchor, menuTracks, onChanged = std::move(onChanged)](int result) {
            if (!safeThis || result == 0 || result == -2)
                return;

            if (result == CLEAR_ALL_ID) {
                overlayTrackIds_.clear();
            } else if (result >= 1 && result <= static_cast<int>(menuTracks.size())) {
                const auto trackId = menuTracks[static_cast<size_t>(result - 1)];
                const auto it = std::ranges::find(overlayTrackIds_, trackId);
                if (it != overlayTrackIds_.end())
                    overlayTrackIds_.erase(it);
                else
                    overlayTrackIds_.push_back(trackId);
            } else {
                return;
            }

            safeThis->applyOverlayTracks();
            if (onChanged)
                onChanged();

            // Per-track toggles keep the menu session going (multi-select);
            // Clear All is a one-shot action
            if (result != CLEAR_ALL_ID)
                safeThis->showOverlayTracksMenu(safeAnchor.getComponent(), onChanged);
        });
}

// ============================================================================
// TimelineStateListener
// ============================================================================

void MidiEditorContent::timelineStateChanged(const magda::TimelineState& state,
                                             magda::ChangeFlags changes) {
    // Playhead changes
    if (magda::hasFlag(changes, magda::ChangeFlags::Playhead)) {
        // Auto-hide local edit cursor when playback starts
        if (state.playhead.isPlaying && localEditCursorPosition_ >= 0.0) {
            localEditCursorPosition_ = -1.0;
            blinkTimer_.stopTimer();
            editCursorBlinkVisible_ = true;
            setGridEditCursorPosition(-1.0, false);
            if (timeRuler_) {
                timeRuler_->setEditCursorPosition(-1.0, false);
            }
        }

        const auto* editClip = (editingClipId_ != magda::INVALID_CLIP_ID)
                                   ? magda::ClipManager::getInstance().getClip(editingClipId_)
                                   : nullptr;
        double bpm = state.tempo.bpm;
        if (!isValidBpm(bpm))
            bpm = DEFAULT_BPM;

        // Grids receive the real transport beat. Session grids map each selected clip's own
        // elapsed playhead below; they never fabricate a timeline position from it.
        const double playheadBeat =
            state.playhead.isPlaying ? state.playhead.playbackPositionBeats : -1.0;

        setGridPlayheadBeat(playheadBeat);
        if (timeRuler_) {
            std::optional<double> rulerSeconds;
            if (editClip && playheadBeat >= 0.0) {
                if (editClip->view == magda::ClipView::Session) {
                    if (editClip->sessionPlayheadPos >= 0.0)
                        rulerSeconds =
                            rulerSecondsForSessionBeat(editClip->sessionPlayheadPos * bpm / 60.0,
                                                       *editClip, bpm, relativeTimeMode_);
                } else {
                    rulerSeconds = rulerSecondsForTimelineBeat(playheadBeat, *editClip, bpm,
                                                               relativeTimeMode_);
                }
            }
            timeRuler_->setPlayheadPosition(rulerSeconds.value_or(-1.0));
            timeRuler_->setPlayheadHandlePosition(rulerHandleSeconds(
                state.playhead.editPositionBeats, editClip, bpm, relativeTimeMode_));
        }
    }

    // Edit cursor: MIDI editor uses its own local cursor, but clears it
    // when the global cursor is explicitly hidden (e.g. Escape key).
    if (magda::hasFlag(changes, magda::ChangeFlags::Selection)) {
        if (state.editCursorPosition < 0.0 && localEditCursorPosition_ >= 0.0) {
            localEditCursorPosition_ = -1.0;
            blinkTimer_.stopTimer();
            editCursorBlinkVisible_ = true;
            setGridEditCursorPosition(-1.0, false);
            if (timeRuler_) {
                timeRuler_->setEditCursorPosition(-1.0, false);
            }
        }
    }

    // Tempo or timeline length changes — update ruler and grid
    // Note: do NOT respond to arrangement Zoom changes here;
    // the MIDI editor has its own independent zoom.
    if (magda::hasFlag(changes, magda::ChangeFlags::Tempo) ||
        magda::hasFlag(changes, magda::ChangeFlags::Timeline)) {
        updateTimeRuler();
        updateGridSize();
        repaint();
    }
}

// ============================================================================
// Grid resolution
// ============================================================================

void MidiEditorContent::updateGridResolution() {
    // Only auto-compute when the clip's autoGrid is enabled;
    // otherwise leave gridResolutionBeats_ at the manual value set by applyClipGridSettings.
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (clip && !clip->gridAutoGrid) {
            return;  // Manual grid — don't overwrite
        }
    }

    constexpr int minPixelSpacing = 20;
    double frac = magda::GridConstants::findBeatSubdivision(horizontalZoom_, projectSignatureBeat(),
                                                            minPixelSpacing);
    double newResolution = (frac > 0.0) ? frac : projectSignatureBeat();

    if (newResolution != gridResolutionBeats_) {
        gridResolutionBeats_ = newResolution;
        onGridResolutionChanged();

        // Notify BottomPanel to update its num/den display
        if (onAutoGridDisplayChanged) {
            const auto [num, den] = magda::GridConstants::noteFraction(gridResolutionBeats_);
            onAutoGridDisplayChanged(num, den);
        }
    }
}

void MidiEditorContent::setBeatOne(magda::ClipId clipId, double contentBeat) {
    magda::UndoManager::getInstance().executeCommand(
        std::make_unique<magda::SetClipPropertyCommand>(
            clipId, "Set 1 Here", [contentBeat](auto& clips, magda::ClipId id) {
                clips.setMidiBeatOne(id, contentBeat);
            }));
}

double MidiEditorContent::gridOriginBeats(magda::ClipId clipId) const {
    const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
    return clip && relativeTimeMode_ ? magda::ClipOperations::midiBeatOne(*clip) : 0.0;
}

double MidiEditorContent::rulerBeat(double displaySeconds, double bpm) const {
    const double beat = displaySeconds * bpm / 60.0;
    if (!snapEnabled_ || gridResolutionBeats_ <= 0.0)
        return beat;
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    const double origin = clip && relativeTimeMode_
                              ? magda::ClipOperations::midiBeatOne(*clip) -
                                    magda::ClipOperations::getMidiVisibleRange(*clip).startBeat
                              : 0.0;
    const double gridBeat =
        origin + std::round((beat - origin) / gridResolutionBeats_) * gridResolutionBeats_;
    return std::abs(gridBeat - beat) < 1e-6 ? gridBeat : beat;
}

double MidiEditorContent::snapBeatToGrid(double beat) const {
    if (!snapEnabled_ || gridResolutionBeats_ <= 0.0) {
        return beat;
    }
    return std::round(beat / gridResolutionBeats_) * gridResolutionBeats_;
}

// ============================================================================
// Per-clip grid settings
// ============================================================================

void MidiEditorContent::applyClipGridSettings() {
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (clip) {
            snapEnabled_ = clip->gridSnapEnabled;

            if (clip->gridAutoGrid) {
                // Auto-compute from zoom
                constexpr int minPixelSpacing = 20;
                double frac = magda::GridConstants::findBeatSubdivision(
                    horizontalZoom_, projectSignatureBeat(), minPixelSpacing);
                gridResolutionBeats_ = (frac > 0.0) ? frac : projectSignatureBeat();
            } else {
                // Manual: compute from numerator/denominator
                gridResolutionBeats_ =
                    (4.0 * clip->gridNumerator) / static_cast<double>(clip->gridDenominator);
            }
            // Always push to grid component (snap or resolution may have changed)
            onGridResolutionChanged();
            return;
        }
    }

    // No clip — fall back to auto-compute from zoom
    constexpr int minPixelSpacing = 20;
    double frac = magda::GridConstants::findBeatSubdivision(horizontalZoom_, projectSignatureBeat(),
                                                            minPixelSpacing);
    gridResolutionBeats_ = (frac > 0.0) ? frac : projectSignatureBeat();
    onGridResolutionChanged();
}

void MidiEditorContent::setGridSettingsFromUI(bool autoGrid, int numerator, int denominator) {
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        magda::ClipManager::getInstance().setClipGridSettings(editingClipId_, autoGrid, numerator,
                                                              denominator);
        // applyClipGridSettings() will be called from clipPropertyChanged callback
    }
}

void MidiEditorContent::setSnapEnabledFromUI(bool enabled) {
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        magda::ClipManager::getInstance().setClipSnapEnabled(editingClipId_, enabled);
        snapEnabled_ = enabled;
        if (timeRuler_)
            timeRuler_->setSnapEnabled(snapEnabled_);
    }
}

// ============================================================================
// Velocity lane
// ============================================================================

void MidiEditorContent::setupVelocityLane() {
    velocityLane_ = std::make_unique<magda::VelocityLaneComponent>();
    velocityLane_->setLeftPadding(GRID_LEFT_PADDING);
    velocityLane_->onVelocityChanged = [this](magda::ClipId clipId, size_t noteIndex,
                                              int newVelocity) {
        auto cmd =
            std::make_unique<magda::SetMidiNoteVelocityCommand>(clipId, noteIndex, newVelocity);
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        onVelocityEdited();
    };
    velocityLane_->onMultiVelocityChanged = [this](magda::ClipId clipId,
                                                   std::vector<std::pair<size_t, int>> velocities) {
        auto cmd = std::make_unique<magda::SetMultipleNoteVelocitiesCommand>(clipId,
                                                                             std::move(velocities));
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        onVelocityEdited();
    };
    addChildComponent(velocityLane_.get());
}

void MidiEditorContent::updateVelocityLane() {
    if (!velocityLane_)
        return;

    velocityLane_->setClip(editingClipId_);
    velocityLane_->setPixelsPerBeat(horizontalZoom_);
    velocityLane_->setRelativeMode(relativeTimeMode_);

    const auto* clip = editingClipId_ != magda::INVALID_CLIP_ID
                           ? magda::ClipManager::getInstance().getClip(editingClipId_)
                           : nullptr;

    if (clip) {
        velocityLane_->setClipStartBeats(clip->placement.startBeat);
    } else {
        velocityLane_->setClipStartBeats(0.0);
    }

    if (viewport_) {
        velocityLane_->setScrollOffset(viewport_->getViewPositionX());
    }
}

void MidiEditorContent::onVelocityEdited() {
    if (velocityLane_) {
        velocityLane_->refreshNotes();
    }
}

void MidiEditorContent::setVelocityLaneSelectedNotes(const std::vector<size_t>& indices) {
    if (velocityLane_) {
        velocityLane_->setSelectedNoteIndices(indices);
    }
    if (midiDrawer_ && midiDrawer_->getVelocityLane()) {
        midiDrawer_->getVelocityLane()->setSelectedNoteIndices(indices);
    }
    if (midiDrawer_)
        midiDrawer_->setSelectedNoteIndices(indices);
}

// ============================================================================
// MIDI Drawer (stacked lanes: velocity + CC + pitchbend)
// ============================================================================

void MidiEditorContent::setupMidiDrawer() {
    midiDrawer_ = std::make_unique<magda::MidiDrawerComponent>();
    midiDrawer_->setLeftPadding(GRID_LEFT_PADDING);

    // Wire velocity callbacks through the drawer's velocity lane
    auto* velLane = midiDrawer_->getVelocityLane();
    if (velLane) {
        velLane->onVelocityChanged = [this](magda::ClipId clipId, size_t noteIndex,
                                            int newVelocity) {
            auto cmd =
                std::make_unique<magda::SetMidiNoteVelocityCommand>(clipId, noteIndex, newVelocity);
            magda::UndoManager::getInstance().executeCommand(std::move(cmd));
            onVelocityEdited();
        };
        velLane->onMultiVelocityChanged = [this](magda::ClipId clipId,
                                                 std::vector<std::pair<size_t, int>> velocities) {
            auto cmd = std::make_unique<magda::SetMultipleNoteVelocitiesCommand>(
                clipId, std::move(velocities));
            magda::UndoManager::getInstance().executeCommand(std::move(cmd));
            onVelocityEdited();
        };
    }

    midiDrawer_->onResizeDrag = [this](int newHeight) {
        int clamped = juce::jlimit(MIN_DRAWER_HEIGHT, MAX_DRAWER_HEIGHT, newHeight);
        if (clamped != drawerHeight_) {
            drawerHeight_ = clamped;
            resized();
        }
    };

    // Adding a CC lane switches the lane to CC, so both paths sync the shared mode.
    midiDrawer_->setLaneMode(laneMode_);
    const auto syncLaneMode = [this]() {
        laneMode_ = midiDrawer_->getLaneMode();
        onLaneModeChanged(laneMode_);
    };
    midiDrawer_->onLaneModeChanged = [syncLaneMode](auto) { syncLaneMode(); };
    midiDrawer_->onLanesChanged = syncLaneMode;

    addChildComponent(midiDrawer_.get());
}

void MidiEditorContent::setVelocityDrawerVisible(bool visible) {
    if (velocityDrawerOpen_ != visible) {
        velocityDrawerOpen_ = visible;
        updateVelocityLane();
        resized();
        repaint();
    }
}

void MidiEditorContent::refreshLaneDrawer() {
    if (midiDrawer_ && midiDrawer_->getLaneMode() != laneMode_)
        midiDrawer_->setLaneMode(laneMode_);
    onLaneModeChanged(laneMode_);
    updateVelocityLane();
    resized();
    repaint();
}

void MidiEditorContent::updateMidiDrawer() {
    if (!midiDrawer_)
        return;

    midiDrawer_->setClip(editingClipId_);
    midiDrawer_->setPixelsPerBeat(horizontalZoom_);
    midiDrawer_->setRelativeMode(relativeTimeMode_);

    const auto* clip = editingClipId_ != magda::INVALID_CLIP_ID
                           ? magda::ClipManager::getInstance().getClip(editingClipId_)
                           : nullptr;

    if (clip) {
        midiDrawer_->setClipStartBeats(clip->placement.startBeat);
    } else {
        midiDrawer_->setClipStartBeats(0.0);
    }

    if (viewport_) {
        midiDrawer_->setScrollOffset(viewport_->getViewPositionX());
    }
}

}  // namespace magda::daw::ui
