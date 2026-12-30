// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackContentPanel.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <tuple>
#include <unordered_set>

#include "../../interaction/ArrangementHitTester.hpp"
#include "../../panels/state/PanelController.hpp"
#include "../../state/ModeContent.hpp"
#include "../../state/TimelineEvents.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/CursorManager.hpp"
#include "../../themes/FontManager.hpp"
#include "../../utils/SelectionPolicy.hpp"
#include "../../utils/TimelineUtils.hpp"
#include "../../views/ArrangementViewportPolicy.hpp"
#include "../automation/AutomationLaneComponent.hpp"
#include "../clips/ClipComponent.hpp"
#include "../clips/ClipNotePainter.hpp"
#include "../common/EditTool.hpp"
#include "../common/InternalFileDrag.hpp"
#include "../common/Toast.hpp"
#include "TrackControlsPolicy.hpp"
#include "core/AutomationCommands.hpp"
#include "core/ClipCommands.hpp"
#include "core/ClipOcclusion.hpp"
#include "core/ClipPlacementPolicy.hpp"
#include "core/PasteTargetResolver.hpp"
#include "core/PresetDrops.hpp"
#include "core/PresetManager.hpp"
#include "core/SelectionManager.hpp"
#include "core/TempoUtils.hpp"
#include "core/TrackCommands.hpp"
#include "core/UndoManager.hpp"
#include "project/ProjectManager.hpp"
#include "ui/components/common/HelpText.hpp"
#include "ui/utils/AudioFileTypes.hpp"

namespace magda {

namespace {

// A preset dropped on the arrangement makes a track of its own, as a dropped device does.
void addTracksFromPresets(const std::vector<PresetManager::PresetRef>& presets) {
    for (const auto& failure : createTracksFromPresets(presets))
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, failure.errorTitle,
                                               failure.error);
}

// Point the bottom panel at the right editor for a newly selected clip. It
// deliberately never touches the panel's collapsed state: selecting a clip is
// not a request to reopen a panel the user collapsed (issue #1963). Only
// explicit "open the editor" gestures (clip double-click, session-slot open)
// may expand it.
void focusClipEditorTab(ClipId clipId) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr)
        return;

    // MIDI clips are left alone — BottomPanel's clipSelectionChanged handles
    // the PianoRoll vs DrumGrid choice, respecting the user's preference.
    if (clip->isAudio()) {
        daw::ui::PanelController::getInstance().setActiveTabByType(
            daw::ui::PanelLocation::Bottom, daw::ui::PanelContentType::WaveformEditor);
    }
}

using DrawOrder = std::tuple<int, double, ClipId>;

/**
 * @brief Bottom-to-top draw order: the lane's stacking order (#2003), so the clip on top is heard.
 *
 * Start beat breaks ties, keeping a later clip above the one it crossfades into (#1499).
 */
DrawOrder clipDrawOrder(const ClipInfo& clip) {
    return {clip.stackOrder, clip.placement.startBeat, clip.id};
}

}  // namespace

TrackContentPanel::TrackContentPanel() {
    timelineLengthBeats_ = TempoState{}.beatsPerBar() *
                           ProjectManager::getInstance().getCurrentProjectInfo().timelineLengthBars;

    // Set up the component
    setSize(1000, 200);
    setOpaque(true);
    setWantsKeyboardFocus(true);

    // Register as TrackManager listener
    TrackManager::getInstance().addListener(this);

    // Register as ClipManager listener
    ClipManager::getInstance().addListener(this);
    Config::getInstance().addListener(this);

    // Register as SelectionManager listener so multi-track selection drives
    // lane highlights, not just the single selectedTrackIndex.
    SelectionManager::getInstance().addListener(this);

    // Register as ViewModeController listener
    ViewModeController::getInstance().addListener(this);
    if (const auto mode = ViewModeController::getInstance().getViewMode(); showsTimeline(mode))
        currentViewMode_ = mode;

    // Register as AutomationManager listener
    AutomationManager::getInstance().addListener(this);

    EditToolState::arrangement().addChangeListener(this);
    TrackRowExtensions::getInstance().addChangeListener(this);

    // Build tracks from TrackManager
    tracksChanged();

    // Build clips from ClipManager
    rebuildClipComponents();
}

TrackContentPanel::~TrackContentPanel() {
    // Stop timer for edit cursor blinking
    stopTimer();

    // Unregister from TrackManager
    TrackManager::getInstance().removeListener(this);

    // Unregister from ClipManager
    ClipManager::getInstance().removeListener(this);
    Config::getInstance().removeListener(this);

    // Unregister from SelectionManager
    SelectionManager::getInstance().removeListener(this);

    // Unregister from ViewModeController
    ViewModeController::getInstance().removeListener(this);

    // Unregister from AutomationManager
    AutomationManager::getInstance().removeListener(this);

    EditToolState::arrangement().removeChangeListener(this);
    TrackRowExtensions::getInstance().removeChangeListener(this);

    // Unregister from controller if we have one
    if (timelineController) {
        timelineController->removeListener(this);
    }
}

void TrackContentPanel::viewModeChanged(ViewMode mode, const AudioEngineProfile& /*profile*/) {
    if (!showsTimeline(mode) || mode == currentViewMode_)
        return;  // The arrangement is hidden in that mode; see MainView::viewModeChanged.
    currentViewMode_ = mode;
    tracksChanged();  // Rebuild with new visibility settings
}

std::vector<ClipInfo> TrackContentPanel::previewLaneClips(TrackId trackId) const {
    auto& clipManager = ClipManager::getInstance();

    const auto isDraggingFromThisLane = [&](const auto& comp) {
        if (!comp->isCurrentlyDragging())
            return false;
        const auto* clip = clipManager.getClip(comp->getClipId());
        return clip != nullptr && clip->trackId == trackId;
    };
    const bool laneIsDragging = std::ranges::any_of(clipComponents_, isDraggingFromThisLane);
    if (!laneIsDragging)
        return {};

    std::vector<ClipInfo> lane;
    std::unordered_set<ClipId> placed;
    std::unordered_set<ClipId> movingWith;
    bool keepsOverlap = false;
    for (ClipId id : clipManager.getClipsOnTrack(trackId, ClipView::Arrangement)) {
        const auto* clip = clipManager.getClip(id);
        if (clip == nullptr)
            continue;

        ClipInfo previewed = *clip;
        for (const auto& comp : clipComponents_) {
            if (comp->getClipId() != id)
                continue;
            double startBeat = 0.0;
            double lengthBeats = 0.0;
            if (comp->previewPlacementBeats(tempoBPM, startBeat, lengthBeats))
                previewed.setPlacementBeats(startBeat, lengthBeats);
            if (comp->movesOnDrop()) {
                for (ClipId other : clipManager.getClipsOnTrack(trackId, ClipView::Arrangement))
                    if (const auto* o = clipManager.getClip(other);
                        o != nullptr && other != id && overlapPlaysThrough(*clip, *o))
                        movingWith.insert(other);
            }
            if (comp->placesOnDrop()) {
                placed.insert(id);
                keepsOverlap = keepsOverlap || comp->dropKeepsOverlap();
                // Clips dragged together never trim each other.
                if (comp->isPartOfMultiSelection())
                    for (ClipId selected : SelectionManager::getInstance().getSelectedClips())
                        placed.insert(selected);
            }
            break;
        }
        lane.push_back(std::move(previewed));
    }
    // Drawn as the drop will leave it: trimmed, or crossfading under Cmd (#3664).
    previewDropOutcome(lane, placed, keepsOverlap, movingWith);
    return lane;
}

void TrackContentPanel::repaintClipsOnTrack(TrackId trackId) {
    auto& clipManager = ClipManager::getInstance();
    for (auto& clipComp : clipComponents_) {
        const auto* clip = clipManager.getClip(clipComp->getClipId());
        if (clip != nullptr && clip->trackId == trackId)
            clipComp->repaint();
    }
}

void TrackContentPanel::repaintVisible() {
    if (auto* viewport = findParentComponentOfClass<juce::Viewport>()) {
        repaint(juce::Rectangle<int>(viewport->getViewPositionX(), viewport->getViewPositionY(),
                                     viewport->getViewWidth(), viewport->getViewHeight()));
    } else {
        juce::Component::repaint();
    }
}

// Clip a repaint rect to only the visible viewport portion (avoids invalidating
// e.g. a 65000px-wide track lane when only 1200px is on screen).
void TrackContentPanel::repaintVisiblePortion(const juce::Rectangle<int>& rect) {
    if (auto* viewport = findParentComponentOfClass<juce::Viewport>()) {
        auto visibleArea =
            juce::Rectangle<int>(viewport->getViewPositionX(), viewport->getViewPositionY(),
                                 viewport->getViewWidth(), viewport->getViewHeight());
        auto clipped = rect.getIntersection(visibleArea);
        if (!clipped.isEmpty())
            repaint(clipped);
    } else {
        repaint(rect);
    }
}

void TrackContentPanel::tracksChanged() {
    groupExtentCacheDirty_ = true;
    // Rebuild track lanes from TrackManager
    trackLanes.clear();
    visibleTrackIds_.clear();
    selectedTrackIndex = -1;

    // Build visible tracks list (respecting hierarchy)
    auto& trackManager = TrackManager::getInstance();
    auto topLevelTracks = trackManager.getVisibleTopLevelTracks(currentViewMode_);

    // Helper lambda to add track and its visible children recursively
    std::function<void(TrackId, int)> addTrackRecursive = [&](TrackId trackId, int depth) {
        const auto* track = trackManager.getTrack(trackId);
        if (!track || !track->isVisibleIn(currentViewMode_))
            return;

        if (!occupiesArrangementRow(track->type))
            return;  // Rendered in the aux strip instead — see the predicate.

        visibleTrackIds_.push_back(trackId);

        auto lane = std::make_unique<TrackLane>();
        // Use height from view settings
        lane->height = track->viewSettings.getHeight(currentViewMode_);
        lane->accessoryHeight = TrackRowExtensions::getInstance().accessoryHeight(trackId);
        trackLanes.push_back(std::move(lane));

        // Add children if group is not collapsed
        if (track->hasChildren() && !track->isCollapsedIn(currentViewMode_)) {
            for (auto childId : track->childIds) {
                addTrackRecursive(childId, depth + 1);
            }
        }
    };

    // Add all visible top-level tracks (and their children)
    for (auto trackId : topLevelTracks) {
        addTrackRecursive(trackId, 0);
    }

    syncOverlays();
    resized();
    // The visible-track set just changed (track add/remove/reorder, group
    // collapse/expand). rebuildClipComponents only creates components for clips
    // on currently-visible tracks, so a clip on a collapsed group's child has
    // no component. Rebuild here rather than only repositioning, otherwise a
    // child clip whose component was dropped while collapsed never reappears on
    // expand (it keeps playing from the model — the lane just looks empty).
    rebuildClipComponents();
    repaintVisible();
}

void TrackContentPanel::setController(TimelineController* controller) {
    // Unregister from old controller
    if (timelineController) {
        timelineController->removeListener(this);
    }

    timelineController = controller;

    // Register with new controller
    if (timelineController) {
        timelineController->addListener(this);

        // Sync initial state
        const auto& state = timelineController->getState();
        timelineLengthBeats_ = state.timelineLengthBeats;
        currentZoom = state.zoom.horizontalZoom;
        scrollX_ = state.zoom.scrollX;
        displayMode = state.display.timeDisplayMode;
        tempoBPM = state.tempo.bpm;
        timeSignatureNumerator = state.tempo.timeSignatureNumerator;
        timeSignatureDenominator = state.tempo.timeSignatureDenominator;
        markers_ = state.markers;

        repaintVisible();
    }
}

// ===== TimelineStateListener Implementation =====

void TrackContentPanel::timelineStateChanged(const TimelineState& state, ChangeFlags changes) {
    bool needsRepaint = false;

    // Zoom/scroll changes
    if (hasFlag(changes, ChangeFlags::Zoom) || hasFlag(changes, ChangeFlags::Scroll)) {
        currentZoom = state.zoom.horizontalZoom;
        // A drag under a held button sees the scroll only on its next drag event.
        if (scrollX_ != state.zoom.scrollX &&
            juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown())
            juce::Desktop::getInstance().getMainMouseSource().triggerFakeMove();
        scrollX_ = state.zoom.scrollX;
        needsRepaint = true;
    }

    // General cache sync with dirty checks
    if (timelineLengthBeats_ != state.timelineLengthBeats) {
        timelineLengthBeats_ = state.timelineLengthBeats;
        needsRepaint = true;
    }
    if (displayMode != state.display.timeDisplayMode) {
        displayMode = state.display.timeDisplayMode;
        needsRepaint = true;
    }
    if (hasFlag(changes, ChangeFlags::Markers)) {
        markers_ = state.markers;
        needsRepaint = true;
    }

    // Tempo affects non-musical-mode clip widths (length * bpm / 60 * ppb)
    if (tempoBPM != state.tempo.bpm) {
        tempoBPM = state.tempo.bpm;
        needsRepaint = true;
    }

    // A time selection appearing, moving, or clearing swaps the hover cursor
    // (grab hand over the selection body) without any mouse movement — e.g.
    // Escape or a programmatic clear. Recompute from the hit tester (#1720).
    if (hasFlag(changes, ChangeFlags::Selection)) {
        refreshCursorFromMouse();
    }
    timeSignatureNumerator = state.tempo.timeSignatureNumerator;
    timeSignatureDenominator = state.tempo.timeSignatureDenominator;

    // Manage edit cursor blink timer (unconditional)
    if (state.editCursorBeats >= 0) {
        editCursorBlinkVisible_ = true;
        if (!isTimerRunning()) {
            startTimer(EDIT_CURSOR_BLINK_MS);
        }
    } else {
        if (isTimerRunning()) {
            stopTimer();
        }
    }

    // Playhead advancing during recording drives the live preview animation.
    // paintRecordingPreviews self-schedules the next repaint via a bounded
    // previewUnion rect once it runs, so we only need a one-shot wake when
    // previews first become active. Repainting on every Playhead tick while
    // recording would invalidate the whole viewport unnecessarily.
    if (hasFlag(changes, ChangeFlags::Playhead)) {
        const bool hasRecordingPreviews = state.playhead.isRecording && audioEngine_ &&
                                          !audioEngine_->getRecordingPreviews().empty();
        if (hasRecordingPreviews && !recordingPreviewWakeIssued_)
            repaintVisible();
        recordingPreviewWakeIssued_ = hasRecordingPreviews;
    }

    // Edit cursor position changed — repaint immediately (bounded to cursor strip)
    if (hasFlag(changes, ChangeFlags::Selection)) {
        editCursorBlinkVisible_ = true;
        // Restart timer so blink phase begins from now
        if (state.editCursorBeats >= 0) {
            stopTimer();
            startTimer(EDIT_CURSOR_BLINK_MS);
        }
        // Bounded repaint: just the cursor strip on the selected track
        if (selectedTrackIndex >= 0 && selectedTrackIndex < static_cast<int>(trackLanes.size())) {
            int cursorX = beatsToPixel(state.editCursorBeats);
            auto trackArea = getTrackLaneArea(selectedTrackIndex);
            repaint(juce::Rectangle<int>(cursorX - 3, trackArea.getY(), 6, trackArea.getHeight()));
        }
    }

    if (needsRepaint) {
        updateClipComponentPositions();
        resized();
        repaintVisible();
    }
}

void TrackContentPanel::rebuildGroupExtentCache() {
    groupExtentCache_.clear();
    auto& clipManager = ClipManager::getInstance();
    auto& trackManager = TrackManager::getInstance();

    for (auto trackId : visibleTrackIds_) {
        auto* trackInfo = trackManager.getTrack(trackId);
        if (!trackInfo || !trackInfo->isGroup())
            continue;

        GroupExtent extent;
        auto descendants = trackManager.getAllDescendants(trackId);
        for (auto childId : descendants) {
            for (auto clipId : clipManager.getClipsOnTrack(childId)) {
                const auto* clip = clipManager.getClip(clipId);
                if (clip && clip->view == ClipView::Arrangement) {
                    const double clipStart = clip->placement.startBeat;
                    const double clipEnd = clip->placement.endBeat();
                    if (!extent.hasClips) {
                        extent.earliest = clipStart;
                        extent.latest = clipEnd;
                        extent.hasClips = true;
                    } else {
                        extent.earliest = std::min(extent.earliest, clipStart);
                        extent.latest = std::max(extent.latest, clipEnd);
                    }
                }
            }
        }
        groupExtentCache_[trackId] = extent;
    }
    groupExtentCacheDirty_ = false;
}

void TrackContentPanel::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getColour(ActiveTheme::TRACK_BACKGROUND));

    // Rebuild group extent cache if dirty (at most once per paint)
    if (groupExtentCacheDirty_)
        rebuildGroupExtentCache();

    // Grid is now drawn by GridOverlayComponent in MainView
    // This component only draws track lanes with horizontal separators
    auto& sel = SelectionManager::getInstance();
    for (size_t i = 0; i < trackLanes.size(); ++i) {
        auto laneArea = getTrackLaneArea(static_cast<int>(i));
        if (laneArea.intersects(g.getClipBounds())) {
            // Highlight every track that's part of the current selection
            // (single or multi), not just the primary one — so multi-selected
            // lanes match the multi-selected headers visually.
            const bool laneSelected =
                i < visibleTrackIds_.size() && sel.isTrackSelected(visibleTrackIds_[i]);
            paintTrackLane(g, *trackLanes[i], laneArea, laneSelected, static_cast<int>(i));
        }
        if (const auto strip = getAccessoryStripArea(static_cast<int>(i));
            strip.intersects(g.getClipBounds())) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TRACK_BACKGROUND).withAlpha(0.7f));
            g.fillRect(strip.getIntersection(g.getClipBounds()));
            g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
            g.drawRect(strip, 1);
        }
    }
}

juce::RectangleList<int> TrackContentPanel::getVisibleClipBounds(
    juce::Rectangle<int> within) const {
    juce::RectangleList<int> bounds;
    // Each clip clears its whole lane height, so no grid stubs show in the lane's margins.
    for (const auto& clip : clipComponents_) {
        if (clip == nullptr || !clip->isVisible())
            continue;
        auto area = clip->getBounds();
        // A clip sits 2 px inside its lane (updateClipComponentPositions).
        if (!area.expanded(0, 2).intersects(within))
            continue;
        if (const int lane = getTrackIndexAtY(area.getCentreY()); lane >= 0) {
            const auto laneArea = getTrackLaneArea(lane);
            area = area.withTop(laneArea.getY()).withBottom(laneArea.getBottom());
        }
        bounds.add(area);
    }
    return bounds;
}

void TrackContentPanel::paintOverChildren(juce::Graphics& g) {
    const auto& projectDefaults = ProjectManager::getInstance().getCurrentProjectInfo().defaults;

    // A copy or cross-track move lands on top of the clips it covers, so its preview does too.
    paintClipGhosts(g);

    // Draw marker guide lines above clips so cue points remain visible in the arrangement.
    paintMarkerGuides(g);

    // Draw recording previews on top of any existing clip components
    paintRecordingPreviews(g);

    paintClipDrawPreview(g);

    // Draw edit cursor line on top of clips
    paintEditCursor(g);

    // Draw marquee selection rectangle on top of everything
    paintMarqueeRect(g);

    // Plugin drop: no content-area feedback — the track header highlight is enough

    // Draw drop indicator for file drag-and-drop
    if (showDropIndicator_) {
        int dropX = beatsToPixel(dropInsertBeat_);

        if (dropTargetTrackIndex_ >= 0 &&
            dropTargetTrackIndex_ < static_cast<int>(trackLanes.size())) {
            // Dropping on an existing track — line spans that track (append mode).
            int trackY = getTrackYPosition(dropTargetTrackIndex_);
            int trackHeight = getTrackHeight(dropTargetTrackIndex_);

            g.setColour(juce::Colours::yellow.withAlpha(0.8f));
            g.drawLine(static_cast<float>(dropX), static_cast<float>(trackY),
                       static_cast<float>(dropX), static_cast<float>(trackY + trackHeight), 2.0f);
        } else if (!fileDropGhosts_.empty()) {
            // Dropping files on empty area: ghost one clip preview per imported
            // clip, each on its own phantom track row below the existing tracks.
            // The ghost starts at the drop insertion time (never before it) and
            // its width matches the file duration so the user can judge layout.
            const int numGhosts = static_cast<int>(fileDropGhosts_.size());
            const int topY = getTotalTracksHeight();
            const int ghostHeight = DEFAULT_TRACK_HEIGHT;
            const int baseIndex = TrackManager::getInstance().getNumTracks();

            for (int i = 0; i < numGhosts; ++i) {
                const int y0 = topY + i * ghostHeight;
                const int y1 = y0 + ghostHeight;

                const auto tint = juce::Colour(projectDefaults.colourForIndex(baseIndex + i));

                // Ghost clip: starts at dropX, as long as the import will make it.
                const double durationBeats = fileDropGhosts_[static_cast<size_t>(i)].durationBeats;
                int clipEndX = beatsToPixel(dropInsertBeat_ + durationBeats);
                int clipW = juce::jmax(4, clipEndX - dropX);

                const auto clipRect = cutToView({dropX, y0 + 2, clipW, ghostHeight - 4});
                g.setColour(tint.withAlpha(0.25f));
                g.fillRect(clipRect);
                g.setColour(tint.withAlpha(0.9f));
                g.drawRect(clipRect, 1);

                const auto name = fileDropGhosts_[static_cast<size_t>(i)].name;
                g.setColour(tint.brighter(0.3f));
                g.setFont(FontManager::getInstance().getUIFontBold(12.0f));
                g.drawFittedText(name, clipRect.reduced(6, 4), juce::Justification::centredLeft, 1);

                // Insertion marker (left edge of the clip).
                g.setColour(tint.withAlpha(0.9f));
                g.drawLine(static_cast<float>(dropX), static_cast<float>(y0),
                           static_cast<float>(dropX), static_cast<float>(y1), 2.0f);
            }
        } else {
            // Non-audio drop on empty area (e.g. MIDI-only) — simple insertion
            // line only, no clip-shaped ghosts.
            const int topY = getTotalTracksHeight();
            const int bottomY = topY + DEFAULT_TRACK_HEIGHT;
            g.setColour(juce::Colours::yellow.withAlpha(0.8f));
            g.drawLine(static_cast<float>(dropX), static_cast<float>(topY),
                       static_cast<float>(dropX), static_cast<float>(bottomY), 2.0f);
        }
    }
}

void TrackContentPanel::resized() {
    // As wide as the view (#3569); the height matches the content exactly, since
    // jmax with getHeight() would never shrink and leave phantom scroll space.
    const int contentHeight = arrangement_viewport::panelHeight(getTotalTracksHeight(), minHeight_);
    setSize(viewWidth_ > 0 ? viewWidth_ : getWidth(), contentHeight);

    // Re-position lane viewports with the current (possibly updated) width.
    // This is needed because lane viewports are sized to getWidth() which may
    // change when the panel is first laid out or when the window is resized.
    updateAutomationLanePositions();
    layoutOverlays();
}

void TrackContentPanel::selectTrack(int index) {
    if (index >= 0 && index < static_cast<int>(trackLanes.size())) {
        int oldIndex = selectedTrackIndex;
        selectedTrackIndex = index;

        if (onTrackSelected) {
            onTrackSelected(index);
        }

        // Bounded repaint: old and new track lanes only (clipped to visible viewport)
        if (oldIndex >= 0 && oldIndex < static_cast<int>(trackLanes.size()))
            repaintVisiblePortion(getTrackLaneArea(oldIndex));
        repaintVisiblePortion(getTrackLaneArea(index));
    }
}

void TrackContentPanel::trackSelectionChanged(TrackId trackId) {
    int oldIndex = selectedTrackIndex;
    selectedTrackIndex = -1;
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        if (visibleTrackIds_[i] == trackId) {
            selectedTrackIndex = static_cast<int>(i);
            break;
        }
    }
    // Bounded repaint: old and new track lanes only (clipped to visible viewport)
    if (oldIndex >= 0 && oldIndex < static_cast<int>(trackLanes.size()))
        repaintVisiblePortion(getTrackLaneArea(oldIndex));
    if (selectedTrackIndex >= 0)
        repaintVisiblePortion(getTrackLaneArea(selectedTrackIndex));
}

void TrackContentPanel::trackPropertyChanged(int trackId) {
    overlays_.trackChanged(trackId);
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (track == nullptr)
        return;
    // A volume or pan change draws nothing here: only the lane whose look changed repaints (#3747).
    const LaneLook look{track->type, track->frozen, track->playbackMode, track->colour.getARGB()};
    const auto [cached, added] = laneLooks_.try_emplace(trackId, look);
    if (!added && cached->second == look)
        return;
    cached->second = look;
    if (const auto row = std::ranges::find(visibleTrackIds_, trackId);
        row != visibleTrackIds_.end())
        repaint(getTrackLaneArea(static_cast<int>(row - visibleTrackIds_.begin())));
}

void TrackContentPanel::selectionTypeChanged(SelectionType /*newType*/) {
    // Multi-selection visuals are read straight from SelectionManager in
    // paint(); just trigger a repaint when the selection set changes.
    repaintVisible();
}

void TrackContentPanel::multiTrackSelectionChanged(
    const std::unordered_set<TrackId>& /*trackIds*/) {
    repaintVisible();
}

int TrackContentPanel::getNumTracks() const {
    return static_cast<int>(trackLanes.size());
}

void TrackContentPanel::setTrackHeight(int trackIndex, int height) {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackLanes.size())) {
        const auto* track = TrackManager::getInstance().getTrack(visibleTrackIds_[trackIndex]);
        height = track != nullptr && track->isSeparator()
                     ? juce::jlimit(kSeparatorRowHeight, kMaxSeparatorRowHeight, height)
                     : juce::jlimit(MIN_TRACK_HEIGHT, MAX_TRACK_HEIGHT, height);
        if (trackLanes[trackIndex]->height == height)
            return;
        trackLanes[trackIndex]->height = height;

        updateClipComponentPositions();
        updateAutomationLanePositions();
        resized();
        repaintVisible();

        if (onTrackHeightChanged) {
            onTrackHeightChanged(trackIndex, height);
        }
    }
}

int TrackContentPanel::getTrackHeight(int trackIndex) const {
    if (trackIndex >= 0 && trackIndex < static_cast<int>(trackLanes.size())) {
        return trackLanes[trackIndex]->height;
    }
    return DEFAULT_TRACK_HEIGHT;
}

void TrackContentPanel::setZoom(double zoom) {
    zoom = juce::jmax(0.1, zoom);
    if (std::abs(zoom - currentZoom) < 0.001)
        return;
    currentZoom = zoom;
    updateClipComponentPositions();
    updateAutomationLanePositions();
    resized();
    repaintVisible();
}

void TrackContentPanel::setVerticalZoom(double zoom) {
    zoom = juce::jlimit(0.5, 3.0, zoom);
    if (std::abs(zoom - verticalZoom) < 0.001)
        return;
    verticalZoom = zoom;
    updateClipComponentPositions();
    updateAutomationLanePositions();
    resized();
    repaintVisible();
}

void TrackContentPanel::setTimelineLengthBeats(double lengthBeats) {
    timelineLengthBeats_ = lengthBeats;
    resized();
    repaintVisible();
}

void TrackContentPanel::setTimeDisplayMode(TimeDisplayMode mode) {
    displayMode = mode;
    repaintVisible();
}

void TrackContentPanel::setTempo(double bpm) {
    tempoBPM = clampBpm(bpm);
    repaintVisible();
}

void TrackContentPanel::setTimeSignature(int numerator, int denominator) {
    timeSignatureNumerator = clampTimeSignatureValue(numerator);
    timeSignatureDenominator = clampTimeSignatureValue(denominator);
    repaintVisible();
}

int TrackContentPanel::getTotalTracksHeight() const {
    int totalHeight = 0;
    for (size_t i = 0; i < trackLanes.size(); ++i) {
        totalHeight += getTrackTotalHeight(static_cast<int>(i));
    }
    return totalHeight;
}

int TrackContentPanel::getTrackYPosition(int trackIndex) const {
    int yPosition = 0;
    for (int i = 0; i < trackIndex && i < static_cast<int>(trackLanes.size()); ++i) {
        yPosition += getTrackTotalHeight(i);
    }
    return yPosition;
}

void TrackContentPanel::paintTrackLane(juce::Graphics& g, const TrackLane& /*lane*/,
                                       juce::Rectangle<int> area, bool isSelected, int trackIndex) {
    auto paintArea = area.getIntersection(g.getClipBounds());
    if (paintArea.isEmpty())
        return;

    if (trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size())) {
        const auto* separator = TrackManager::getInstance().getTrack(visibleTrackIds_[trackIndex]);
        if (separator != nullptr && separator->isSeparator()) {
            g.setColour(ActiveTheme::getColour(isSelected ? ActiveTheme::TRACK_SELECTED
                                                          : ActiveTheme::BACKGROUND));
            g.fillRect(paintArea);
            return;
        }
    }

    // Background (semi-transparent to let grid show through)
    auto bgColour = isSelected ? ActiveTheme::getColour(ActiveTheme::TRACK_SELECTED)
                               : ActiveTheme::getColour(ActiveTheme::TRACK_BACKGROUND);
    g.setColour(bgColour.withAlpha(0.7f));
    g.fillRect(paintArea);

    // Border (horizontal separators between tracks). Drawn on the whole lane,
    // never on paintArea: an outline follows the rectangle it is given, so
    // clipping it to the damaged region draws a box around the damage instead
    // of around the lane. A clip moving away leaves its old bounds as the
    // damage, so that box stayed behind as a ghost outline (#2026). Fills are
    // uniform and can stay clipped; outlines cannot.
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawRect(area, 1);

    // Frozen overlay
    if (trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size())) {
        auto* trackInfo = TrackManager::getInstance().getTrack(visibleTrackIds_[trackIndex]);
        if (trackInfo && trackInfo->frozen) {
            g.setColour(juce::Colours::black.withAlpha(0.25f));
            g.fillRect(paintArea);
        }
        // Session mode overlay — dim track lane when in Session mode
        if (trackInfo && trackInfo->playbackMode == TrackPlaybackMode::Session) {
            g.setColour(juce::Colours::black.withAlpha(0.25f));
            g.fillRect(paintArea);
        }

        // Group extent indicator — show the time range covered by all child clips
        if (trackInfo && trackInfo->isGroup()) {
            auto extentIt = groupExtentCache_.find(trackInfo->id);
            bool hasClips = extentIt != groupExtentCache_.end() && extentIt->second.hasClips;
            double earliest = hasClips ? extentIt->second.earliest : 0.0;
            double latest = hasClips ? extentIt->second.latest : 0.0;

            if (hasClips && latest > earliest) {
                int x1 = beatsToPixel(earliest);
                int x2 = beatsToPixel(latest);
                auto extentArea = cutToView(
                    juce::Rectangle<int>(x1, area.getY() + 2, x2 - x1, area.getHeight() - 4));
                if (!extentArea.intersects(g.getClipBounds()))
                    return;

                // Full geometry, clipped by the graphics context — see the lane
                // border above (#2026).
                // Subtle filled background
                g.setColour(juce::Colours::white.withAlpha(0.06f));
                g.fillRoundedRectangle(extentArea.toFloat(), 3.0f);

                // Outline
                g.setColour(juce::Colours::white.withAlpha(0.15f));
                g.drawRoundedRectangle(extentArea.toFloat(), 3.0f, 1.0f);
            }
        }
    }
}

void TrackContentPanel::paintRecordingPreviews(juce::Graphics& g) {
    if (!audioEngine_)
        return;

    const auto& previews = audioEngine_->getRecordingPreviews();
    if (previews.empty())
        return;

    const auto& projectDefaults = ProjectManager::getInstance().getCurrentProjectInfo().defaults;

    constexpr int HEADER_HEIGHT = 16;
    constexpr float CORNER_RADIUS = 0.0f;  // square, like the clips
    constexpr int MIDI_MAX = 127;
    constexpr int MIDI_RANGE = 127;

    for (const auto& [trackId, preview] : previews) {
        // Only arrangement passes are painted onto the timeline; session-slot
        // passes carry the same model but are surfaced in the session view.
        if (preview.target != RecordingTargetKind::Arrangement)
            continue;

        // Find the track index for this trackId
        int trackIndex = -1;
        for (int i = 0; i < static_cast<int>(visibleTrackIds_.size()); ++i) {
            if (visibleTrackIds_[static_cast<size_t>(i)] == trackId) {
                trackIndex = i;
                break;
            }
        }
        if (trackIndex < 0) {
            DBG("RecPreview::paint: track " << trackId << " not in visibleTrackIds_");
            continue;
        }

        // Compute clip bounds in pixels (beat-domain placement)
        int clipX = beatsToPixel(preview.startBeat);
        int clipEndX = beatsToPixel(preview.startBeat + preview.currentLengthBeats);
        int clipW = juce::jmax(2, clipEndX - clipX);
        int trackY = getTrackYPosition(trackIndex);
        int trackH = getTrackHeight(trackIndex);

        juce::Rectangle<int> bounds(clipX, trackY, clipW, trackH);
        const auto shape = cutToView(bounds);
        if (shape.isEmpty())
            continue;

        // Use the same colour the final clip will get (based on current clip count)
        juce::Colour baseColour = juce::Colour(
            projectDefaults.colourForIndex(ClipManager::getInstance().countArrangementClips()));

        // Background fill, in the tint and ink the finished clip will have
        g.setColour(deriveClipTint(baseColour));
        g.fillRoundedRectangle(shape.toFloat(), CORNER_RADIUS);
        const auto ink = deriveTrackAccent(baseColour);

        // Note area (below header)
        auto noteArea = bounds.reduced(2, HEADER_HEIGHT + 2);

        if (preview.isAudioRecording && !preview.audioPeaks.empty() && noteArea.getHeight() > 5) {
            // One lane per channel, each symmetric around its centre, as the clip the
            // take becomes draws them.
            g.setColour(ink);

            const int lanes = juce::jlimit(1, 2, preview.numChannels);
            const float laneHeight = static_cast<float>(noteArea.getHeight()) / lanes;
            int numPeaks = static_cast<int>(preview.audioPeaks.size());

            // Only the columns being painted: the take can run far past the view.
            const auto columns = noteArea.getIntersection(g.getClipBounds());
            for (int px = columns.getX(); px < columns.getRight(); ++px) {
                const double frac = static_cast<double>(px - noteArea.getX()) / noteArea.getWidth();
                int peakIdx = juce::jlimit(0, numPeaks - 1, static_cast<int>(frac * numPeaks));
                const auto& sample = preview.audioPeaks[static_cast<size_t>(peakIdx)];

                for (int lane = 0; lane < lanes; ++lane) {
                    float peak = lanes == 1 ? juce::jmax(sample.peakL, sample.peakR)
                                            : (lane == 0 ? sample.peakL : sample.peakR);
                    peak = juce::jmin(peak, 1.0f);

                    const float centreY = noteArea.getY() + laneHeight * (lane + 0.5f);
                    const float lineHalf = std::max(peak * laneHeight * 0.5f, 0.5f);
                    g.drawVerticalLine(px, centreY - lineHalf, centreY + lineHalf);
                }
            }
        } else if (!preview.notes.empty() && preview.currentLengthBeats > 0.0 &&
                   noteArea.getHeight() > 5) {
            g.setColour(ink);

            double clipLengthInBeats = preview.currentLengthBeats;
            // The preview's width already represents its captured duration,
            // including during the first beat. A one-beat minimum would
            // compress the notes until the pass had recorded a whole beat.
            double beatRange = clipLengthInBeats;

            for (const auto& note : preview.notes) {
                double displayStart = note.startBeat;
                double noteLen = note.lengthBeats;
                if (noteLen < 0.0) {
                    // Open note (being held) — extend to clip end
                    noteLen = clipLengthInBeats - displayStart;
                    noteLen = std::max(noteLen, 0.05);
                }
                double displayEnd = displayStart + noteLen;

                if (displayEnd <= 0.0 || displayStart >= clipLengthInBeats)
                    continue;

                double visibleStart = juce::jmax(0.0, displayStart);
                double visibleEnd = juce::jmin(clipLengthInBeats, displayEnd);
                double visibleLength = visibleEnd - visibleStart;

                float noteY =
                    static_cast<float>(noteArea.getY()) +
                    static_cast<float>((MIDI_MAX - note.noteNumber) * noteArea.getHeight()) /
                        static_cast<float>(MIDI_RANGE + 1);
                float noteHeight =
                    juce::jmax(1.5f, static_cast<float>(noteArea.getHeight()) / (MIDI_RANGE + 1));
                const auto span =
                    daw::ui::visibleSpan(noteArea, visibleStart, visibleStart + visibleLength,
                                         beatRange, g.getClipBounds(), 2.0);
                if (!span.isEmpty())
                    g.fillRoundedRectangle(span.getStart(), noteY, span.getLength(), noteHeight,
                                           1.0f);
            }
        }

        // Border
        g.setColour(deriveTrackSwatch(baseColour, 0.9f));
        g.drawRoundedRectangle(shape.toFloat(), CORNER_RADIUS, 1.0f);

        // Header with "Recording..." label
        auto headerArea = bounds.withHeight(HEADER_HEIGHT);
        const bool fullBar = Config::getInstance().getTrackColourStyle() == "full";
        const auto headerFill = shape.withHeight(HEADER_HEIGHT)
                                    .toFloat()
                                    .withBottom(static_cast<float>(headerArea.getBottom() + 2));
        if (fullBar)
            g.setGradientFill(deriveTrackHeadGradient(baseColour, 0.0f, headerFill));
        else
            g.setColour(deriveTrackSwatch(baseColour));
        g.fillRoundedRectangle(headerFill, CORNER_RADIUS);

        if (bounds.getWidth() > 40) {
            g.setColour((fullBar ? trackHeadNameColour() : juce::Colours::white).withAlpha(0.92f));
            g.setFont(FontManager::getInstance().getUIFont(10.0f));
            g.drawText("Recording...", headerArea.reduced(4, 0), juce::Justification::centredLeft,
                       true);
        }
    }

    // Schedule bounded repaint covering only the recording preview areas.
    // At high zoom the full component can be 65000+ px wide — avoid invalidating all of it.
    juce::Rectangle<int> previewUnion;
    for (const auto& [tId, prev] : previews) {
        if (prev.target != RecordingTargetKind::Arrangement)
            continue;
        int px = beatsToPixel(prev.startBeat);
        int pxEnd = beatsToPixel(prev.startBeat + prev.currentLengthBeats);
        int tIdx = -1;
        for (int i = 0; i < static_cast<int>(visibleTrackIds_.size()); ++i) {
            if (visibleTrackIds_[static_cast<size_t>(i)] == tId) {
                tIdx = i;
                break;
            }
        }
        if (tIdx >= 0) {
            int tY = getTrackYPosition(tIdx);
            int tH = getTrackHeight(tIdx);
            auto r = juce::Rectangle<int>(px, tY, juce::jmax(2, pxEnd - px), tH);
            previewUnion = previewUnion.isEmpty() ? r : previewUnion.getUnion(r);
        }
    }
    if (!previewUnion.isEmpty())
        repaint(previewUnion.expanded(4));
}

void TrackContentPanel::paintEditCursor(juce::Graphics& g) {
    if (!timelineController) {
        return;
    }

    // Determine which track to draw the cursor on
    int cursorTrackIndex = selectedTrackIndex;

    // If no track is selected, fall back to the selected clip's track
    if (cursorTrackIndex < 0) {
        auto selectedClipId = magda::SelectionManager::getInstance().getSelectedClip();
        if (selectedClipId != magda::INVALID_CLIP_ID) {
            const auto* clip = magda::ClipManager::getInstance().getClip(selectedClipId);
            if (clip) {
                for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
                    if (visibleTrackIds_[i] == clip->trackId) {
                        cursorTrackIndex = static_cast<int>(i);
                        break;
                    }
                }
            }
        }
    }

    if (cursorTrackIndex < 0) {
        return;
    }

    const double editCursorBeats = timelineController->getState().editCursorBeats;

    // Don't draw if position is invalid (< 0 means hidden)
    if (editCursorBeats < 0 || editCursorBeats > timelineLengthBeats()) {
        return;
    }

    // Blink effect - only draw when visible
    if (!editCursorBlinkVisible_) {
        return;
    }

    // Calculate X position
    int cursorX = beatsToPixel(editCursorBeats);

    // Only draw on selected track(s)
    auto trackArea = getTrackLaneArea(cursorTrackIndex);
    if (trackArea.isEmpty()) {
        return;
    }

    // Draw edit cursor as a prominent white line
    auto top = static_cast<float>(trackArea.getY());
    auto bottom = static_cast<float>(trackArea.getBottom());
    auto x = static_cast<float>(cursorX);

    // Draw glow/shadow for visibility over grid lines
    g.setColour(juce::Colours::black.withAlpha(0.5f));
    g.drawLine(x - 1.0f, top, x - 1.0f, bottom, 1.0f);
    g.drawLine(x + 1.0f, top, x + 1.0f, bottom, 1.0f);

    // Draw main white cursor line
    g.setColour(juce::Colours::white);
    g.drawLine(x, top, x, bottom, 2.0f);
}

void TrackContentPanel::paintMarkerGuides(juce::Graphics& g) {
    if (markers_.empty())
        return;

    const auto clip = g.getClipBounds();
    const int top = clip.getY();
    const int bottom = clip.getBottom();
    if (bottom <= top)
        return;

    const int selectedMarkerId =
        timelineController ? timelineController->getState().selectedMarkerId : 0;

    for (const auto& marker : markers_) {
        const int x = beatsToPixel(marker.positionBeats);
        if (x < clip.getX() - 2 || x > clip.getRight() + 2)
            continue;

        const bool selected = marker.id == selectedMarkerId;
        g.setColour(juce::Colours::black.withAlpha(selected ? 0.35f : 0.22f));
        g.drawLine(static_cast<float>(x + 1), static_cast<float>(top), static_cast<float>(x + 1),
                   static_cast<float>(bottom), 1.0f);

        g.setColour(marker.colour.withAlpha(selected ? 0.58f : 0.34f));
        g.drawLine(static_cast<float>(x), static_cast<float>(top), static_cast<float>(x),
                   static_cast<float>(bottom), selected ? 1.6f : 1.0f);
    }
}

juce::Rectangle<int> TrackContentPanel::getTrackLaneArea(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackLanes.size())) {
        return {};
    }

    int yPosition = getTrackYPosition(trackIndex);
    int height = static_cast<int>(trackLanes[trackIndex]->height * verticalZoom);

    return {0, yPosition, getWidth(), height};
}

juce::Rectangle<int> TrackContentPanel::getAccessoryStripArea(int trackIndex) const {
    const auto lane = getTrackLaneArea(trackIndex);
    if (lane.isEmpty())
        return {};
    return lane.withY(lane.getBottom()).withHeight(trackLanes[trackIndex]->accessoryHeight);
}

int TrackContentPanel::getTrackRowHeight(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackLanes.size()))
        return 0;
    const auto& lane = *trackLanes[static_cast<size_t>(trackIndex)];
    return static_cast<int>(lane.height * verticalZoom) + lane.accessoryHeight;
}

void TrackContentPanel::syncOverlays() {
    const auto exists = [](TrackId id) {
        return TrackManager::getInstance().getTrack(id) != nullptr;
    };
    for (auto* overlay : overlays_.sync(TrackRowExtensions::getInstance().overlaySources(),
                                        visibleTrackIds_, exists)) {
        overlay->setAlwaysOnTop(true);  // Clips added later stay under it.
        addAndMakeVisible(overlay);
    }
}

void TrackContentPanel::layoutOverlays() {
    std::unordered_map<TrackId, int> rowOf;
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i)
        rowOf[visibleTrackIds_[i]] = static_cast<int>(i);

    const auto timeMapping = mapping();
    for (const auto& [key, placed] : overlays_.all()) {
        const auto row = rowOf.find(key.second);
        if (row == rowOf.end())
            continue;
        placed.component->setBounds(getTrackLaneArea(row->second));
        placed.component->setTimeMapping(timeMapping);
    }
}

void TrackContentPanel::extensionsChanged() {
    const auto& extensions = TrackRowExtensions::getInstance();
    for (size_t i = 0; i < trackLanes.size() && i < visibleTrackIds_.size(); ++i)
        trackLanes[i]->accessoryHeight = extensions.accessoryHeight(visibleTrackIds_[i]);
    syncOverlays();
    updateClipComponentPositions();
    updateAutomationLanePositions();
    resized();
    repaintVisible();
}

bool TrackContentPanel::isInSelectableArea(int x, int y) const {
    // Delegates to the shared hit tester (#1721) so gesture dispatch and the
    // cursor branch on the same zone model.
    return interaction::panelHit(x, y, makePanelHitSnapshot(x, y)).selectable;
}

int TrackContentPanel::beatsToPixel(double beats) const {
    return mapping().beatToBoundsX(beats);
}

double TrackContentPanel::pixelToBeats(int pixel) const {
    return mapping().xToBeat(pixel);
}

double TrackContentPanel::secondsToBeats(double timeInSeconds) const {
    if (timelineController && timelineController->tempoMap())
        return timelineController->tempoMap()->timeToBeat(timeInSeconds);
    return timeInSeconds * tempoBPM / 60.0;
}

double TrackContentPanel::beatsToSeconds(double beats) const {
    if (timelineController && timelineController->tempoMap())
        return timelineController->tempoMap()->beatToTime(beats);
    if (tempoBPM > 0)
        return beats * 60.0 / tempoBPM;
    return 0.0;
}

int TrackContentPanel::getTrackIndexAtY(int y) const {
    int currentY = 0;
    for (size_t i = 0; i < trackLanes.size(); ++i) {
        int trackHeight = static_cast<int>(trackLanes[i]->height * verticalZoom);
        // Only match within the track's own lane area, not automation lanes below it
        if (y >= currentY && y < currentY + trackHeight) {
            return static_cast<int>(i);
        }
        // Advance past both the track and its automation lanes
        currentY += getTrackTotalHeight(static_cast<int>(i));
    }
    return -1;  // Not in any track (or in an automation lane)
}

bool TrackContentPanel::isOnExistingSelection(int x, int y) const {
    // Shared hit tester (#1721). insideSelection is the plain rectangle
    // test: beat range + selected track, edges included.
    return interaction::panelHit(x, y, makePanelHitSnapshot(x, y)).insideSelection;
}

bool TrackContentPanel::isOnSelectionEdge(int x, int y, bool& isLeftEdge) const {
    // Shared hit tester (#1721): near a selection boundary on a selected
    // track, left edge winning ties.
    const auto hit = interaction::panelHit(x, y, makePanelHitSnapshot(x, y));
    if (!hit.onSelectionEdge)
        return false;
    isLeftEdge = hit.selectionEdgeIsLeft;
    return true;
}

bool TrackContentPanel::tryBeginTimeSelectionGrab(const juce::MouseEvent& event) {
    if (!timelineController || !timelineController->getState().selection.isActive())
        return false;

    bool isLeftEdge = false;
    if (isOnSelectionEdge(event.x, event.y, isLeftEdge)) {
        // On the edge of the selection - prepare to resize (and trim clips).
        const auto& selection = timelineController->getState().selection;
        isMovingSelection = false;
        isCopyingSelection_ = false;
        isCreatingSelection = false;
        currentDragType_ =
            isLeftEdge ? DragType::ResizeSelectionLeft : DragType::ResizeSelectionRight;
        moveDragStartBeats = pixelToBeats(event.x);
        moveSelectionOriginalStartBeats = selection.startBeats;
        moveSelectionOriginalEndBeats = selection.endBeats;
        moveSelectionOriginalTracks = selection.trackIndices;

        // Capture all clips within the time selection for trimming
        originalClipsInSelection_.clear();
        const auto& clips = ClipManager::getInstance().getArrangementClips();
        for (const auto& clip : clips) {
            auto it = std::ranges::find(visibleTrackIds_, clip.trackId);
            if (it == visibleTrackIds_.end())
                continue;

            int trackIndex = static_cast<int>(std::distance(visibleTrackIds_.begin(), it));
            if (!selection.includesTrack(trackIndex))
                continue;

            if (clip.placement.startBeat < selection.endBeats &&
                clip.placement.endBeat() > selection.startBeats) {
                ClipOriginalData data;
                data.originalStartBeat = clip.placement.startBeat;
                data.originalLengthBeats = clip.placement.lengthBeats;
                data.originalTrackId = clip.trackId;
                originalClipsInSelection_[clip.id] = data;
            }
        }
        return true;
    }

    if (isOnExistingSelection(event.x, event.y)) {
        // Inside the selection - prepare to move it (splitting the underlying
        // clips at the selection boundaries on the first drag motion).
        const auto& selection = timelineController->getState().selection;
        isMovingSelection = true;
        isCopyingSelection_ =
            GestureRouter::getInstance().isDuplicateOnDrag(GestureContext::Arrangement, event.mods);
        isCreatingSelection = false;
        currentDragType_ = DragType::MoveSelection;
        moveDragStartBeats = pixelToBeats(event.x);
        moveSelectionOriginalStartBeats = selection.startBeats;
        moveSelectionOriginalEndBeats = selection.endBeats;
        moveSelectionOriginalTracks = selection.trackIndices;

        // Defer split to first drag motion (so click-without-drag doesn't split)
        needsSplitOnFirstDrag_ = true;
        return true;
    }

    return false;
}

void TrackContentPanel::mouseDown(const juce::MouseEvent& event) {
    snapBypass_.press(event.mods);

    // Grab keyboard focus so we can receive key events (like 'B' for blade)
    grabKeyboardFocus();

    // Store initial mouse position for click vs drag detection
    mouseDownX = event.x;
    mouseDownY = event.y;

    // Capture Shift state and starting track index for per-track selection
    isShiftHeld = event.mods.isShiftDown();
    selectionStartTrackIndex = getTrackIndexAtY(event.y);

    // Reset drag type
    currentDragType_ = DragType::None;

    if (event.mods.isShiftDown() && event.mods.isCtrlDown()) {
        if (auto* clipComp = getClipComponentAt(event.x, event.y)) {
            isCreatingSelection = false;
            isMovingSelection = false;
            isDrawingClip_ = false;

            std::vector<ClipId> clipIds;
            const auto clipId = clipComp->getClipId();
            auto& selectionManager = SelectionManager::getInstance();
            const auto& selected = selectionManager.getSelectedClips();
            if (selected.count(clipId) && selected.size() > 1) {
                clipIds.assign(selected.begin(), selected.end());
            } else {
                clipIds.push_back(clipId);
            }

            juce::MessageManager::callAsync([clipIds = std::move(clipIds)]() {
                if (clipIds.size() > 1)
                    UndoManager::getInstance().beginCompoundOperation("Delete Clips");

                for (auto id : clipIds) {
                    UndoManager::getInstance().executeCommand(
                        std::make_unique<DeleteClipCommand>(id));
                }

                if (clipIds.size() > 1)
                    UndoManager::getInstance().endCompoundOperation();

                SelectionManager::getInstance().clearSelection();
            });
            return;
        }
    }

    if (handleToolMouseDown(event))
        return;

    const bool isModifiedSelectionClick = event.mods.isCommandDown() && !event.mods.isShiftDown();
    if (isModifiedSelectionClick) {
        if (auto* clipComp = getClipComponentAt(event.x, event.y)) {
            isCreatingSelection = false;
            isMovingSelection = false;
            isDrawingClip_ = false;

            const auto clipId = clipComp->getClipId();
            auto& selectionManager = SelectionManager::getInstance();
            selectionManager.toggleClipSelection(clipId);
            clipComp->setSelected(selectionManager.isClipSelected(clipId));

            if (selectionManager.isClipSelected(clipId))
                focusClipEditorTab(clipId);
            return;
        }
    }

    // Right-click is handled in mouseUp (context menu); don't start drag/selection
    if (event.mods.isPopupMenu())
        return;

    // Zone-based behavior:
    // Upper half of track = clip operations
    // Lower half of track = time selection operations
    bool inUpperZone = isInUpperTrackZone(event.y);
    auto* clipAtMouse = getClipComponentAt(event.x, event.y);
    bool onClip = clipAtMouse != nullptr;

    if (onClip && magda::isRangeSelectClick(event.mods)) {
        isCreatingSelection = false;
        isMovingSelection = false;
        isDrawingClip_ = false;

        const auto clipId = clipAtMouse->getClipId();
        auto& selectionManager = SelectionManager::getInstance();
        selectionManager.extendSelectionTo(clipId);
        clipAtMouse->setSelected(selectionManager.isClipSelected(clipId));
        repaintVisible();
        return;
    }

    bool onSelectionEdge = false;
    bool selectionEdgeIsLeft = false;
    onSelectionEdge = isOnSelectionEdge(event.x, event.y, selectionEdgeIsLeft);

    // Alt is the clip pencil (Shift is the scroll modifier now), as is the Pencil tool.
    const bool pencil =
        event.mods.isAltDown() || EditToolState::arrangement().getTool() == EditTool::Pencil;
    if (!onClip && pencil && isInSelectableArea(event.x, event.y) && !onSelectionEdge &&
        !isOnExistingSelection(event.x, event.y)) {
        int trackIndex = getTrackIndexAtY(event.y);
        if (trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size())) {
            selectTrack(trackIndex);
            isDrawingClip_ = true;
            drawingClipTrackIndex_ = trackIndex;
            drawingClipTrackId_ = visibleTrackIds_[trackIndex];
            drawingClipStartBeat_ = snappedBeatForPixel(event.x);
            drawingClipEndBeat_ = drawingClipStartBeat_;
            setMouseCursor(CursorManager::getInstance().getNoteDrawCursor());
            currentDragType_ = DragType::None;
            isCreatingSelection = false;
            isMovingSelection = false;
            SelectionManager::getInstance().clearSelection();
            if (onTimeSelectionBeatsChanged)
                onTimeSelectionBeatsChanged(-1.0, -1.0, {});
            repaintVisible();
            grabKeyboardFocus();
            return;
        }
    }

    // Empty space and the lower clip zone grab an active time selection for
    // move/resize. Selection edges also pass through from either zone. This
    // runs before the zone branches so those gestures stay panel-owned.
    if (tryBeginTimeSelectionGrab(event))
        return;

    // Select track based on click position - but ONLY in upper zone
    // (Lower zone is for timeline operations, shouldn't affect track selection)
    if (inUpperZone) {
        for (size_t i = 0; i < trackLanes.size(); ++i) {
            if (getTrackLaneArea(static_cast<int>(i)).contains(event.getPosition())) {
                selectTrack(static_cast<int>(i));
                break;
            }
        }
    }

    if (inUpperZone) {
        // UPPER ZONE: Clip operations
        // Clear time selection when clicking in upper zone outside the selection area
        if (timelineController && timelineController->getState().selection.isActive()) {
            if (!isOnExistingSelection(event.x, event.y)) {
                if (onTimeSelectionBeatsChanged) {
                    onTimeSelectionBeatsChanged(-1.0, -1.0, {});
                }
            }
        }
        if (!onClip) {
            // Clicked empty space in upper zone - deselect clips unless multi-select modifier held.
            if (!event.mods.isCommandDown() && !event.mods.isCtrlDown()) {
                SelectionManager::getInstance().clearSelection();
            }
        }
        // If on clip, the ClipComponent handles mouse events
        // Prepare for potential marquee if they drag
        if (!onClip && isInSelectableArea(event.x, event.y)) {
            isCreatingSelection = true;
            isMovingSelection = false;
        }
        // Ensure we keep keyboard focus after upper zone operations
        // (selectTrack or selection changes might have shifted focus)
        grabKeyboardFocus();
    } else {
        // LOWER ZONE: Time selection / edit cursor operations
        // Explicitly preserve clip selection when clicking in lower zone
        // (User might be positioning edit cursor to split selected clips)

        // LOWER ZONE: Time selection operations. Grabbing an existing selection
        // (edge resize or interior move) is handled earlier by
        // tryBeginTimeSelectionGrab; here we only start a NEW selection.
        {
            // Clicked outside time selection in lower zone - clear it and start new one
            if (timelineController && timelineController->getState().selection.isActive()) {
                // Clear existing time selection
                if (onTimeSelectionBeatsChanged) {
                    onTimeSelectionBeatsChanged(-1.0, -1.0, {});
                }
            }
            // Prepare for new time selection
            if (isInSelectableArea(event.x, event.y)) {
                isCreatingSelection = true;
                isMovingSelection = false;
                selectionStartBeats = juce::jmax(0.0, pixelToBeats(event.x));

                // Apply snap to grid if callback is set
                if (snapBeatsToGrid) {
                    selectionStartBeats = snapBeatsToGrid(selectionStartBeats);
                }

                selectionEndBeats = selectionStartBeats;
            }
        }
    }
}

void TrackContentPanel::mouseDrag(const juce::MouseEvent& event) {
    if (isErasingSweep_) {
        eraseClipAt(event.x, event.y);
        return;
    }

    if (isDrawingClip_) {
        drawingClipEndBeat_ = snappedBeatForPixel(event.x);
        repaintVisible();
        return;
    }

    if (currentDragType_ == DragType::ResizeSelectionLeft ||
        currentDragType_ == DragType::ResizeSelectionRight) {
        // Resizing time selection edge
        double currentBeats = pixelToBeats(event.x);

        // Apply snap to grid if callback is set
        if (snapBeatsToGrid && !snapBypass_.update(event.mods)) {
            currentBeats = snapBeatsToGrid(currentBeats);
        }

        double newStart = moveSelectionOriginalStartBeats;
        double newEnd = moveSelectionOriginalEndBeats;
        const double minBeats = 0.1 * tempoBPM / 60.0;
        const double maxBeats = timelineLengthBeats();

        if (currentDragType_ == DragType::ResizeSelectionLeft) {
            // Resizing left edge
            newStart = juce::jlimit(0.0, moveSelectionOriginalEndBeats - minBeats, currentBeats);
        } else {
            // Resizing right edge
            newEnd =
                juce::jlimit(moveSelectionOriginalStartBeats + minBeats, maxBeats, currentBeats);
        }

        // Update time selection visually
        if (onTimeSelectionBeatsChanged) {
            onTimeSelectionBeatsChanged(newStart, newEnd, moveSelectionOriginalTracks);
        }
    } else if (isMovingSelection) {
        // Split clips at selection boundaries on first drag motion; a copy leaves them whole.
        if (needsSplitOnFirstDrag_) {
            needsSplitOnFirstDrag_ = false;
            if (!isCopyingSelection_)
                splitClipsAtSelectionBoundaries();
            captureClipsInTimeSelection();
        }

        // Calculate beat delta from drag start
        double deltaBeats = pixelToBeats(event.x) - moveDragStartBeats;

        // Calculate new selection bounds
        double newStart = moveSelectionOriginalStartBeats + deltaBeats;
        double newEnd = moveSelectionOriginalEndBeats + deltaBeats;

        // Apply snap to grid if callback is set
        if (snapBeatsToGrid && !snapBypass_.update(event.mods)) {
            double snappedStart = snapBeatsToGrid(newStart);
            double snapDelta = snappedStart - newStart;
            newStart = snappedStart;
            newEnd += snapDelta;
            deltaBeats += snapDelta;  // Adjust delta for clip movement
        }

        // Clamp to timeline bounds
        const double duration = moveSelectionOriginalEndBeats - moveSelectionOriginalStartBeats;
        const double maxBeats = timelineLengthBeats();
        if (newStart < 0) {
            newStart = 0;
            newEnd = duration;
            deltaBeats = -moveSelectionOriginalStartBeats;
        }
        if (newEnd > maxBeats) {
            newEnd = maxBeats;
            newStart = maxBeats - duration;
            deltaBeats = newStart - moveSelectionOriginalStartBeats;
        }

        // Move clips visually along with the time selection
        if (isCopyingSelection_)
            previewSelectionCopy(deltaBeats);
        else
            moveClipsWithTimeSelection(deltaBeats);

        // Notify about selection change (preserve original track indices)
        if (onTimeSelectionBeatsChanged) {
            onTimeSelectionBeatsChanged(newStart, newEnd, moveSelectionOriginalTracks);
        }
    } else if (isMarqueeActive_) {
        // Already in marquee mode - continue updating
        updateMarqueeSelection(event.getPosition());
    } else if (isCreatingSelection) {
        int deltaX = std::abs(event.x - mouseDownX);
        int deltaY = std::abs(event.y - mouseDownY);
        int dragDistance = juce::jmax(deltaX, deltaY);

        // Determine mode based on where the drag STARTED (upper vs lower track zone)
        if (currentDragType_ == DragType::None && dragDistance > DRAG_START_THRESHOLD) {
            // Upper half of track = marquee selection, lower half = time selection
            if (isInUpperTrackZone(mouseDownY)) {
                // Start marquee selection
                isCreatingSelection = false;
                startMarqueeSelection(juce::Point<int>(mouseDownX, mouseDownY));
                updateMarqueeSelection(event.getPosition());
                return;
            } else {
                // Start time selection
                currentDragType_ = DragType::TimeSelection;
            }
        }

        // Update time selection end
        selectionEndBeats = juce::jlimit(0.0, timelineLengthBeats(), pixelToBeats(event.x));

        // Apply snap to grid if callback is set
        if (snapBeatsToGrid) {
            selectionEndBeats = snapBeatsToGrid(selectionEndBeats);
        }

        // Track the current track under the mouse for multi-track selection.
        // If the drag crosses into an automation lane header strip, keep the
        // clip-row selection and add that lane as an explicit automation scope.
        selectionEndTrackIndex = getTrackIndexAtY(event.y);
        std::set<AutomationLaneId> automationLaneIds;
        int automationTrackIndex = -1;
        AutomationLaneId automationLaneId = INVALID_AUTOMATION_LANE_ID;
        if (selectionEndTrackIndex < 0 &&
            getAutomationLaneStripAtY(event.y, automationTrackIndex, automationLaneId)) {
            selectionEndTrackIndex = automationTrackIndex;
            automationLaneIds.insert(automationLaneId);
        }

        // Clamp to valid track range (handle dragging above/below track area)
        if (selectionEndTrackIndex < 0) {
            // If above first track, select first track; if below last, select last
            if (event.y < 0) {
                selectionEndTrackIndex = 0;
            } else {
                selectionEndTrackIndex = static_cast<int>(trackLanes.size()) - 1;
            }
        }

        // Build track indices set: include all tracks between start and end
        std::set<int> trackIndices;
        if (isShiftHeld) {
            // Shift held = all tracks (empty set)
        } else if (selectionStartTrackIndex >= 0 && selectionEndTrackIndex >= 0) {
            // Include all tracks from start to end (inclusive)
            int minTrack = juce::jmin(selectionStartTrackIndex, selectionEndTrackIndex);
            int maxTrack = juce::jmax(selectionStartTrackIndex, selectionEndTrackIndex);
            for (int i = minTrack; i <= maxTrack; ++i) {
                trackIndices.insert(i);
            }
        }

        // Notify about selection change
        if (onTimeSelectionBeatsChanged) {
            double start = juce::jmin(selectionStartBeats, selectionEndBeats);
            double end = juce::jmax(selectionStartBeats, selectionEndBeats);
            if (!automationLaneIds.empty() && onMixedTimeSelectionBeatsChanged) {
                onMixedTimeSelectionBeatsChanged(start, end, trackIndices, automationLaneIds);
            } else {
                onTimeSelectionBeatsChanged(start, end, trackIndices);
            }
        }
    }
}

void TrackContentPanel::mouseUp(const juce::MouseEvent& event) {
    if (isErasingSweep_) {
        isErasingSweep_ = false;
        UndoManager::getInstance().endCompoundOperation();
        return;
    }

    // Right-click on empty space shows context menu
    if (event.mods.isPopupMenu()) {
        if (getClipComponentAt(event.x, event.y) == nullptr) {
            showEmptySpaceContextMenu(event);
        }
        return;
    }

    if (isDrawingClip_) {
        if (drawingClipTrackId_ != INVALID_TRACK_ID) {
            drawingClipEndBeat_ = snappedBeatForPixel(event.x);
            createMidiClipFromBeatRange(drawingClipTrackId_, drawingClipStartBeat_,
                                        drawingClipEndBeat_);
        }

        isDrawingClip_ = false;
        drawingClipTrackId_ = INVALID_TRACK_ID;
        drawingClipTrackIndex_ = -1;
        drawingClipStartBeat_ = 0.0;
        drawingClipEndBeat_ = 0.0;
        // The draw set the pen cursor on mouseDown; snap it back to the
        // zone's hover cursor now instead of leaving the pen until the next
        // mouse move.
        refreshCursorFromMouse();
        repaintVisible();
        return;
    }

    if (currentDragType_ == DragType::ResizeSelectionLeft ||
        currentDragType_ == DragType::ResizeSelectionRight) {
        // Finalize time selection resize and trim clips
        double currentBeats = pixelToBeats(event.x);
        if (snapBeatsToGrid && !snapBypass_.update(event.mods)) {
            currentBeats = snapBeatsToGrid(currentBeats);
        }

        double newStart = moveSelectionOriginalStartBeats;
        double newEnd = moveSelectionOriginalEndBeats;
        const double minBeats = 0.1 * tempoBPM / 60.0;

        if (currentDragType_ == DragType::ResizeSelectionLeft) {
            newStart = juce::jlimit(0.0, moveSelectionOriginalEndBeats - minBeats, currentBeats);
        } else {
            newEnd = juce::jlimit(moveSelectionOriginalStartBeats + minBeats, timelineLengthBeats(),
                                  currentBeats);
        }

        // Trim all captured clips to the new selection bounds using undo commands
        auto& clipManager = ClipManager::getInstance();

        // Collect all trim operations
        std::vector<std::pair<ClipId, std::pair<double, bool>>> trimOperations;

        for (const auto& [clipId, originalData] : originalClipsInSelection_) {
            const auto* clip = clipManager.getClip(clipId);
            if (!clip)
                continue;

            const double clipStart = clip->placement.startBeat;
            const double clipEnd = clip->placement.endBeat();

            // Check if clip overlaps with new selection
            if (clipStart < newEnd && clipEnd > newStart) {
                // Calculate new clip bounds (intersection of clip and selection)
                double clipNewStart = std::max(clipStart, newStart);
                double clipNewEnd = std::min(clipEnd, newEnd);
                double newLength = clipNewEnd - clipNewStart;

                if (newLength > 0.01 * tempoBPM / 60.0) {  // At least 10ms
                    // Trim from left if needed
                    if (clipNewStart > clipStart) {
                        trimOperations.push_back({clipId, {newLength, true}});
                    }
                    // Trim from right if needed
                    else if (clipNewEnd < clipEnd) {
                        trimOperations.push_back({clipId, {newLength, false}});
                    }
                }
            }
        }

        // Use compound operation if trimming multiple clips
        if (trimOperations.size() > 1)
            UndoManager::getInstance().beginCompoundOperation("Trim Clips");

        for (const auto& [clipId, params] : trimOperations) {
            auto cmd = std::make_unique<ResizeClipCommand>(clipId, BeatDuration{params.first},
                                                           params.second, getTempo());
            UndoManager::getInstance().executeCommand(std::move(cmd));
        }

        if (trimOperations.size() > 1)
            UndoManager::getInstance().endCompoundOperation();

        // Move edit cursor to the trimmed edge position
        if (timelineController) {
            const double cursorBeats =
                currentDragType_ == DragType::ResizeSelectionLeft ? newStart : newEnd;
            timelineController->dispatch(SetEditCursorEvent{cursorBeats});
        }

        // Update time selection to reflect new bounds
        if (onTimeSelectionBeatsChanged) {
            onTimeSelectionBeatsChanged(newStart, newEnd, moveSelectionOriginalTracks);
        }

        // Clear drag state
        currentDragType_ = DragType::None;
        moveDragStartBeats = -1.0;
        moveSelectionOriginalStartBeats = -1.0;
        moveSelectionOriginalEndBeats = -1.0;
        moveSelectionOriginalTracks.clear();
        originalClipsInSelection_.clear();
        return;
    } else if (isMovingSelection) {
        // Calculate final beat delta to commit clips
        double deltaBeats = pixelToBeats(event.x) - moveDragStartBeats;

        // Apply same snap logic as in mouseDrag
        double newStart = moveSelectionOriginalStartBeats + deltaBeats;
        if (snapBeatsToGrid && !snapBypass_.update(event.mods)) {
            double snappedStart = snapBeatsToGrid(newStart);
            double snapDelta = snappedStart - newStart;
            deltaBeats += snapDelta;
        }

        // Clamp to timeline bounds
        const double duration = moveSelectionOriginalEndBeats - moveSelectionOriginalStartBeats;
        const double maxBeats = timelineLengthBeats();
        newStart = moveSelectionOriginalStartBeats + deltaBeats;
        double newEnd = moveSelectionOriginalEndBeats + deltaBeats;
        if (newStart < 0) {
            deltaBeats = -moveSelectionOriginalStartBeats;
        }
        if (newEnd > maxBeats) {
            deltaBeats = (maxBeats - duration) - moveSelectionOriginalStartBeats;
        }

        if (!isCopyingSelection_) {
            commitClipsInTimeSelection(deltaBeats, event.mods.isCommandDown());
        } else if (!needsSplitOnFirstDrag_) {
            commitSelectionCopy(deltaBeats, event.mods.isCommandDown());
        } else if (timelineController) {
            // The copy modifier released without a drag places the edit cursor, as on a clip.
            double cursorBeats = pixelToBeats(event.x);
            if (snapBeatsToGrid)
                cursorBeats = snapBeatsToGrid(cursorBeats);
            timelineController->dispatch(SetEditCursorEvent{cursorBeats});
        }

        // Finalize move - the selection has already been updated via mouseDrag
        isMovingSelection = false;
        isCopyingSelection_ = false;
        needsSplitOnFirstDrag_ = false;
        moveDragStartBeats = -1.0;
        moveSelectionOriginalStartBeats = -1.0;
        moveSelectionOriginalEndBeats = -1.0;
        moveSelectionOriginalTracks.clear();
        currentDragType_ = DragType::None;
        return;
    }

    // Handle marquee selection completion
    if (isMarqueeActive_) {
        finishMarqueeSelection(magda::isAdditiveMarqueeDrag(event.mods));
        currentDragType_ = DragType::None;
        return;
    }

    // Check if this was a simple click (not drag) in upper zone - set edit cursor
    // This handles clicks that didn't become marquee or time selection
    int deltaX = std::abs(event.x - mouseDownX);
    int deltaY = std::abs(event.y - mouseDownY);
    bool wasClick = (deltaX <= DRAG_THRESHOLD && deltaY <= DRAG_THRESHOLD);
    bool wasInUpperZone = isInUpperTrackZone(mouseDownY);
    bool clickedOnClip = getClipComponentAt(mouseDownX, mouseDownY) != nullptr;

    if (wasClick && wasInUpperZone && !clickedOnClip &&
        isInSelectableArea(mouseDownX, mouseDownY)) {
        // Simple click in upper zone empty space - set edit cursor
        double maxBeats = timelineLengthBeats();
        double clickBeats = juce::jlimit(0.0, maxBeats, pixelToBeats(event.x));

        // Apply snap to grid unless Alt/Option is held for precise cursor placement.
        if (!event.mods.isAltDown() && snapBeatsToGrid) {
            clickBeats = snapBeatsToGrid(clickBeats);
        }
        clickBeats = juce::jlimit(0.0, maxBeats, clickBeats);

        // Select the track that was clicked on so cursor is visible
        int trackIndex = getTrackIndexAtY(mouseDownY);
        if (trackIndex >= 0) {
            selectTrack(trackIndex);
        }

        // Dispatch edit cursor change through controller
        if (timelineController) {
            timelineController->dispatch(SetEditCursorEvent{clickBeats});
        }

        // Re-grab keyboard focus after track selection (which may trigger callbacks that steal
        // focus)
        grabKeyboardFocus();

        // Prevent lower zone logic from also running
        isCreatingSelection = false;
    }

    if (isCreatingSelection) {
        isCreatingSelection = false;

        // Check if this was a click or a drag using pixel-based threshold
        int deltaX = std::abs(event.x - mouseDownX);
        int deltaY = std::abs(event.y - mouseDownY);

        if (deltaX <= DRAG_THRESHOLD && deltaY <= DRAG_THRESHOLD) {
            // It was a click in lower zone
            // Don't set edit cursor if clicking on existing time selection
            // (user might be about to double-click to create clip)
            if (!isOnExistingSelection(event.x, event.y)) {
                double maxBeats = timelineLengthBeats();
                double clickBeats = juce::jlimit(0.0, maxBeats, pixelToBeats(event.x));

                // Apply snap to grid unless Alt/Option is held for precise cursor placement.
                if (!event.mods.isAltDown() && snapBeatsToGrid) {
                    clickBeats = snapBeatsToGrid(clickBeats);
                }
                clickBeats = juce::jlimit(0.0, maxBeats, clickBeats);

                // Only select track if no clips are currently selected
                // (selectTrack triggers SelectionManager which clears clip selection)
                int trackIndex = getTrackIndexAtY(event.y);
                if (SelectionManager::getInstance().getSelectedClipCount() == 0) {
                    if (trackIndex >= 0) {
                        selectTrack(trackIndex);
                    }
                } else if (trackIndex >= 0 && trackIndex != selectedTrackIndex) {
                    // Clips remain selected (e.g. positioning the cursor to split them), but
                    // the edit cursor should still visually move to the clicked lane.
                    int oldIndex = selectedTrackIndex;
                    selectedTrackIndex = trackIndex;
                    if (oldIndex >= 0 && oldIndex < static_cast<int>(trackLanes.size()))
                        repaintVisiblePortion(getTrackLaneArea(oldIndex));
                    repaintVisiblePortion(getTrackLaneArea(trackIndex));
                }

                // Dispatch edit cursor change through controller (separate from playhead)
                if (timelineController) {
                    timelineController->dispatch(SetEditCursorEvent{clickBeats});
                }

                // Re-grab keyboard focus after track selection (which may trigger callbacks that
                // steal focus)
                grabKeyboardFocus();
            }
        } else {
            // It was a drag - finalize time selection
            selectionEndBeats = juce::jlimit(0.0, timelineLengthBeats(), pixelToBeats(event.x));

            // Apply snap to grid if callback is set
            if (snapBeatsToGrid) {
                selectionEndBeats = snapBeatsToGrid(selectionEndBeats);
            }

            // Get final track index from mouse position
            selectionEndTrackIndex = getTrackIndexAtY(event.y);
            std::set<AutomationLaneId> automationLaneIds;
            int automationTrackIndex = -1;
            AutomationLaneId automationLaneId = INVALID_AUTOMATION_LANE_ID;
            if (selectionEndTrackIndex < 0 &&
                getAutomationLaneStripAtY(event.y, automationTrackIndex, automationLaneId)) {
                selectionEndTrackIndex = automationTrackIndex;
                automationLaneIds.insert(automationLaneId);
            }

            if (selectionEndTrackIndex < 0) {
                if (event.y < 0) {
                    selectionEndTrackIndex = 0;
                } else {
                    selectionEndTrackIndex = static_cast<int>(trackLanes.size()) - 1;
                }
            }

            // Normalize so start < end
            double start = juce::jmin(selectionStartBeats, selectionEndBeats);
            double end = juce::jmax(selectionStartBeats, selectionEndBeats);

            // Only create selection if it has meaningful duration
            if (end - start > 0.01 * tempoBPM / 60.0) {  // At least 10ms selection
                // Build track indices set: include all tracks between start and end
                std::set<int> trackIndices;
                if (isShiftHeld) {
                    // Shift held = all tracks (empty set)
                } else if (selectionStartTrackIndex >= 0 && selectionEndTrackIndex >= 0) {
                    // Include all tracks from start to end (inclusive)
                    int minTrack = juce::jmin(selectionStartTrackIndex, selectionEndTrackIndex);
                    int maxTrack = juce::jmax(selectionStartTrackIndex, selectionEndTrackIndex);
                    for (int i = minTrack; i <= maxTrack; ++i) {
                        trackIndices.insert(i);
                    }
                }

                if (!automationLaneIds.empty() && onMixedTimeSelectionBeatsChanged) {
                    onMixedTimeSelectionBeatsChanged(start, end, trackIndices, automationLaneIds);
                } else if (onTimeSelectionBeatsChanged) {
                    onTimeSelectionBeatsChanged(start, end, trackIndices);
                }

                // Shift+drag: split clips at selection boundaries
                if (isShiftHeld) {
                    splitClipsAtSelectionBoundaries();
                }
            }
        }

        selectionStartBeats = -1.0;
        selectionEndBeats = -1.0;
        selectionStartTrackIndex = -1;
        selectionEndTrackIndex = -1;
        isShiftHeld = false;
        currentDragType_ = DragType::None;
    }

    // Gesture over: recompute the cursor for wherever the mouse ended up —
    // e.g. a freshly dragged time selection should show the grab hand
    // immediately, not after the next mouse move (#1720). The early-return
    // paths above are covered by the Selection listener in
    // timelineStateChanged or by clip rebuilds triggering fake mouse moves.
    refreshCursorFromMouse();
}

void TrackContentPanel::mouseDoubleClick(const juce::MouseEvent& event) {
    // Double-clicking on an existing time selection creates a clip (only if no clip underneath)
    if (isOnExistingSelection(event.x, event.y) &&
        getClipComponentAt(event.x, event.y) == nullptr) {
        createClipFromTimeSelection();
    }
    // Double-clicking empty space (no clip, no selection) creates a 1-bar MIDI clip
    else if (getClipComponentAt(event.x, event.y) == nullptr) {
        int trackIndex = getTrackIndexAtY(event.y);
        if (trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size())) {
            TrackId trackId = visibleTrackIds_[trackIndex];
            const double clickBeat = pixelToBeats(event.x);
            createMidiClipAtPosition(trackId,
                                     snapBeatsToGrid ? snapBeatsToGrid(clickBeat) : clickBeat);
        }
    }
}

void TrackContentPanel::createMidiClipAtPosition(TrackId trackId, double startBeat) {
    auto cmd = std::make_unique<CreateClipCommand>(
        ClipType::MIDI, trackId, BeatPosition{startBeat},
        BeatDuration{beatsPerBar(timeSignatureNumerator, timeSignatureDenominator)});
    auto* cmdPtr = cmd.get();
    if (!UndoManager::getInstance().executeCommand(std::move(cmd)))
        return;

    const auto clipId = cmdPtr->getCreatedClipId();
    if (clipId != INVALID_CLIP_ID) {
        SelectionManager::getInstance().selectClip(clipId);
    }
}

double TrackContentPanel::timelineLengthBeats() const {
    if (timelineController != nullptr)
        return timelineController->getState().timelineLengthBeats;
    return timelineLengthBeats_;
}

double TrackContentPanel::snappedBeatForPixel(int x) const {
    const double maxBeats = juce::jmax(0.0, timelineLengthBeats());
    double beat = juce::jlimit(0.0, maxBeats, pixelToBeats(x));

    if (snapBeatsToGrid) {
        beat = snapBeatsToGrid(beat);
    }

    return juce::jlimit(0.0, maxBeats, beat);
}

void TrackContentPanel::createMidiClipFromBeatRange(TrackId trackId, double startBeat,
                                                    double endBeat) {
    if (trackId == INVALID_TRACK_ID)
        return;

    double start = juce::jmin(startBeat, endBeat);
    double end = juce::jmax(startBeat, endBeat);
    double length = end - start;

    const double oneBarBeats = beatsPerBar(timeSignatureNumerator, timeSignatureDenominator);
    if (length <= 0.000001) {
        length = oneBarBeats;
    } else {
        const double gridBeats = getGridSpacingBeats ? getGridSpacingBeats() : 0.0;
        const double minBeats = gridBeats > 0.0 ? gridBeats : 1.0 / 16.0;
        length = juce::jmax(minBeats, length);
    }

    auto cmd = std::make_unique<CreateClipCommand>(ClipType::MIDI, trackId, BeatPosition{start},
                                                   BeatDuration{length});
    auto* cmdPtr = cmd.get();
    if (!UndoManager::getInstance().executeCommand(std::move(cmd)))
        return;

    const auto clipId = cmdPtr->getCreatedClipId();
    if (clipId != INVALID_CLIP_ID) {
        SelectionManager::getInstance().selectClip(clipId);
    }
}

void TrackContentPanel::paintClipDrawPreview(juce::Graphics& g) {
    if (!isDrawingClip_ || drawingClipTrackIndex_ < 0 ||
        drawingClipTrackIndex_ >= static_cast<int>(trackLanes.size())) {
        return;
    }

    const auto& projectDefaults = ProjectManager::getInstance().getCurrentProjectInfo().defaults;

    const auto trackArea = getTrackLaneArea(drawingClipTrackIndex_);
    double start = juce::jmin(drawingClipStartBeat_, drawingClipEndBeat_);
    double end = juce::jmax(drawingClipStartBeat_, drawingClipEndBeat_);
    if (end - start <= 0.000001)
        end = start + beatsPerBar(timeSignatureNumerator, timeSignatureDenominator);

    const int x = beatsToPixel(start);
    const int right = beatsToPixel(end);
    const int width = juce::jmax(10, right - x);
    const auto rect = cutToView({x, trackArea.getY() + 2, width, trackArea.getHeight() - 4});

    const auto colour = juce::Colour(projectDefaults.colourForIndex(drawingClipTrackIndex_));
    g.setColour(colour.withAlpha(0.28f));
    g.fillRoundedRectangle(rect.toFloat(), 3.0f);
    g.setColour(colour.brighter(0.25f).withAlpha(0.9f));
    g.drawRoundedRectangle(rect.toFloat(), 3.0f, 1.0f);
}

void TrackContentPanel::showEmptySpaceContextMenu(const juce::MouseEvent& event) {
    int trackIndex = getTrackIndexAtY(event.y);
    if (trackIndex < 0 || trackIndex >= static_cast<int>(visibleTrackIds_.size()))
        return;

    TrackId trackId = visibleTrackIds_[trackIndex];
    const double clickBeat = pixelToBeats(event.x);
    const double startBeat = snapBeatsToGrid ? snapBeatsToGrid(clickBeat) : clickBeat;

    // Check frozen state
    auto* trackInfo = TrackManager::getInstance().getTrack(trackId);
    bool isFrozen = trackInfo && trackInfo->frozen;

    auto& clipManager = ClipManager::getInstance();
    auto& selectionManager = SelectionManager::getInstance();
    bool hasClipboard = clipManager.hasClipsInClipboard();
    bool hasSelectedClips = !selectionManager.getSelectedClips().empty();

    // "Duplicate Time Selection" only makes sense when an active, visible
    // time selection exists. Same gate Cmd+D uses in MainWindowCommands.
    bool hasTimeSelection = false;
    bool hasLoop = false;
    bool hasCursor = false;
    if (timelineController) {
        const auto& state = timelineController->getState();
        hasTimeSelection = state.selection.isVisuallyActive() && !state.selection.automationOnly;
        hasLoop = state.loop.isValid();
        hasCursor = state.editCursorBeats >= 0.0;
    }

    juce::PopupMenu menu;
    menu.addItem(1, "Create MIDI Clip", !isFrozen);
    menu.addSeparator();
    menu.addItem(2, "Paste", !isFrozen && hasClipboard);
    menu.addItem(5, "Duplicate Selected Clips", !isFrozen && hasSelectedClips);
    menu.addItem(6, "Duplicate Selected Clips With Automation", !isFrozen && hasSelectedClips);
    menu.addItem(7, "Duplicate Selected Clips Without Automation", !isFrozen && hasSelectedClips);
    menu.addItem(4, "Duplicate Time Selection", !isFrozen && hasTimeSelection);
    menu.addSeparator();
    menu.addItem(8, "Insert Time", !isFrozen && hasTimeSelection);
    menu.addItem(9, "Duplicate Time Range", !isFrozen && hasTimeSelection);
    menu.addItem(10, "Duplicate Loop Range", !isFrozen && hasLoop);

    // Range Editing submenu mirrors the Edit menu's Copy/Cut/Delete/Paste-Ripple set.
    juce::PopupMenu rangeMenu;
    rangeMenu.addItem(12, "Copy Time Range", hasTimeSelection);
    rangeMenu.addItem(13, "Cut Time Range", !isFrozen && hasTimeSelection);
    rangeMenu.addItem(14, "Delete Time Range", !isFrozen && hasTimeSelection);
    rangeMenu.addSeparator();
    rangeMenu.addItem(15, "Copy Loop Range", hasLoop);
    rangeMenu.addItem(16, "Cut Loop Range", !isFrozen && hasLoop);
    rangeMenu.addItem(17, "Delete Loop Range", !isFrozen && hasLoop);
    rangeMenu.addSeparator();
    rangeMenu.addItem(18, "Paste (Ripple)", !isFrozen && hasClipboard);
    menu.addSubMenu("Range Editing", rangeMenu);

    // What each selected track plays over the range, clips or none (#3633).
    menu.addSeparator();
    menu.addItem(19, "Bounce In Place", hasTimeSelection);
    menu.addItem(20, "Bounce To New Track", hasTimeSelection);

    menu.addSeparator();
    menu.addItem(11, "Split All Tracks at Cursor", !isFrozen && hasCursor);
    menu.addItem(3, "Select All");

    auto safeThis = juce::Component::SafePointer<TrackContentPanel>(this);

    menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis, trackId, startBeat](int result) {
        if (result == 0)
            return;

        switch (result) {
            case 1: {  // Create MIDI Clip
                if (safeThis)
                    safeThis->createMidiClipAtPosition(trackId, startBeat);
                break;
            }
            case 2: {  // Paste
                const auto target = resolvePasteTarget(
                    ViewModeController::getInstance().getViewMode(),
                    PasteTrackMode::PinToResolvedTrack, PasteInvocation::fromContextTrack(trackId));
                if (!target.ok)
                    break;
                auto cmd =
                    std::make_unique<PasteClipCommand>(BeatPosition{startBeat}, target.trackId);
                auto* cmdPtr = cmd.get();
                UndoManager::getInstance().executeCommand(std::move(cmd));

                const auto& pastedClips = cmdPtr->getPastedClipIds();
                if (!pastedClips.empty()) {
                    std::unordered_set<ClipId> newSelection(pastedClips.begin(), pastedClips.end());
                    SelectionManager::getInstance().selectClips(newSelection);
                }
                break;
            }
            case 3: {  // Select All
                const auto& allClips = ClipManager::getInstance().getArrangementClips();
                std::unordered_set<ClipId> allClipIds;
                for (const auto& clip : allClips) {
                    allClipIds.insert(clip.id);
                }
                SelectionManager::getInstance().selectClips(allClipIds);
                break;
            }
            case 4: {  // Duplicate Time Selection
                if (!safeThis || !safeThis->timelineController)
                    return;
                auto& tc = *safeThis->timelineController;
                const auto& sel = tc.getState().selection;
                if (!sel.isVisuallyActive())
                    return;

                // Resolve which tracks the time selection covers (mirrors
                // MainWindowCommands::resolveTimeSelectionTrackIds).
                std::vector<TrackId> trackIds;
                auto visibleTracks = TrackManager::getInstance().getVisibleTracks(
                    ViewModeController::getInstance().getViewMode());
                if (sel.isAllTracks()) {
                    trackIds = std::move(visibleTracks);
                } else {
                    for (int idx : sel.trackIndices) {
                        if (idx >= 0 && idx < static_cast<int>(visibleTracks.size()))
                            trackIds.push_back(visibleTracks[idx]);
                    }
                }

                auto& cm = ClipManager::getInstance();
                cm.copyBeatRangeToClipboard(sel.startBeats, sel.endBeats, trackIds,
                                            tc.getState().tempo.bpm);
                if (!cm.hasClipsInClipboard())
                    return;

                auto cmd = std::make_unique<PasteClipCommand>(BeatPosition{sel.endBeats});
                UndoManager::getInstance().executeCommand(std::move(cmd));

                // Shift the time selection to the duplicated region so a
                // second invocation extends naturally — same UX Cmd+D gives.
                const double durationBeats = sel.endBeats - sel.startBeats;
                tc.dispatch(SetTimeSelectionBeatsEvent{sel.endBeats, sel.endBeats + durationBeats,
                                                       sel.trackIndices});
                break;
            }
            case 5:  // Duplicate Selected Clips
            case 7:  // Duplicate Selected Clips Without Automation
                if (safeThis)
                    safeThis->duplicateSelectedArrangementClips(false);
                break;
            case 6:  // Duplicate Selected Clips With Automation
                if (safeThis)
                    safeThis->duplicateSelectedArrangementClips(true);
                break;
            case 8:  // Insert Time (ripple)
                if (safeThis && safeThis->onInsertTimeRequested)
                    safeThis->onInsertTimeRequested();
                break;
            case 9:  // Duplicate Time Range (ripple)
                if (safeThis && safeThis->onDuplicateTimeRangeRequested)
                    safeThis->onDuplicateTimeRangeRequested();
                break;
            case 10:  // Duplicate Loop Range (ripple, all tracks)
                if (safeThis && safeThis->onDuplicateLoopRangeRequested)
                    safeThis->onDuplicateLoopRangeRequested();
                break;
            case 11:  // Split All Tracks at Cursor
                if (safeThis && safeThis->onSplitAllTracksAtCursorRequested)
                    safeThis->onSplitAllTracksAtCursorRequested();
                break;
            case 12:  // Copy Time Range
                if (safeThis && safeThis->onCopyTimeRangeRequested)
                    safeThis->onCopyTimeRangeRequested();
                break;
            case 13:  // Cut Time Range
                if (safeThis && safeThis->onCutTimeRangeRequested)
                    safeThis->onCutTimeRangeRequested();
                break;
            case 14:  // Delete Time Range
                if (safeThis && safeThis->onDeleteTimeRangeRequested)
                    safeThis->onDeleteTimeRangeRequested();
                break;
            case 15:  // Copy Loop Range
                if (safeThis && safeThis->onCopyLoopRangeRequested)
                    safeThis->onCopyLoopRangeRequested();
                break;
            case 16:  // Cut Loop Range
                if (safeThis && safeThis->onCutLoopRangeRequested)
                    safeThis->onCutLoopRangeRequested();
                break;
            case 17:  // Delete Loop Range
                if (safeThis && safeThis->onDeleteLoopRangeRequested)
                    safeThis->onDeleteLoopRangeRequested();
                break;
            case 18:  // Paste (Ripple)
                if (safeThis && safeThis->onPasteRippleRequested)
                    safeThis->onPasteRippleRequested();
                break;
            case 19:
            case 20:
                if (safeThis && safeThis->onBounceTimeSelectionRequested)
                    safeThis->onBounceTimeSelectionRequested(
                        result == 19 ? TrackBounceTarget::InPlace : TrackBounceTarget::NewTrack);
                break;
            default:  // menu dismissed
                break;
        }
    });
}

bool TrackContentPanel::duplicateSelectedArrangementClips(bool includeAutomation, bool asGhost) {
    auto& selectionManager = SelectionManager::getInstance();
    auto& clipManager = ClipManager::getInstance();
    const auto selectedClips = selectionManager.getSelectedClips();
    if (selectedClips.empty())
        return false;

    auto commands = createArrangementBlockDuplicateCommands(selectedClips, tempoBPM, asGhost);
    if (commands.empty())
        return false;

    const bool compoundOperation = commands.size() > 1 || includeAutomation;
    if (compoundOperation) {
        UndoManager::getInstance().beginCompoundOperation(
            asGhost ? "Duplicate Clips as Ghosts"
                    : (includeAutomation ? "Duplicate Clips With Automation" : "Duplicate Clips"));
    }

    std::unordered_set<ClipId> newClipIds;
    for (auto& cmd : commands) {
        const auto sourceClipId = cmd->getSourceClipId();
        auto* cmdPtr = cmd.get();
        UndoManager::getInstance().executeCommand(std::move(cmd));
        const ClipId newId = cmdPtr->getDuplicatedClipId();
        if (newId != INVALID_CLIP_ID)
            newClipIds.insert(newId);

        if (!includeAutomation || newId == INVALID_CLIP_ID)
            continue;

        const auto* sourceClip = clipManager.getClip(sourceClipId);
        const auto* duplicatedClip = clipManager.getClip(newId);
        if (!sourceClip || !duplicatedClip)
            continue;

        const double sourceStartBeat = sourceClip->getStartBeats(tempoBPM);
        const double sourceEndBeat = sourceClip->getEndBeats(tempoBPM);
        const double destinationStartBeat = duplicatedClip->getStartBeats(tempoBPM);
        auto automationCmd = std::make_unique<DuplicateAutomationTimeSelectionCommand>(
            sourceStartBeat, sourceEndBeat, std::vector<TrackId>{sourceClip->trackId},
            destinationStartBeat);
        if (automationCmd->canDuplicatePoints())
            UndoManager::getInstance().executeCommand(std::move(automationCmd));
    }

    if (compoundOperation)
        UndoManager::getInstance().endCompoundOperation();

    if (!newClipIds.empty())
        selectionManager.selectClips(newClipIds);

    return true;
}

void TrackContentPanel::timerCallback() {
    // Toggle edit cursor blink state
    editCursorBlinkVisible_ = !editCursorBlinkVisible_;

    // Bounded repaint: only the cursor strip, not the entire 65000px component
    if (timelineController && selectedTrackIndex >= 0 &&
        selectedTrackIndex < static_cast<int>(trackLanes.size())) {
        const double editCursorBeats = timelineController->getState().editCursorBeats;
        if (editCursorBeats >= 0) {
            int cursorX = beatsToPixel(editCursorBeats);
            auto trackArea = getTrackLaneArea(selectedTrackIndex);
            repaint(juce::Rectangle<int>(cursorX - 3, trackArea.getY(), 6, trackArea.getHeight()));
        }
    }
}

juce::String TrackContentPanel::getTooltip() {
    const auto at = getMouseXYRelative();
    const int track = getTrackIndexAtY(at.y);
    if (track < 0 || track >= static_cast<int>(visibleTrackIds_.size()))
        return {};

    switch (EditToolState::arrangement().getTool()) {
        case EditTool::Slice:
            return "Slice: click a clip to split it there.";
        case EditTool::Glue:
            return "Glue: click a clip to join it with the next clip on the track.";
        case EditTool::Erase:
            return "Erase: click a clip to delete it. Drag across clips to delete them.";
        default:
            break;
    }

    if (bool isLeftEdge = false; isOnSelectionEdge(at.x, at.y, isLeftEdge))
        return isLeftEdge ? "Drag to change where the time selection starts. Clips in the "
                            "selection are trimmed."
                          : "Drag to change where the time selection ends. Clips in the "
                            "selection are trimmed.";
    if (isOnExistingSelection(at.x, at.y))
        return "Drag to move the time selection and the clips in it. Double-click an empty part to "
               "make a clip. Right-click for the menu.";
    if (isInUpperTrackZone(at.y))
        return "Drag to select clips. Double-click to add a MIDI clip. Alt-drag to draw a clip. "
               "Right-click for the menu.";
    return "Drag to select a time range. Double-click to add a MIDI clip. Alt-drag to draw a clip. "
           "Right-click for the menu.";
}

void TrackContentPanel::mouseMove(const juce::MouseEvent& event) {
    updateCursorForPosition(event.x, event.y);
}

void TrackContentPanel::mouseWheelMove(const juce::MouseEvent& event,
                                       const juce::MouseWheelDetails& wheel) {
    // Resolve the wheel into a parametric arrangement action (#21) and hand it
    // to MainView (#26). event.getPosition() is content-space here (this panel
    // is the viewed component of the track-content viewport), so it doubles as
    // the cursor anchor for zoom. Consuming the event keeps the enclosing
    // Viewport from doing its own (vertical-only) scroll, which is what left a
    // plain wheel dead over the arrangement on Linux.
    const auto gesture = GestureRouter::getInstance().resolve(GestureContext::Arrangement, wheel,
                                                              event.mods, event.getPosition());

    if (gesture.isNone()) {
        Component::mouseWheelMove(event, wheel);
        return;
    }

    if (onArrangementGesture) {
        onArrangementGesture(gesture);
    }
}

bool TrackContentPanel::isInUpperTrackZone(int y) const {
    // Shared hit tester (#1721): upper half of the lane under y.
    return interaction::panelHit(0, y, makePanelHitSnapshot(0, y)).inUpperZone;
}

interaction::PanelSnapshot TrackContentPanel::makePanelHitSnapshot(int x, int y) const {
    interaction::PanelSnapshot s;

    if (timelineController) {
        const auto& selection = timelineController->getState().selection;
        s.selectionActive = selection.isActive();
        s.selStartBeats = selection.startBeats;
        s.selEndBeats = selection.endBeats;
        s.selectedTracks = &selection.trackIndices;
    }

    s.pixelsPerBeat = currentZoom;
    s.leftPadding = LayoutConfig::TIMELINE_LEFT_PADDING;
    s.scrollX = scrollX_;

    // Lane hit bands mirror getTrackIndexAtY: a track's own height only,
    // advancing past its automation lanes.
    int currentY = 0;
    s.lanes.reserve(trackLanes.size());
    for (size_t i = 0; i < trackLanes.size(); ++i) {
        interaction::PanelSnapshot::Lane lane;
        lane.hitTop = currentY;
        lane.hitHeight = static_cast<int>(trackLanes[i]->height * verticalZoom);
        lane.area = getTrackLaneArea(static_cast<int>(i));
        s.lanes.push_back(lane);
        currentY += getTrackTotalHeight(static_cast<int>(i));
    }

    s.clipAtPoint = getClipComponentAt(x, y) != nullptr;
    return s;
}

void TrackContentPanel::updateCursorForPosition(int x, int y) {
    // Alt is the clip pencil: hovering a drawable empty lane area with Alt
    // held shows the pen before the gesture starts. (Shift can't advertise —
    // it's the Shift+wheel scroll modifier, and flashing the pen on every
    // Shift press read as noise.)
    const auto tool = EditToolState::arrangement().getTool();
    if ((juce::ModifierKeys::currentModifiers.isAltDown() || tool == EditTool::Pencil) &&
        canDrawClipAt(x, y)) {
        setMouseCursor(CursorManager::getInstance().getNoteDrawCursor());
        return;
    }
    if (tool != EditTool::Pencil && getClipComponentAt(x, y) != nullptr) {
        if (auto toolCursor = cursorForEditTool(tool)) {
            setMouseCursor(*toolCursor);
            return;
        }
    }
    // Zone model + cursor policy live in the shared hit tester (#1719), so
    // the cursor and the mouseDown gesture can never disagree.
    const auto hit = interaction::panelHit(x, y, makePanelHitSnapshot(x, y));
    const auto mods = interaction::ModifierSnapshot::from(juce::ModifierKeys::currentModifiers);
    setMouseCursor(interaction::toJuceCursor(interaction::panelCursor(hit, mods)));
}

bool TrackContentPanel::canDrawClipAt(int x, int y) {
    // Mirrors the mouseDown pencil branch's eligibility checks.
    if (getClipComponentAt(x, y) != nullptr)
        return false;
    if (!isInSelectableArea(x, y) || isOnExistingSelection(x, y))
        return false;
    bool edgeIsLeft = false;
    if (isOnSelectionEdge(x, y, edgeIsLeft))
        return false;
    const int trackIndex = getTrackIndexAtY(y);
    return trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size());
}

bool TrackContentPanel::clipIsEditable(ClipId clipId) const {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr)
        return false;
    const auto* track = TrackManager::getInstance().getTrack(clip->trackId);
    return track == nullptr || !track->frozen;
}

bool TrackContentPanel::handleToolMouseDown(const juce::MouseEvent& event) {
    const auto tool = EditToolState::arrangement().getTool();
    if (event.mods.isPopupMenu() ||
        (tool != EditTool::Slice && tool != EditTool::Glue && tool != EditTool::Erase))
        return false;

    if (tool == EditTool::Erase) {
        isErasingSweep_ = true;
        UndoManager::getInstance().beginCompoundOperation("Erase Clips");
        eraseClipAt(event.x, event.y);
        return true;
    }

    auto* clipComp = getClipComponentAt(event.x, event.y);
    if (clipComp == nullptr || !clipIsEditable(clipComp->getClipId()))
        return true;
    const auto clipId = clipComp->getClipId();
    const auto& clips = ClipManager::getInstance();
    const auto* clip = clips.getClip(clipId);
    const double bpm = getTempo();

    if (tool == EditTool::Slice) {
        const double beat = snappedBeatForPixel(event.x);
        if (beat > clip->getStartBeats(bpm) && beat < clip->getEndBeats(bpm))
            UndoManager::getInstance().executeCommand(
                std::make_unique<SplitClipCommand>(clipId, BeatPosition{beat}, bpm));
        return true;
    }

    // Glue: join with the next clip on the same track.
    ClipId nextId = INVALID_CLIP_ID;
    double nextStart = 0.0;
    for (auto id : clips.getClipsOnTrack(clip->trackId, clip->view)) {
        const auto* other = clips.getClip(id);
        if (id == clipId || other == nullptr ||
            other->getStartBeats(bpm) < clip->getStartBeats(bpm))
            continue;
        if (nextId == INVALID_CLIP_ID || other->getStartBeats(bpm) < nextStart) {
            nextId = id;
            nextStart = other->getStartBeats(bpm);
        }
    }
    if (nextId != INVALID_CLIP_ID) {
        const auto join = joinClipsInApp({clipId, nextId}, audioEngine_, bpm);
        if (join.joined != INVALID_CLIP_ID)
            SelectionManager::getInstance().selectClip(join.joined);
        else if (join.refusal.isNotEmpty())
            daw::ui::Toast::showGlobal(join.refusal);
    }
    return true;
}

void TrackContentPanel::eraseClipAt(int x, int y) {
    if (auto* clipComp = getClipComponentAt(x, y)) {
        const auto clipId = clipComp->getClipId();
        if (clipIsEditable(clipId)) {
            SelectionManager::getInstance().clearSelection();
            UndoManager::getInstance().executeCommand(std::make_unique<DeleteClipCommand>(clipId));
        }
    }
}

void TrackContentPanel::changeListenerCallback(juce::ChangeBroadcaster* source) {
    if (source == &TrackRowExtensions::getInstance()) {
        extensionsChanged();
        return;
    }
    refreshCursorFromMouse();
}

void TrackContentPanel::modifierKeysChanged(const juce::ModifierKeys& modifiers) {
    // Alt is the pencil while held, as in the MIDI editor; the tool itself swaps so the corner's
    // tool button follows it. The cursor swaps without waiting for a mouse move.
    EditToolState::arrangement().setAltHeld(modifiers.isAltDown());
    refreshCursorFromMouse();

    // The first drag of a move splits the clips, so it takes a real one.
    if ((isMovingSelection && !needsSplitOnFirstDrag_) ||
        currentDragType_ == DragType::ResizeSelectionLeft ||
        currentDragType_ == DragType::ResizeSelectionRight)
        interaction::replayDrag();

    // Cmd on a time-selection move or copy keeps what it lands on (#3664).
    if (isMovingSelection && juce::Component::isMouseButtonDownAnywhere()) {
        if (modifiers.isCommandDown()) {
            setMouseCursor(interaction::toJuceCursor(interaction::CursorKind::Overlap));
        } else {
            setMouseCursor(interaction::toJuceCursor(isCopyingSelection_
                                                         ? interaction::CursorKind::Copying
                                                         : interaction::CursorKind::DraggingHand));
        }
    }
}

void TrackContentPanel::mouseExit(const juce::MouseEvent& event) {
    // Alt released elsewhere never reaches this panel, so leaving it ends the swap.
    if (!event.mods.isAltDown())
        EditToolState::arrangement().setAltHeld(false);
}

void TrackContentPanel::refreshCursorFromMouse() {
    // Idle-hover only: during a gesture the drag owns the cursor, and when
    // the mouse is over a child (clip) that child owns it — isMouseOver()
    // without children covers both the panel test and pointer presence.
    if (!isMouseOver() || juce::Component::isMouseButtonDownAnywhere())
        return;

    const auto pos = getMouseXYRelative();
    updateCursorForPosition(pos.x, pos.y);
}

// ============================================================================
// ClipManagerListener Implementation
// ============================================================================

void TrackContentPanel::clipsChanged() {
    groupExtentCacheDirty_ = true;
    rebuildClipComponents();
}

void TrackContentPanel::trackDevicesChanged(TrackId trackId) {
    for (auto& clipComp : clipComponents_)
        if (const auto* clip = ClipManager::getInstance().getClip(clipComp->getClipId());
            clip != nullptr && clip->trackId == trackId)
            clipComp->repaint();
}

void TrackContentPanel::clipPropertyChanged(ClipId clipId) {
    groupExtentCacheDirty_ = true;
    // Find the clip component and update its position/size
    for (auto& clipComp : clipComponents_) {
        if (clipComp->getClipId() == clipId) {
            // Skip if THIS clip is the one being dragged (it manages its own bounds)
            if (clipComp->isCurrentlyDragging()) {
                break;
            }
            // Update all clip positions (updateClipComponentPositions already
            // skips dragging clips internally)
            updateClipOverlapRanges();
            updateClipComponentPositions();
            restackClipComponents();

            // What one clip draws depends on the clips it overlaps: AUTO-XFADE
            // or play-through on this one changes the fade its neighbour draws
            // and whether it shows through. Neither moves that neighbour, so
            // nothing else would repaint it (#2003).
            if (const auto* clip = ClipManager::getInstance().getClip(clipId))
                repaintClipsOnTrack(clip->trackId);
            break;
        }
    }
}

void TrackContentPanel::clipSelectionChanged(ClipId clipId) {
    // Grab keyboard focus to ensure shortcuts work after selection changes.
    // Guarded by isShowing(): selection events can arrive while the panel is
    // off-screen (e.g. during undo tear-down, or when another view is active),
    // and grabbing focus on a hidden component fires juce_Component.cpp:2752.
    // Selecting a device or track clears the clip selection too, and that must
    // not pull focus out of the panel it happened in (#3232).
    if (clipId != INVALID_CLIP_ID && isShowing())
        grabKeyboardFocus();

    // Derive selected track from clip so edit cursor draws on the right lane
    if (clipId != INVALID_CLIP_ID) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip) {
            selectedTrackIndex = -1;
            for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
                if (visibleTrackIds_[i] == clip->trackId) {
                    selectedTrackIndex = static_cast<int>(i);
                    break;
                }
            }
        }
    }

    // Repaint to update selection visuals
    repaintVisible();
}

// ============================================================================
// Clip Management
// ============================================================================

void TrackContentPanel::rebuildClipComponents() {
    // Remove all existing clip components
    clipComponents_.clear();

    // Arrangement clips only, added bottom to top so child z-order is the draw order.
    auto clips = ClipManager::getInstance().getArrangementClips();
    std::ranges::sort(clips, {}, clipDrawOrder);

    // Create a component for each clip that belongs to a visible track
    for (const auto& clip : clips) {
        // Check if clip's track is visible
        auto it = std::ranges::find(visibleTrackIds_, clip.trackId);
        if (it == visibleTrackIds_.end()) {
            continue;  // Track not visible
        }

        auto clipComp = std::make_unique<ClipComponent>(clip.id, this);

        // Set up callbacks - all clip operations go through the undo system
        clipComp->onClipMoved = [this](ClipId id, double newStartBeat, TrackId newTrackId,
                                       bool keepsOverlap) {
            // A track that refuses the clip leaves it on its own.
            if (newTrackId != INVALID_TRACK_ID) {
                const auto* target = TrackManager::getInstance().getTrack(newTrackId);
                const auto* dragged = ClipManager::getInstance().getClip(id);
                if (target == nullptr || dragged == nullptr || !trackAcceptsClip(*target, *dragged))
                    newTrackId = INVALID_TRACK_ID;
            }
            auto move = std::make_unique<MoveClipCommand>(id, BeatPosition{newStartBeat},
                                                          getTempo(), newTrackId);
            move->setKeepsOverlap(keepsOverlap);
            UndoManager::getInstance().executeCommand(std::move(move));
        };

        clipComp->onClipResized = [this](ClipId id, double newLengthBeats, bool fromStart,
                                         bool keepsOverlap) {
            const auto* draggedClip = ClipManager::getInstance().getClip(id);
            if (!draggedClip)
                return;
            const double bpm = getTempo();
            const double lengthDelta = newLengthBeats - draggedClip->placement.lengthBeats;

            const auto& selected = SelectionManager::getInstance().getSelectedClips();
            auto clipsToResize = (selected.size() > 1 && selected.count(id))
                                     ? selected
                                     : std::unordered_set<ClipId>{id};

            if (clipsToResize.size() > 1)
                UndoManager::getInstance().beginCompoundOperation("Resize Clips");

            // Every length comes from the clips as the gesture found them, and none of them
            // trims another (#3664).
            std::vector<std::pair<ClipId, double>> lengths;
            for (auto cid : clipsToResize) {
                const auto* c = ClipManager::getInstance().getClip(cid);
                if (!c)
                    continue;
                const double clipLen = juce::jmax(ClipOperations::MIN_CLIP_LENGTH * bpm / 60.0,
                                                  c->placement.lengthBeats + lengthDelta);
                lengths.emplace_back(cid, clipLen);
            }
            for (const auto& [cid, clipLen] : lengths) {
                auto cmd =
                    std::make_unique<ResizeClipCommand>(cid, BeatDuration{clipLen}, fromStart, bpm);
                if (clipsToResize.size() > 1)
                    cmd->setTogether(clipsToResize);
                cmd->setKeepsOverlap(keepsOverlap);
                UndoManager::getInstance().executeCommand(std::move(cmd));
            }

            if (clipsToResize.size() > 1)
                UndoManager::getInstance().endCompoundOperation();
        };

        clipComp->onClipSelected = [](ClipId id) {
            SelectionManager::getInstance().selectClip(id);
            focusClipEditorTab(id);
        };

        clipComp->onClipDoubleClicked = [](ClipId id) {
            // Double-click is the explicit "open the clip editor" gesture, so
            // this is one of the few places allowed to expand the bottom panel.
            // Double-clicking again closes it.
            const auto* clip = ClipManager::getInstance().getClip(id);
            if (!clip)
                return;

            auto& panelController = daw::ui::PanelController::getInstance();
            bool isCollapsed =
                panelController.getPanelState(daw::ui::PanelLocation::Bottom).collapsed;
            if (isCollapsed) {
                panelController.setCollapsed(daw::ui::PanelLocation::Bottom, false);
                focusClipEditorTab(id);
            } else {
                panelController.setCollapsed(daw::ui::PanelLocation::Bottom, true);
            }
        };

        clipComp->onClipSplit = [this](ClipId id, double splitBeat) {
            auto cmd = std::make_unique<SplitClipCommand>(id, BeatPosition{splitBeat}, getTempo());
            UndoManager::getInstance().executeCommand(std::move(cmd));

            // Get the created clip ID for selection (we need to look it up)
            // The split command stores the created ID, but we don't have access to it here
            // For now, the selection will be handled by the command or we need to refactor
        };

        // Wire up render callbacks (bubble up to MainWindow which has engine access)
        clipComp->onClipRenderRequested = [this](ClipId id) {
            if (onClipRenderRequested)
                onClipRenderRequested(id);
        };
        clipComp->onRenderTimeSelectionRequested = [this]() {
            if (onRenderTimeSelectionRequested)
                onRenderTimeSelectionRequested();
        };
        clipComp->onInsertTimeRequested = [this]() {
            if (onInsertTimeRequested)
                onInsertTimeRequested();
        };
        clipComp->onDuplicateTimeRangeRequested = [this]() {
            if (onDuplicateTimeRangeRequested)
                onDuplicateTimeRangeRequested();
        };
        clipComp->onDuplicateLoopRangeRequested = [this]() {
            if (onDuplicateLoopRangeRequested)
                onDuplicateLoopRangeRequested();
        };
        clipComp->onSplitAllTracksAtCursorRequested = [this]() {
            if (onSplitAllTracksAtCursorRequested)
                onSplitAllTracksAtCursorRequested();
        };
        clipComp->onCopyTimeRangeRequested = [this]() {
            if (onCopyTimeRangeRequested)
                onCopyTimeRangeRequested();
        };
        clipComp->onCutTimeRangeRequested = [this]() {
            if (onCutTimeRangeRequested)
                onCutTimeRangeRequested();
        };
        clipComp->onDeleteTimeRangeRequested = [this]() {
            if (onDeleteTimeRangeRequested)
                onDeleteTimeRangeRequested();
        };
        clipComp->onCopyLoopRangeRequested = [this]() {
            if (onCopyLoopRangeRequested)
                onCopyLoopRangeRequested();
        };
        clipComp->onCutLoopRangeRequested = [this]() {
            if (onCutLoopRangeRequested)
                onCutLoopRangeRequested();
        };
        clipComp->onDeleteLoopRangeRequested = [this]() {
            if (onDeleteLoopRangeRequested)
                onDeleteLoopRangeRequested();
        };
        clipComp->onPasteRippleRequested = [this]() {
            if (onPasteRippleRequested)
                onPasteRippleRequested();
        };
        clipComp->onBounceInPlaceRequested = [this](ClipId id) {
            if (onBounceInPlaceRequested)
                onBounceInPlaceRequested(id);
        };
        clipComp->onBounceToNewTrackRequested = [this](ClipId id) {
            if (onBounceToNewTrackRequested)
                onBounceToNewTrackRequested(id);
        };

        // Wire up grid snapping
        clipComp->snapBeatsToGrid = snapBeatsToGrid;

        addAndMakeVisible(clipComp.get());
        clipComponents_.push_back(std::move(clipComp));
    }

    updateClipOverlapRanges();
    updateClipComponentPositions();
}

void TrackContentPanel::updateClipOverlapRanges() {
    // Which stretch of each clip has another clip playing with it (#2003). It takes a whole
    // lane, and only the clips themselves move it, so a scroll or zoom never recomputes it (#3747).
    auto& clipManager = ClipManager::getInstance();
    std::unordered_map<TrackId, int> clipsOnTrack;
    for (const auto& clipComp : clipComponents_)
        if (const auto* clip = clipManager.getClip(clipComp->getClipId()))
            ++clipsOnTrack[clip->trackId];

    std::unordered_map<TrackId, std::vector<ClipInfo>> stackedLanes;
    for (const auto& clipComp : clipComponents_)
        if (const auto* clip = clipManager.getClip(clipComp->getClipId());
            clip != nullptr && clipsOnTrack[clip->trackId] > 1)
            stackedLanes[clip->trackId].push_back(*clip);

    for (auto& clipComp : clipComponents_) {
        const auto* clip = clipManager.getClip(clipComp->getClipId());
        const auto lane = clip != nullptr ? stackedLanes.find(clip->trackId) : stackedLanes.end();
        if (lane == stackedLanes.end()) {
            clipComp->setBothPlayRanges({});
            clipComp->setShowThroughRanges({});
            continue;
        }
        clipComp->setBothPlayRanges(computeBothPlayRanges(lane->second, clip->id));
        clipComp->setShowThroughRanges(computeShowThroughRanges(lane->second, clip->id));
    }
}

void TrackContentPanel::updateClipComponentPositions() {
    const int visibleLeft = 0;
    const int visibleRight = getWidth();

    for (auto& clipComp : clipComponents_) {
        const auto* clip = ClipManager::getInstance().getClip(clipComp->getClipId());
        if (!clip) {
            continue;
        }

        // Skip clips that are being dragged - they manage their own position
        if (clipComp->isCurrentlyDragging()) {
            continue;
        }

        // Find the track index
        auto it = std::ranges::find(visibleTrackIds_, clip->trackId);
        if (it == visibleTrackIds_.end()) {
            clipComp->setVisible(false);
            continue;
        }

        int trackIndex = static_cast<int>(std::distance(visibleTrackIds_.begin(), it));
        auto trackArea = getTrackLaneArea(trackIndex);

        // Clip bounds in the beat domain (currentZoom is ppb).
        double startBeats = clip->placement.startBeat;
        double clipBeats = clip->placement.lengthBeats;
        int clipX = beatsToPixel(startBeats);
        int clipWidth = beatsToPixel(startBeats + clipBeats) - clipX;

        // Cull clips entirely outside the visible viewport area
        if (clipX + clipWidth < visibleLeft || clipX > visibleRight) {
            clipComp->setVisible(false);
            continue;
        }

        // Inset from track edges
        int clipY = trackArea.getY() + 2;
        int clipHeight = trackArea.getHeight() - 4;
        int finalWidth = juce::jmax(10, clipWidth);

        clipComp->setExtent({clipX, clipY, finalWidth, clipHeight});
        clipComp->setVisible(true);
    }
}

void TrackContentPanel::restackClipComponents() {
    // A move or trim raises a clip's stackOrder with only a property change, which does not
    // rebuild, so the child order is brought back in line here. A clip mid-drag stays on top.
    struct Entry {
        ClipComponent* component;
        DrawOrder drawOrder;
    };
    auto& clipManager = ClipManager::getInstance();
    std::vector<Entry> order;  // current child order, bottom to top
    for (auto* child : getChildren()) {
        auto* clipComp = dynamic_cast<ClipComponent*>(child);
        if (clipComp == nullptr || clipComp->isCurrentlyDragging())
            continue;
        if (const auto* clip = clipManager.getClip(clipComp->getClipId()))
            order.push_back({clipComp, clipDrawOrder(*clip)});
    }
    if (std::ranges::is_sorted(order, {}, &Entry::drawOrder))
        return;

    std::ranges::sort(order, {}, &Entry::drawOrder);
    for (size_t i = order.size(); i-- > 1;)
        order[i - 1].component->toBehind(order[i].component);
}

// ============================================================================
// Marquee Selection
// ============================================================================

void TrackContentPanel::startMarqueeSelection(const juce::Point<int>& startPoint) {
    isMarqueeActive_ = true;
    marqueeStartPoint_ = startPoint;
    marqueeRect_ = juce::Rectangle<int>(startPoint.x, startPoint.y, 0, 0);
    marqueePreviewClips_.clear();
    currentDragType_ = DragType::Marquee;
}

void TrackContentPanel::updateMarqueeSelection(const juce::Point<int>& currentPoint) {
    if (!isMarqueeActive_) {
        return;
    }

    // Calculate marquee rectangle from start and current point
    int x1 = juce::jmin(marqueeStartPoint_.x, currentPoint.x);
    int y1 = juce::jmin(marqueeStartPoint_.y, currentPoint.y);
    int x2 = juce::jmax(marqueeStartPoint_.x, currentPoint.x);
    int y2 = juce::jmax(marqueeStartPoint_.y, currentPoint.y);

    marqueeRect_ = juce::Rectangle<int>(x1, y1, x2 - x1, y2 - y1);

    // Update highlighted clips
    updateMarqueeHighlights();
    repaintVisible();
}

void TrackContentPanel::finishMarqueeSelection(bool addToSelection) {
    if (!isMarqueeActive_) {
        return;
    }

    isMarqueeActive_ = false;

    // Get all clips in the marquee rectangle
    auto clipsInRect = getClipsInRect(marqueeRect_);

    // Only update selection if we actually captured some clips
    // This prevents accidental selection clearing from tiny marquee drags
    if (!clipsInRect.empty() || marqueeRect_.getWidth() > 10 || marqueeRect_.getHeight() > 10) {
        if (addToSelection) {
            // Add to existing selection (Cmd/Ctrl held)
            for (ClipId clipId : clipsInRect) {
                SelectionManager::getInstance().addClipToSelection(clipId);
            }
        } else {
            // Replace selection
            SelectionManager::getInstance().selectClips(clipsInRect);
        }

        // Point the editor at the first clip caught by the marquee
        if (!clipsInRect.empty())
            focusClipEditorTab(*clipsInRect.begin());
    }
    // If marquee was tiny and caught nothing, preserve existing selection

    // Clear marquee preview highlights
    for (auto& clipComp : clipComponents_) {
        clipComp->setMarqueeHighlighted(false);
    }
    marqueePreviewClips_.clear();
    marqueeRect_ = juce::Rectangle<int>();

    repaintVisible();
}

std::unordered_set<ClipId> TrackContentPanel::getClipsInRect(
    const juce::Rectangle<int>& rect) const {
    std::unordered_set<ClipId> result;

    for (const auto& clipComp : clipComponents_) {
        if (clipComp->getBounds().intersects(rect)) {
            result.insert(clipComp->getClipId());
        }
    }

    return result;
}

void TrackContentPanel::paintMarqueeRect(juce::Graphics& g) {
    if (!isMarqueeActive_ || marqueeRect_.isEmpty()) {
        return;
    }

    // Semi-transparent white fill
    g.setColour(juce::Colours::white.withAlpha(0.15f));
    g.fillRect(marqueeRect_);

    // White border
    g.setColour(juce::Colours::white.withAlpha(0.8f));
    g.drawRect(marqueeRect_, 1);
}

void TrackContentPanel::updateMarqueeHighlights() {
    auto clipsInRect = getClipsInRect(marqueeRect_);

    // Update clip components
    for (auto& clipComp : clipComponents_) {
        bool inMarquee = clipsInRect.find(clipComp->getClipId()) != clipsInRect.end();
        clipComp->setMarqueeHighlighted(inMarquee);
    }

    marqueePreviewClips_ = std::move(clipsInRect);
}

bool TrackContentPanel::checkIfMarqueeNeeded(const juce::Point<int>& currentPoint) const {
    // Create a rectangle from drag start to current point
    int x1 = juce::jmin(mouseDownX, currentPoint.x);
    int y1 = juce::jmin(mouseDownY, currentPoint.y);
    int x2 = juce::jmax(mouseDownX, currentPoint.x);
    int y2 = juce::jmax(mouseDownY, currentPoint.y);

    // Ensure minimum dimensions for intersection check
    // (a zero-height rect won't intersect anything)
    int width = juce::jmax(1, x2 - x1);
    int height = juce::jmax(1, y2 - y1);

    // Expand vertically to cover the track the user clicked in
    // This ensures horizontal drags still detect clips
    int trackIndex = getTrackIndexAtY(mouseDownY);
    if (trackIndex >= 0) {
        auto trackArea = getTrackLaneArea(trackIndex);
        y1 = trackArea.getY();
        height = trackArea.getHeight();
    }

    juce::Rectangle<int> dragRect(x1, y1, width, height);

    // Check if any clips are intersected by the drag rectangle
    for (const auto& clipComp : clipComponents_) {
        if (clipComp->getBounds().intersects(dragRect)) {
            return true;  // Marquee selection needed
        }
    }

    return false;  // Time selection (no clips crossed)
}

// ============================================================================
// Keyboard Handling
// ============================================================================

bool TrackContentPanel::keyStateChanged(bool isKeyDown) {
    EditToolState::arrangement().handleKeyStateChanged();
    return juce::Component::keyStateChanged(isKeyDown);
}

bool TrackContentPanel::keyPressed(const juce::KeyPress& key) {
    auto& selectionManager = SelectionManager::getInstance();
    auto forwardToParent = [this, &key]() {
        auto* parent = getParentComponent();
        while (parent != nullptr) {
            if (parent->keyPressed(key))
                return true;
            parent = parent->getParentComponent();
        }
        return false;
    };

    // Note: Cmd+Z / Cmd+Shift+Z (undo/redo) are handled globally by
    // MainComponent's ApplicationCommandManager key mappings.

    if (cornerShortcutActive(ViewModeController::getInstance().getViewMode(),
                             CornerButton::EditTool) &&
        EditToolState::arrangement().handleKeyPressed(key))
        return true;

    // Cmd/Ctrl+A: Select all clips
    if (key == juce::KeyPress('a', juce::ModifierKeys::commandModifier, 0)) {
        std::unordered_set<ClipId> allClips;
        for (const auto& clipComp : clipComponents_) {
            allClips.insert(clipComp->getClipId());
        }
        selectionManager.selectClips(allClips);
        return true;
    }

    // Escape clears the clip selection, time selection and edit cursor (#1722). It consumes the
    // key, so neither MainView's handler nor the Escape command runs while this has focus.
    if (key == juce::KeyPress::escapeKey) {
        selectionManager.clearSelection();
        if (timelineController) {
            timelineController->dispatch(ClearTimeSelectionEvent{});
            timelineController->dispatch(SetEditCursorEvent{-1.0});
        }
        if (isMarqueeActive_) {
            isMarqueeActive_ = false;
            marqueePreviewClips_.clear();
            for (auto& clipComp : clipComponents_) {
                clipComp->setMarqueeHighlighted(false);
            }
            repaintVisible();
        }
        if (isMovingMultipleClips_) {
            cancelMultiClipDrag();
        }
        return true;
    }

    // Delete/Backspace: time-selection delete takes priority, then selected clips
    if (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey) {
        if (timelineController && timelineController->getState().selection.isVisuallyActive() &&
            !timelineController->getState().selection.automationOnly) {
            const auto& state = timelineController->getState();
            const auto& sel = state.selection;

            // Resolve track IDs from selection indices
            std::vector<TrackId> trackIds;
            if (sel.trackIndices.empty()) {
                trackIds = visibleTrackIds_;
            } else {
                for (int idx : sel.trackIndices) {
                    if (idx >= 0 && idx < static_cast<int>(visibleTrackIds_.size()))
                        trackIds.push_back(visibleTrackIds_[idx]);
                }
            }

            const double cursorBeats = sel.startBeats;
            auto cmd = std::make_unique<DeleteTimeSelectionCommand>(sel.startBeats, sel.endBeats,
                                                                    trackIds, state.tempo.bpm);
            UndoManager::getInstance().executeCommand(std::move(cmd));

            timelineController->dispatch(SetEditCursorEvent{cursorBeats});
            timelineController->dispatch(ClearTimeSelectionEvent{});
            return true;
        }

        const auto& selectedClips = selectionManager.getSelectedClips();
        if (!selectedClips.empty()) {
            // Copy to vector since we're modifying during iteration
            std::vector<ClipId> clipsToDelete(selectedClips.begin(), selectedClips.end());

            // Use compound operation to group all deletes into single undo step
            if (clipsToDelete.size() > 1) {
                UndoManager::getInstance().beginCompoundOperation("Delete Clips");
            }

            for (ClipId clipId : clipsToDelete) {
                auto cmd = std::make_unique<DeleteClipCommand>(clipId);
                UndoManager::getInstance().executeCommand(std::move(cmd));
            }

            if (clipsToDelete.size() > 1) {
                UndoManager::getInstance().endCompoundOperation();
            }

            selectionManager.clearSelection();
            grabKeyboardFocus();  // Keep focus for subsequent operations
            return true;
        }
    }

    // Cmd/Ctrl+D: Duplicate selected clips
    if (key == juce::KeyPress('d', juce::ModifierKeys::commandModifier, 0)) {
        if (timelineController && timelineController->getState().selection.isVisuallyActive()) {
            return forwardToParent();
        }

        if (duplicateSelectedArrangementClips(false)) {
            grabKeyboardFocus();  // Keep focus for subsequent operations
            return true;
        }
    }

    // NOTE: Cmd+C, Cmd+V, Cmd+X are now handled by ApplicationCommandManager in MainWindow
    // These old handlers have been removed to prevent double-handling

    // B: Blade - Split clips at edit cursor position
    // Works on selected clips if they contain the cursor, otherwise splits any clip under cursor
    if (key == juce::KeyPress('b')) {
        if (!timelineController) {
            return false;
        }

        const auto& state = timelineController->getState();
        const double splitBeat = state.editCursorBeats;

        // Can't split if edit cursor is not set
        if (splitBeat < 0) {
            return false;
        }

        // Collect clips to split
        std::vector<ClipId> clipsToSplit;
        const auto& selectedClips = selectionManager.getSelectedClips();
        const auto containsSplitTime = [splitBeat](const ClipInfo& clip) {
            return splitBeat > clip.placement.startBeat && splitBeat < clip.placement.endBeat();
        };

        // First, check if any selected clips contain the edit cursor
        for (ClipId clipId : selectedClips) {
            const auto* clip = ClipManager::getInstance().getClip(clipId);
            if (clip && containsSplitTime(*clip)) {
                clipsToSplit.push_back(clipId);
            }
        }

        // If no selected clips at cursor, find ANY arrangement clip that contains the cursor
        if (clipsToSplit.empty()) {
            const auto& allClips = ClipManager::getInstance().getArrangementClips();
            for (const auto& clip : allClips) {
                if (containsSplitTime(clip)) {
                    clipsToSplit.push_back(clip.id);
                }
            }
        }

        // Nothing to split
        if (clipsToSplit.empty()) {
            return false;
        }

        // Use compound operation to group all splits into single undo step
        if (clipsToSplit.size() > 1) {
            UndoManager::getInstance().beginCompoundOperation("Split Clips");
        }

        // Split each clip through the undo system
        for (ClipId clipId : clipsToSplit) {
            auto cmd =
                std::make_unique<SplitClipCommand>(clipId, BeatPosition{splitBeat}, getTempo());
            UndoManager::getInstance().executeCommand(std::move(cmd));
        }

        if (clipsToSplit.size() > 1) {
            UndoManager::getInstance().endCompoundOperation();
        }

        return true;
    }

    // Forward unhandled keys up the parent chain for command manager processing
    // Walk up past the Viewport to reach MainView/MainComponent where ApplicationCommandManager
    // lives
    return forwardToParent();
}

// ============================================================================
// AutomationManagerListener Implementation
// ============================================================================

void TrackContentPanel::syncAutomationLaneVisibility() {
    visibleAutomationLanes_.clear();

    auto& manager = AutomationManager::getInstance();
    if (!manager.isGlobalLaneVisibilityEnabled())
        return;  // Global override: treat all lanes as hidden

    for (auto trackId : visibleTrackIds_) {
        auto laneIds = manager.getLanesForTrack(trackId);
        for (auto laneId : laneIds) {
            const auto* lane = manager.getLane(laneId);
            if (lane && lane->visible) {
                visibleAutomationLanes_[trackId].push_back(laneId);
            }
        }
    }
}

void TrackContentPanel::automationLanesChanged() {
    syncAutomationLaneVisibility();
    rebuildAutomationLaneComponents();
    updateClipComponentPositions();
    resized();
    repaintVisible();
}

void TrackContentPanel::automationLanePropertyChanged(AutomationLaneId /*laneId*/) {
    // Check if visibility changed by comparing with current state
    auto oldVisibleLanes = visibleAutomationLanes_;
    syncAutomationLaneVisibility();

    bool visibilityChanged = (oldVisibleLanes != visibleAutomationLanes_);

    if (visibilityChanged) {
        // Visibility changed - need to rebuild components
        rebuildAutomationLaneComponents();
    } else {
        // Just a property change (like height) - update positions only
        updateAutomationLanePositions();
    }

    updateClipComponentPositions();
    resized();
    repaintVisible();
}

// ============================================================================
// Automation Lane Management
// ============================================================================

void TrackContentPanel::showAutomationLane(TrackId trackId, AutomationLaneId laneId) {
    juce::ignoreUnused(trackId);
    // Set visibility through AutomationManager - listener will sync and rebuild
    AutomationManager::getInstance().setLaneVisible(laneId, true);
}

void TrackContentPanel::hideAutomationLane(TrackId trackId, AutomationLaneId laneId) {
    juce::ignoreUnused(trackId);
    // Set visibility through AutomationManager - listener will sync and rebuild
    AutomationManager::getInstance().setLaneVisible(laneId, false);
}

void TrackContentPanel::toggleAutomationLane(TrackId trackId, AutomationLaneId laneId) {
    if (isAutomationLaneVisible(trackId, laneId)) {
        hideAutomationLane(trackId, laneId);
    } else {
        showAutomationLane(trackId, laneId);
    }
}

bool TrackContentPanel::isAutomationLaneVisible(TrackId trackId, AutomationLaneId laneId) const {
    auto it = visibleAutomationLanes_.find(trackId);
    if (it != visibleAutomationLanes_.end()) {
        const auto& lanes = it->second;
        return std::ranges::contains(lanes, laneId);
    }
    return false;
}

bool TrackContentPanel::getAutomationLaneBounds(AutomationLaneId laneId,
                                                juce::Rectangle<int>& bounds) const {
    for (const auto& entry : automationLaneComponents_) {
        if (entry.laneId == laneId && entry.component) {
            bounds = entry.component->getBounds();
            return true;
        }
    }
    return false;
}

bool TrackContentPanel::getAutomationLaneStripAtY(int y, int& trackIndex,
                                                  AutomationLaneId& laneId) const {
    for (const auto& entry : automationLaneComponents_) {
        if (!entry.component)
            continue;

        const auto bounds = entry.component->getBounds();
        if (y < bounds.getY() || y >= bounds.getY() + AutomationLaneComponent::HEADER_HEIGHT)
            continue;

        auto trackIt = std::ranges::find(visibleTrackIds_, entry.trackId);
        if (trackIt == visibleTrackIds_.end())
            return false;

        trackIndex = static_cast<int>(std::distance(visibleTrackIds_.begin(), trackIt));
        laneId = entry.laneId;
        return true;
    }
    return false;
}

int TrackContentPanel::getTrackTotalHeight(int trackIndex) const {
    if (trackIndex < 0 || trackIndex >= static_cast<int>(trackLanes.size())) {
        return 0;
    }

    int totalHeight = getTrackRowHeight(trackIndex);

    // Add visible automation lanes
    if (trackIndex < static_cast<int>(visibleTrackIds_.size())) {
        TrackId trackId = visibleTrackIds_[trackIndex];
        totalHeight += getVisibleAutomationLanesHeight(trackId);
    }

    return totalHeight;
}

int TrackContentPanel::getVisibleAutomationLanesHeight(TrackId trackId) const {
    int totalHeight = 0;

    auto it = visibleAutomationLanes_.find(trackId);
    if (it != visibleAutomationLanes_.end()) {
        auto& manager = AutomationManager::getInstance();
        for (auto laneId : it->second) {
            const auto* lane = manager.getLane(laneId);
            if (lane && lane->visible) {
                int laneHeight = lane->expanded ? (AutomationLaneComponent::HEADER_HEIGHT +
                                                   static_cast<int>(lane->height * verticalZoom) +
                                                   AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
                                                : AutomationLaneComponent::HEADER_HEIGHT;
                totalHeight += laneHeight;
            }
        }
    }

    return totalHeight;
}

void TrackContentPanel::rebuildAutomationLaneComponents() {
    // Remove old lane components
    for (auto& entry : automationLaneComponents_)
        if (entry.component)
            removeChildComponent(entry.component.get());
    automationLaneComponents_.clear();

    auto& manager = AutomationManager::getInstance();

    // Edit-scoped (global) lanes such as Tempo render in the master automation
    // band, not here.

    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        TrackId trackId = visibleTrackIds_[i];

        auto it = visibleAutomationLanes_.find(trackId);
        if (it == visibleAutomationLanes_.end())
            continue;

        for (auto laneId : it->second) {
            const auto* lane = manager.getLane(laneId);
            if (!lane || !lane->visible)
                continue;

            AutomationLaneEntry entry;
            entry.trackId = trackId;
            entry.laneId = laneId;
            entry.component = std::make_unique<AutomationLaneComponent>(laneId);
            entry.component->setPixelsPerBeat(currentZoom);
            entry.component->setScrollX(scrollX_);
            entry.component->setTempoBPM(tempoBPM);
            entry.component->snapBeatToGrid = snapBeatsToGrid;
            entry.component->getGridSpacingBeats = getGridSpacingBeats;

            entry.component->onHeightChanged = [this](AutomationLaneId, int) {
                updateAutomationLanePositions();
                updateClipComponentPositions();
                resized();
                repaintVisible();
            };
            entry.component->onTimeSelectionChanged = [this, trackId, laneId](AutomationLaneId,
                                                                              double startBeat,
                                                                              double endBeat) {
                if (!onAutomationTimeSelectionBeatsChanged || tempoBPM <= 0.0)
                    return;

                auto trackIt = std::ranges::find(visibleTrackIds_, trackId);
                if (trackIt == visibleTrackIds_.end())
                    return;

                const int trackIndex =
                    static_cast<int>(std::distance(visibleTrackIds_.begin(), trackIt));
                std::set<int> trackIndices{trackIndex};
                std::set<AutomationLaneId> laneIds{laneId};
                onAutomationTimeSelectionBeatsChanged(startBeat, endBeat, trackIndices, laneIds);
            };

            addAndMakeVisible(*entry.component);
            automationLaneComponents_.push_back(std::move(entry));
        }
    }
    updateAutomationLanePositions();
}

void TrackContentPanel::updateAutomationLanePositions() {
    auto& manager = AutomationManager::getInstance();

    // Position each lane component directly under its track row.
    // Lanes stack inline; the outer content panel viewport handles scrolling.
    for (size_t i = 0; i < visibleTrackIds_.size(); ++i) {
        TrackId trackId = visibleTrackIds_[i];
        int trackIndex = static_cast<int>(i);
        int y = getTrackYPosition(trackIndex) + getTrackRowHeight(trackIndex);

        auto laneIt = visibleAutomationLanes_.find(trackId);
        if (laneIt == visibleAutomationLanes_.end())
            continue;

        for (auto laneId : laneIt->second) {
            const auto* lane = manager.getLane(laneId);
            if (!lane || !lane->visible)
                continue;

            int height = lane->expanded ? (AutomationLaneComponent::HEADER_HEIGHT +
                                           static_cast<int>(lane->height * verticalZoom) +
                                           AutomationLaneComponent::RESIZE_HANDLE_HEIGHT)
                                        : AutomationLaneComponent::HEADER_HEIGHT;

            for (auto& entry : automationLaneComponents_) {
                if (entry.trackId == trackId && entry.laneId == laneId) {
                    entry.component->setBounds(0, y, getWidth(), height);
                    entry.component->setPixelsPerBeat(currentZoom);
                    entry.component->setScrollX(scrollX_);
                    entry.component->setTempoBPM(tempoBPM);
                    break;
                }
            }

            y += height;
        }
    }
}

// =============================================================================
// File Drag-and-Drop Implementation
// =============================================================================

bool TrackContentPanel::isInterestedInFileDrag(const juce::StringArray& files) {
    const auto isImportable = [](const auto& file) {
        return isAudioFile(file) || isMidiFile(file) || chainDropPreset(juce::File(file));
    };
    return std::ranges::any_of(files, isImportable);
}

void TrackContentPanel::fileDragEnter(const juce::StringArray& files, int x, int y) {
    beginFilesDropFeedback(files, x, y);
}

void TrackContentPanel::fileDragMove(const juce::StringArray& /*files*/, int x, int y) {
    updateFilesDropFeedback(x, y);
}

void TrackContentPanel::fileDragExit(const juce::StringArray& /*files*/) {
    endFilesDropFeedback();
}

void TrackContentPanel::filesDropped(const juce::StringArray& files, int x, int y) {
    endFilesDropFeedback();
    importFilesAtPosition(files, x, y);
}

double TrackContentPanel::snappedDropBeat(int x) const {
    const double beat = juce::jmax(0.0, pixelToBeats(x));
    return snapBeatsToGrid ? snapBeatsToGrid(beat) : beat;
}

void TrackContentPanel::beginFilesDropFeedback(const juce::StringArray& files, int x, int y) {
    dropInsertBeat_ = snappedDropBeat(x);
    dropTargetTrackIndex_ = getTrackIndexAtY(y);

    fileDropGhosts_ = clipFileDropGhosts(files, tempoBPM);

    showDropIndicator_ = true;

    // Fire ghost-header callback: one phantom header per imported clip when the
    // drop would spawn new tracks (i.e. empty area).
    if (onGhostHeadersChanged) {
        juce::StringArray labels;
        if (dropTargetTrackIndex_ < 0) {
            for (const auto& ghost : fileDropGhosts_)
                labels.add(ghost.name);
        }
        onGhostHeadersChanged(labels);
    }

    repaintVisible();
}

void TrackContentPanel::updateFilesDropFeedback(int x, int y) {
    dropInsertBeat_ = snappedDropBeat(x);
    const int prevTarget = dropTargetTrackIndex_;
    dropTargetTrackIndex_ = getTrackIndexAtY(y);

    if (onGhostHeadersChanged && (prevTarget < 0) != (dropTargetTrackIndex_ < 0)) {
        juce::StringArray labels;
        if (dropTargetTrackIndex_ < 0) {
            for (const auto& ghost : fileDropGhosts_)
                labels.add(ghost.name);
        }
        onGhostHeadersChanged(labels);
    }

    repaintVisible();
}

void TrackContentPanel::endFilesDropFeedback() {
    showDropIndicator_ = false;
    fileDropGhosts_.clear();
    if (onGhostHeadersChanged)
        onGhostHeadersChanged({});
    repaintVisible();
}

juce::StringArray TrackContentPanel::extractFilePathsFromDescription(const juce::var& description) {
    return magda::dnd::filesDragPaths(description);
}

void TrackContentPanel::importFilesAtPosition(const juce::StringArray& files, int x, int y) {
    if (const auto presets = chainDropPresets(files); !presets.empty())
        addTracksFromPresets(presets);

    const double dropBeat = snappedDropBeat(x);
    const int trackIndex = getTrackIndexAtY(y);
    const bool onTrack = trackIndex >= 0 && trackIndex < static_cast<int>(visibleTrackIds_.size());
    importClipFiles(files,
                    onTrack ? visibleTrackIds_[static_cast<size_t>(trackIndex)] : INVALID_TRACK_ID,
                    dropBeat);
}

// =============================================================================
// Internal Drag-and-Drop Implementation (DragAndDropTarget)
//
// Two payload types are accepted via details.description (a DynamicObject):
//   type="plugin": dropped from the plugin browser → create track with device
//   type="files", paths=[...]: dropped from the in-app media browser →
//       same import flow as the OS file-drop path. This route exists because
//       JUCE's external file DnD does not work on Linux/Wayland.
// =============================================================================

namespace {
juce::String dragType(const juce::DragAndDropTarget::SourceDetails& details) {
    if (auto* obj = details.description.getDynamicObject())
        return obj->getProperty("type").toString();
    return {};
}
}  // namespace

bool TrackContentPanel::isInterestedInDragSource(const SourceDetails& details) {
    const auto type = dragType(details);
    if (type == "plugin")
        return true;
    if (type == "files")
        return isInterestedInFileDrag(extractFilePathsFromDescription(details.description));
    return false;
}

void TrackContentPanel::itemDragEnter(const SourceDetails& details) {
    if (dragType(details) == "files") {
        beginFilesDropFeedback(extractFilePathsFromDescription(details.description),
                               details.localPosition.x, details.localPosition.y);
        return;
    }

    showPluginDropOverlay_ = true;
    pluginDropTrackIndex_ = getTrackIndexAtY(details.localPosition.y);
    repaintVisible();
}

void TrackContentPanel::itemDragMove(const SourceDetails& details) {
    if (dragType(details) == "files") {
        updateFilesDropFeedback(details.localPosition.x, details.localPosition.y);
        return;
    }

    int prev = pluginDropTrackIndex_;
    pluginDropTrackIndex_ = getTrackIndexAtY(details.localPosition.y);
    if (pluginDropTrackIndex_ != prev)
        repaintVisible();
}

void TrackContentPanel::itemDragExit(const SourceDetails& details) {
    if (dragType(details) == "files") {
        endFilesDropFeedback();
        return;
    }

    showPluginDropOverlay_ = false;
    pluginDropTrackIndex_ = -1;
    repaintVisible();
}

void TrackContentPanel::itemDropped(const SourceDetails& details) {
    if (dragType(details) == "files") {
        endFilesDropFeedback();
        importFilesAtPosition(extractFilePathsFromDescription(details.description),
                              details.localPosition.x, details.localPosition.y);
        return;
    }

    showPluginDropOverlay_ = false;
    pluginDropTrackIndex_ = -1;
    repaintVisible();

    if (auto* obj = details.description.getDynamicObject()) {
        auto device = TrackManager::deviceInfoFromPluginObject(*obj);
        TrackType trackType = TrackType::Media;
        juce::String pluginName = obj->getProperty("name").toString();
        auto cmd = std::make_unique<CreateTrackWithDeviceCommand>(pluginName, trackType, device);
        UndoManager::getInstance().executeCommand(std::move(cmd));
    }
}

}  // namespace magda
