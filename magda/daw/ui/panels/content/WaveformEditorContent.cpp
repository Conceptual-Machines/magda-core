// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "WaveformEditorContent.hpp"

#include <cmath>
#include <limits>
#include <utility>

#include "../../state/TimelineController.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/CursorManager.hpp"
#include "../../themes/FontManager.hpp"
#include "BinaryData.h"
#include "audio/AraTracks.hpp"
#include "audio/AudioThumbnailManager.hpp"
#include "audio/CompService.hpp"
#include "audio/WarpMarkerManager.hpp"
#include "core/ClipCommands.hpp"
#include "core/ClipDisplayInfo.hpp"
#include "core/ClipOperations.hpp"
#include "core/ClipPropertyCommands.hpp"
#include "core/Config.hpp"
#include "core/GestureRouter.hpp"
#include "core/TempoUtils.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "core/WarpMarkerCommands.hpp"
#include "ui/components/timeline/PlayheadStyle.hpp"

namespace magda::daw::ui {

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
// Seconds between two timeline beats through the same facade.
double facadeSecondsBetween(double fromBeat, double toBeat, double bpm) {
    if (auto* tc = magda::TimelineController::getCurrent(); tc && tc->tempoMap())
        return tc->tempoMap()->beatToTime(toBeat) - tc->tempoMap()->beatToTime(fromBeat);
    return bpm > 0.0 ? (toBeat - fromBeat) * 60.0 / bpm : 0.0;
}
// The clip's start and length on the editor's axis: beats for a musical clip.
double axisClipStart(const magda::ClipInfo& c, double bpm) {
    if (magda::ClipDisplayInfo::isMusical(magda::audioEventRef(c)))
        return c.placement.startBeat;
    return facadeTimelineStart(c, bpm);
}
double axisClipLength(const magda::ClipInfo& c, double bpm) {
    if (magda::ClipDisplayInfo::isMusical(magda::audioEventRef(c)))
        return c.placement.lengthBeats;
    return facadeTimelineLength(c, bpm);
}
}  // namespace

// ============================================================================
// ScrollNotifyingViewport - Custom viewport that notifies on scroll
// ============================================================================

class WaveformEditorContent::ScrollNotifyingViewport : public juce::Viewport {
  public:
    std::function<void(int, int)> onScrolled;
    juce::Component* timeRulerToRepaint = nullptr;

    void visibleAreaChanged(const juce::Rectangle<int>& newVisibleArea) override {
        juce::Viewport::visibleAreaChanged(newVisibleArea);
        if (onScrolled) {
            onScrolled(getViewPositionX(), getViewPositionY());
        }
        if (timeRulerToRepaint) {
            timeRulerToRepaint->repaint();
        }
    }

    void scrollBarMoved(juce::ScrollBar* scrollBar, double newRangeStart) override {
        juce::Viewport::scrollBarMoved(scrollBar, newRangeStart);
        if (timeRulerToRepaint) {
            timeRulerToRepaint->repaint();
        }
    }
};

// ============================================================================
// PlayheadOverlay - Renders playhead over the waveform viewport
// ============================================================================

class WaveformEditorContent::PlayheadOverlay : public juce::Component {
  public:
    explicit PlayheadOverlay(WaveformEditorContent& owner) : owner_(owner) {
        setInterceptsMouseClicks(false, false);
    }

    void paint(juce::Graphics& g) override {
        const auto x = owner_.playbackX();
        notePlayheadDrawn(g, x, drawnX_);
        if (x && *x >= 0 && *x < getWidth())
            paintPlayheadLine(g, static_cast<float>(*x), 0.0f, static_cast<float>(getHeight()));
    }

    /// Redraws only the line's strips: where it was drawn and where it is now (#3748).
    void followPlayhead() {
        repaintPlayheadMove(*this, drawnX_, owner_.playbackX());
    }

  private:
    WaveformEditorContent& owner_;
    std::optional<int> drawnX_;
};

int WaveformEditorContent::displayPositionToX(double displayPosition) const {
    return static_cast<int>(displayPosition * horizontalZoom_) + GRID_LEFT_PADDING -
           virtualScrollX_;
}

WaveformEditorContent::PlayheadPositions WaveformEditorContent::playheadDisplayPositions() const {
    PlayheadPositions positions;
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    if (clip == nullptr)
        return positions;

    const auto& di = cachedDisplayInfo_;
    const double projectBpm = timeRuler_ ? timeRuler_->getTempo() : magda::DEFAULT_BPM;
    const double clipStart = clip->placement.startBeat;
    const double clipEnd = clip->placement.endBeat();

    // Axis units the arrangement has played since the clip's start; cursors show only while the
    // arrangement playhead is inside this clip.
    auto axisSinceClipStart = [&](double timelineBeat) {
        if (di.musical)
            return timelineBeat - clipStart;
        return facadeSecondsBetween(clipStart, timelineBeat, projectBpm);
    };

    if (cachedEditPositionBeats_ >= clipStart && cachedEditPositionBeats_ <= clipEnd)
        positions.edit = di.offsetPositionSeconds + axisSinceClipStart(cachedEditPositionBeats_);

    if (!cachedIsPlaying_)
        return positions;

    // Session mode: each clip owns its playhead via ClipInfo::sessionPlayheadBeats
    if (clip->sessionPlayheadBeats >= 0.0) {
        positions.playback =
            di.sessionPlayheadToDisplayPosition(clip->sessionPlayheadBeats, projectBpm);
        return positions;
    }

    const double playPos = cachedPlaybackPositionBeats_;
    if (playPos < clipStart || playPos > clipEnd)
        return positions;

    positions.playback = di.displayPositionAfter(axisSinceClipStart(playPos));
    return positions;
}

std::optional<int> WaveformEditorContent::playbackX() const {
    const auto playback = playheadDisplayPositions().playback;
    return playback ? std::optional<int>(displayPositionToX(*playback)) : std::nullopt;
}

void WaveformEditorContent::updateRulerPlayhead() {
    const auto positions = playheadDisplayPositions();
    if (timeRuler_) {
        timeRuler_->setPlayheadPosition(positions.playback.value_or(-1.0));
        timeRuler_->setPlayheadHandlePosition(positions.edit.value_or(-1.0));
    }
}

void WaveformEditorContent::refreshPlayhead() {
    updateRulerPlayhead();
    if (playheadOverlay_)
        playheadOverlay_->repaint();
}

void WaveformEditorContent::movePlayhead() {
    updateRulerPlayhead();
    if (playheadOverlay_)
        playheadOverlay_->followPlayhead();
}

// ============================================================================
// Constructor / Destructor
// ============================================================================

WaveformEditorContent::WaveformEditorContent() {
    setName("WaveformEditor");

    // Register as ClipManager listener
    magda::ClipManager::getInstance().addListener(this);

    // Register as UndoManager listener (for warp marker refresh on undo/redo)
    magda::UndoManager::getInstance().addListener(this);

    // Refresh transients on a callback when the detector recomputes them.
    magda::AudioThumbnailManager::getInstance().addTransientCacheListener(this);

    // Create time ruler
    timeRuler_ = std::make_unique<magda::TimeRuler>();
    timeRuler_->setDisplayMode(magda::TimeRuler::DisplayMode::BarsBeats);
    timeRuler_->setGestureContext(magda::GestureContext::Waveform);
    timeRuler_->setRelativeMode(relativeTimeMode_);
    timeRuler_->setLeftPadding(GRID_LEFT_PADDING);
    timeRuler_->setCompact(true);

    // The ruler zooms in pixels per beat, the editor in pixels per axis unit.
    timeRuler_->onZoomChanged = [this](double newRulerZoom, double /*anchorTime*/,
                                       int anchorScreenX) {
        double newZoom = newRulerZoom * timeRuler_->toBeats(1.0);
        newZoom = juce::jlimit(MIN_ZOOM, MAX_ZOOM, newZoom);
        if (newZoom != horizontalZoom_) {
            int anchorX = anchorScreenX - viewport_->getX();
            performAnchorPointZoom(newZoom / horizontalZoom_, anchorX);
        }
    };

    // Wire up ruler scroll callback
    timeRuler_->onScrollRequested = [this](int deltaX) {
        setVirtualScrollX(virtualScrollX_ + deltaX);
    };

    // Double-click on loop strip → zoom to loop region
    timeRuler_->onZoomToLoopRequested = [this](double startTime, double endTime) {
        zoomToTimeRange(startTime, endTime);
    };

    // A click on the ruler's ticks moves the arrangement playhead to the audio clicked (#3018).
    timeRuler_->onPlayheadPositionClicked = [this](double time, bool /*bypassSnap*/) {
        auto* controller = magda::TimelineController::getCurrent();
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (controller == nullptr || clip == nullptr || clip->view != magda::ClipView::Arrangement)
            return;

        const auto& state = controller->getState();
        const double bpm = isValidBpm(state.tempo.bpm) ? state.tempo.bpm : DEFAULT_BPM;
        // A reversed clip is already drawn in playing order, so read the ruler unmirrored.
        const auto& di = cachedDisplayInfo_;
        const double sourceSeconds = di.sourceFileStart + di.timelineToSource(time);
        const auto beat = magda::ClipOperations::timelineBeatForSourceSeconds(
            *clip, sourceSeconds, state.playhead.getCurrentPositionBeats(), bpm,
            controller->tempoMap());
        if (beat)
            controller->dispatch(magda::SetPlayheadPositionBeatsEvent{juce::jmax(0.0, *beat)});
    };

    auto commitLoopFromDisplay = [this](double displayStart, double displayEnd) {
        if (editingClipId_ == magda::INVALID_CLIP_ID)
            return;
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (!clip || !clip->loopEnabled)
            return;

        // Beat mode keeps the drawn length in beats; free playback edits a source region.
        const auto& event = magda::audioEventRef(*clip);
        const auto edit = cachedDisplayInfo_.loopEdit(displayStart, displayEnd,
                                                      event.autoTempo && event.hasInterpretedBpm());
        auto& undo = magda::UndoManager::getInstance();
        using Kind = magda::ClipDisplayInfo::LoopEdit::Kind;
        if (edit.kind == Kind::Move) {
            undo.executeCommand(std::make_unique<magda::MoveClipLoopRegionCommand>(
                editingClipId_, edit.startSeconds));
        } else if (edit.kind == Kind::Musical) {
            undo.executeCommand(std::make_unique<magda::SetMusicalClipLoopRangeCommand>(
                editingClipId_, edit.startSeconds, edit.lengthBeats));
        } else {
            undo.executeCommand(std::make_unique<magda::SetClipLoopRangeCommand>(
                editingClipId_, edit.startSeconds, edit.lengthSeconds));
        }
    };

    // Push every drag tick through to ClipManager so the looped audio reflects the new region
    // immediately.
    timeRuler_->onLoopRegionChanged = commitLoopFromDisplay;

    // A clip edge flag dragged moves that edge as it goes, as in the MIDI editors. A looped
    // clip's flags are its start (the loop phase) and its loop end.
    timeRuler_->onClipEdgeDragged = [this, commitLoopFromDisplay](bool startEdge, double position,
                                                                  bool /*finished*/) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (clip == nullptr)
            return;
        const auto& info = cachedDisplayInfo_;
        if (info.isLooped()) {
            if (!startEdge) {
                commitLoopFromDisplay(info.loopStartPositionSeconds, position);
                return;
            }
            const double loopSource = info.loopRegionLengthSource;
            const double phase = info.loopPhaseAt(position);
            const double wrapped = std::fmod(std::fmod(phase, loopSource) + loopSource, loopSource);
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::SetClipLoopPhaseCommand>(editingClipId_, wrapped));
            return;
        }
        // The edge goes to the beat that plays the audio under the flag; the other edge stays
        // put, and the file's end bounds the clip's end.
        const double bpm = projectBpm();
        const double axis = startEdge ? position : std::min(position, info.fileEndOnAxis());
        // A warped ruler shows warp time; edges are not mirrored by reverse.
        const double source = magda::audioEventRef(*clip).unwarpedSourceSeconds(
            info.sourceFileStart + info.timelineToSource(axis));
        const auto* controller = magda::TimelineController::getCurrent();
        const auto beat = magda::ClipOperations::timelineBeatForSourceSeconds(
            *clip, source, clip->placement.startBeat, bpm,
            controller != nullptr ? controller->tempoMap() : nullptr);
        if (!beat)
            return;
        // An arrangement start before beat 0 would move the end instead; a session clip's
        // placement is not a timeline position.
        const double startBeat =
            clip->view == magda::ClipView::Arrangement ? std::max(0.0, *beat) : *beat;
        const double lengthBeats =
            startEdge ? clip->placement.endBeat() - startBeat : *beat - clip->placement.startBeat;
        if (lengthBeats <= 0.0 || std::abs(lengthBeats - clip->placement.lengthBeats) <= 1e-9)
            return;
        magda::UndoManager::getInstance().executeCommand(std::make_unique<magda::ResizeClipCommand>(
            editingClipId_, magda::BeatDuration{lengthBeats}, startEdge, bpm));
    };

    addAndMakeVisible(timeRuler_.get());

    propertiesToggle_ = std::make_unique<magda::SvgButton>(
        "PropertiesToggle", BinaryData::right_close_svg, BinaryData::right_close_svgSize);
    propertiesToggle_->setTooltip("Toggle properties panel");
    magda::EditorRail::styleButton(*propertiesToggle_);
    // Collapse / expand glyphs share one grey everywhere.
    propertiesToggle_->setOriginalColor(juce::Colour(0xFFB3B3B3));
    propertiesToggle_->setNormalColor(magda::ActiveTheme::DEVICE_ICON);
    propertiesToggle_->setHoverColor(magda::ActiveTheme::DEVICE_ICON_HOVER);
    propertiesToggle_->setVisible(true);
    propertiesToggle_->onClick = [this]() {
        if (onTogglePropertiesPanel)
            onTogglePropertiesPanel();
    };
    // Waveform or spectrogram, one choice for every clip (#3065).
    spectrogramToggle_ = std::make_unique<magda::SvgButton>(
        "SpectrogramToggle", BinaryData::spectrogram_svg, BinaryData::spectrogram_svgSize);
    spectrogramToggle_->setTooltip("Show the spectrogram instead of the waveform");
    magda::EditorRail::styleButton(*spectrogramToggle_);
    spectrogramToggle_->setActive(magda::Config::getInstance().getAudioEditorSpectrogram());
    spectrogramToggle_->onClick = [this]() {
        auto& config = magda::Config::getInstance();
        const bool shown = !config.getAudioEditorSpectrogram();
        config.setAudioEditorSpectrogram(shown);
        config.save();
        spectrogramToggle_->setActive(shown);
        gridComponent_->setSpectrogramShown(shown);
    };
    spectrogramToggle_->setVisible(true);

    transientsToggle_ = std::make_unique<magda::SvgButton>(
        "TransientsToggle", BinaryData::transients_svg, BinaryData::transients_svgSize);
    transientsToggle_->setTooltip("Show transient markers");
    magda::EditorRail::styleButton(*transientsToggle_);
    transientsToggle_->setActive(magda::Config::getInstance().getAudioEditorTransients());
    transientsToggle_->onClick = [this]() {
        auto& config = magda::Config::getInstance();
        const bool shown = !config.getAudioEditorTransients();
        config.setAudioEditorTransients(shown);
        config.save();
        transientsToggle_->setActive(shown);
        gridComponent_->setTransientsShown(shown);
    };
    transientsToggle_->setVisible(true);

    rail_.setButtons({{spectrogramToggle_.get(), transientsToggle_.get()}},
                     {propertiesToggle_.get()});
    addAndMakeVisible(rail_);

    // Create waveform grid component
    gridComponent_ = std::make_unique<WaveformGridComponent>();
    gridComponent_->setSpectrogramShown(magda::Config::getInstance().getAudioEditorSpectrogram());
    gridComponent_->setTransientsShown(magda::Config::getInstance().getAudioEditorTransients());
    gridComponent_->setRelativeMode(relativeTimeMode_);
    gridComponent_->setHorizontalZoom(horizontalZoom_);
    gridComponent_->setTimeRuler(timeRuler_.get());

    applyClipGridSettings();

    // Create viewport and add grid
    viewport_ = std::make_unique<ScrollNotifyingViewport>();
    viewport_->setViewedComponent(gridComponent_.get(), false);
    viewport_->setScrollBarsShown(true, false);  // vertical only; horizontal is virtual
    viewport_->timeRulerToRepaint = timeRuler_.get();
    addAndMakeVisible(viewport_.get());

    // Viewport scroll callback — vertical only (horizontal is virtual)
    viewport_->onScrolled = [this](int /*x*/, int /*y*/) {
        // Vertical scroll may still fire; repaint overlays
        if (playheadOverlay_)
            playheadOverlay_->repaint();
    };

    // Create playhead overlay on top of viewport
    playheadOverlay_ = std::make_unique<PlayheadOverlay>(*this);
    addAndMakeVisible(playheadOverlay_.get());

    // Horizontal scroll/zoom bar at the bottom — drives the virtual scroll
    // and the editor's horizontal zoom (drag thumb = scroll, drag edges =
    // zoom). Matches the arranger's ZoomScrollBar pattern.
    horizontalScrollBar_ =
        std::make_unique<magda::ZoomScrollBar>(magda::ZoomScrollBar::Orientation::Horizontal);
    horizontalScrollBar_->onRangeChanged = [this](double start, double end) {
        if (!viewport_ || !gridComponent_)
            return;
        const double rangeWidth = end - start;
        if (rangeWidth <= 0.0)
            return;
        const juce::int64 contentW = gridComponent_->getVirtualContentWidth();
        const int viewW = viewport_->getWidth();
        if (contentW <= 0 || viewW <= 0)
            return;

        // Re-derive zoom from the new visible fraction. visibleFrac in pixel
        // terms equals viewW / contentW today; setting it to rangeWidth means
        // scaling horizontalZoom_ by (current visibleFrac / rangeWidth).
        const double currentVisibleFrac =
            static_cast<double>(viewW) / static_cast<double>(contentW);
        const double newZoom =
            juce::jlimit(MIN_ZOOM, MAX_ZOOM, horizontalZoom_ * (currentVisibleFrac / rangeWidth));

        isUpdatingFromScrollBar_ = true;
        if (newZoom != horizontalZoom_) {
            horizontalZoom_ = newZoom;
            gridComponent_->setHorizontalZoom(horizontalZoom_);
            syncRulerZoom();
            updateGridSize();
        }
        const juce::int64 newContentW = gridComponent_->getVirtualContentWidth();
        setVirtualScrollX(static_cast<int>(start * static_cast<double>(newContentW)));
        isUpdatingFromScrollBar_ = false;
    };
    addAndMakeVisible(horizontalScrollBar_.get());

    // Register as TimelineStateListener
    auto* controller = magda::TimelineController::getCurrent();
    if (controller) {
        controller->addListener(this);
        const auto& state = controller->getState();
        cachedEditPositionBeats_ = state.playhead.editPositionBeats;
        cachedPlaybackPositionBeats_ = state.playhead.playbackPositionBeats;
        // Session playhead is now per-clip (ClipInfo::sessionPlayheadBeats)
        cachedIsPlaying_ = state.playhead.isPlaying;
    }

    // Callback when waveform is edited
    gridComponent_->onWaveformChanged = []() {
        // Could add logic here if needed
    };

    gridComponent_->onLabelsEdited = [this](std::vector<magda::LabelRegion> labels,
                                            const juce::String& description) {
        if (editingClipId_ != magda::INVALID_CLIP_ID)
            UndoManager::getInstance().executeCommand(std::make_unique<SetClipLabelRegionsCommand>(
                editingClipId_, std::move(labels), description));
    };

    // Warp marker callbacks — route through UndoManager for undo support
    gridComponent_->onWarpMarkerAdd = [this](double sourceTime, double warpTime) {
        if (editingClipId_ != magda::INVALID_CLIP_ID) {
            UndoManager::getInstance().executeCommand(
                std::make_unique<AddWarpMarkerCommand>(editingClipId_, sourceTime, warpTime));
            refreshWarpMarkers();
        }
    };

    gridComponent_->onWarpMarkerMove = [this](int index, double newWarpTime) {
        if (editingClipId_ != magda::INVALID_CLIP_ID) {
            UndoManager::getInstance().executeCommand(
                std::make_unique<MoveWarpMarkerCommand>(editingClipId_, index, newWarpTime));
            refreshWarpMarkers();
        }
    };

    gridComponent_->onWarpMarkerRemove = [this](int index) {
        if (editingClipId_ != magda::INVALID_CLIP_ID) {
            UndoManager::getInstance().executeCommand(
                std::make_unique<RemoveWarpMarkerCommand>(editingClipId_, index));
            refreshWarpMarkers();
        }
    };

    // Warp marker reposition callback (Alt+drag: remove + add at new position)
    gridComponent_->onWarpMarkerReposition = [this](int index, double newSourceTime,
                                                    double newWarpTime) {
        if (editingClipId_ != magda::INVALID_CLIP_ID) {
            const auto markers = magda::getClipWarpMarkers(editingClipId_);
            // Keep the dragged marker's index stable and never remove it
            // before an invalid replacement (including a boundary) is rejected.
            if (index <= 0 || index + 1 >= static_cast<int>(markers.size()) ||
                !std::isfinite(newSourceTime) || !std::isfinite(newWarpTime) ||
                newSourceTime <= markers[static_cast<size_t>(index - 1)].sourceTime ||
                newSourceTime >= markers[static_cast<size_t>(index + 1)].sourceTime)
                return;
            CompoundOperationScope scope("Reposition Warp Marker");
            UndoManager::getInstance().executeCommand(
                std::make_unique<RemoveWarpMarkerCommand>(editingClipId_, index));
            UndoManager::getInstance().executeCommand(
                std::make_unique<AddWarpMarkerCommand>(editingClipId_, newSourceTime, newWarpTime));
            refreshWarpMarkers();
        }
    };

    // Slice callbacks
    gridComponent_->onSliceAtWarpMarkers = [this]() { sliceAtWarpMarkers(); };
    gridComponent_->onSliceAtGrid = [this]() { sliceAtGrid(); };
    gridComponent_->onSliceWarpMarkersToDrumGrid = [this]() { sliceWarpMarkersToDrumGrid(); };
    gridComponent_->onSliceAtGridToDrumGrid = [this]() { sliceAtGridToDrumGrid(); };
    gridComponent_->onSetBeatOne = [this](double displaySeconds, bool atStartEdge) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (clip == nullptr || !clip->isAudio())
            return;
        // The axis is warp time when warped; beat 1 is kept on the source.
        const auto sourceSeconds = atStartEdge
                                       ? cachedDisplayInfo_.startEdgeSource
                                       : magda::audioEventRef(*clip).unwarpedSourceSeconds(
                                             cachedDisplayInfo_.timelineToSource(displaySeconds));
        magda::UndoManager::getInstance().executeCommand(
            std::make_unique<magda::SetClipPropertyCommand>(
                editingClipId_, "Set 1 Here", [sourceSeconds](auto& clips, magda::ClipId id) {
                    clips.setAudioBeatOne(id, sourceSeconds);
                }));
    };

    // Loop-record takes: a lane click fronts that take as the clip's source and
    // re-syncs (ClipSynchronizer rebuilds the clip and re-attaches the takes).
    gridComponent_->onTakeSelected = [this](int takeIndex) {
        magda::ClipManager::getInstance().setAudioClipCurrentTake(editingClipId_, takeIndex);
    };

    // Comping: a swipe across a take lane assigns that range of the comp to the
    // swiped take. CompService edits the comp section list and re-renders.
    gridComponent_->onCompSectionSet = [this](double startSeconds, double endSeconds,
                                              int takeIndex) {
        magda::CompService::getInstance().setSection(editingClipId_, startSeconds, endSeconds,
                                                     takeIndex);
    };
    gridComponent_->onCompClear = [this]() {
        magda::CompService::getInstance().clearComp(editingClipId_);
    };
    gridComponent_->onTakeDelete = [this](int takeIndex) {
        magda::ClipManager::getInstance().deleteClipTake(editingClipId_, takeIndex);
    };

    // Zoom drag on waveform body, resolved through GestureRouter.
    gridComponent_->onZoomDrag = [this](int deltaX, int deltaY, int anchorX,
                                        const juce::ModifierKeys& mods) {
        // zero deltas signal drag start — capture starting zoom
        if (deltaX == 0 && deltaY == 0) {
            waveformZoomStartZoom_ = horizontalZoom_;
            return;
        }

        double startZoom = waveformZoomStartZoom_;
        if (startZoom <= 0.0)
            startZoom = horizontalZoom_;

        const auto axis = std::abs(deltaX) > std::abs(deltaY) ? magda::GestureAxis::Horizontal
                                                              : magda::GestureAxis::Vertical;
        const int dragDelta = axis == magda::GestureAxis::Horizontal ? deltaX : deltaY;
        const auto gesture = magda::GestureRouter::getInstance().resolveDrag(
            magda::GestureContext::Waveform, magda::GestureArea::Body, axis, mods,
            static_cast<float>(dragDelta), {anchorX, 0});
        if (gesture.type != magda::GestureActionType::ZoomHorizontal)
            return;

        double newZoom = startZoom * std::pow(2.0, gesture.magnitude);
        newZoom = juce::jlimit(MIN_ZOOM, MAX_ZOOM, newZoom);

        if (newZoom != horizontalZoom_) {
            // anchorX is already viewport-relative (converted in grid mouseDown)
            performAnchorPointZoom(newZoom / horizontalZoom_, anchorX);
        }
    };

    // Check if there's already a selected audio clip
    magda::ClipId selectedClip = magda::ClipManager::getInstance().getSelectedClip();
    if (selectedClip != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(selectedClip);
        if (clip && clip->isAudio()) {
            setClip(selectedClip);
        }
    }
}

WaveformEditorContent::~WaveformEditorContent() {
    stopTimer();

    auto* controller = magda::TimelineController::getCurrent();
    if (controller) {
        controller->removeListener(this);
    }

    magda::ClipManager::getInstance().removeListener(this);
    magda::UndoManager::getInstance().removeListener(this);
    magda::AudioThumbnailManager::getInstance().removeTransientCacheListener(this);

    // Clear look and feel before destruction
}

// ============================================================================
// Layout
// ============================================================================

void WaveformEditorContent::paint(juce::Graphics& g) {
    if (getWidth() <= 0 || getHeight() <= 0)
        return;
    g.fillAll(ActiveTheme::getColour(ActiveTheme::MIDI_LANE));
}

void WaveformEditorContent::paintOverChildren(juce::Graphics& g) {
    // Multi-clip selection placeholder (#1499): no single waveform to show,
    // list what is selected instead. Editing happens in the properties panel.
    if (!multiClipNames_.isEmpty()) {
        auto bounds = getLocalBounds();
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        g.setFont(FontManager::getInstance().getUIFont(14.0f));
        auto headline = juce::String(multiClipNames_.size()) + " clips selected";
        auto textArea = bounds.withSizeKeepingCentre(bounds.getWidth() - 40, 60);
        g.drawText(headline, textArea.removeFromTop(24), juce::Justification::centred);
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY).withAlpha(0.6f));
        g.setFont(FontManager::getInstance().getUIFont(12.0f));
        g.drawText(multiClipNames_.joinIntoString(", "), textArea, juce::Justification::centredTop,
                   true);
    }

    if (!transientsUpdating_)
        return;

    auto bounds = getLocalBounds();
    if (bounds.isEmpty())
        return;

    constexpr int overlayW = 172;
    constexpr int overlayH = 30;
    auto area = juce::Rectangle<int>(overlayW, overlayH)
                    .withRightX(bounds.getRight() - 12)
                    .withY(TIME_RULER_HEIGHT + 10)
                    .getIntersection(bounds);
    if (area.isEmpty())
        return;

    g.setColour(ActiveTheme::getColour(ActiveTheme::SURFACE).withAlpha(0.88f));
    g.fillRoundedRectangle(area.toFloat(), 6.0f);
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER).withAlpha(0.9f));
    g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 6.0f, 1.0f);

    auto spinnerArea = area.removeFromLeft(32).reduced(8).toFloat();
    const auto centre = spinnerArea.getCentre();
    const float radius = juce::jmin(spinnerArea.getWidth(), spinnerArea.getHeight()) * 0.45f;
    for (int i = 0; i < 12; ++i) {
        const float t = static_cast<float>(i) / 12.0f;
        const float angle = transientSpinnerPhase_ + t * juce::MathConstants<float>::twoPi;
        const float alpha = 0.18f + 0.72f * t;
        const auto p = centre + juce::Point<float>(std::cos(angle), std::sin(angle)) * radius;
        g.setColour(ActiveTheme::getAccentColour().withAlpha(alpha));
        g.fillEllipse(p.x - 1.6f, p.y - 1.6f, 3.2f, 3.2f);
    }

    g.setColour(ActiveTheme::getTextColour());
    g.setFont(FontManager::getInstance().getUIFont(12.0f));
    g.drawText("Updating transients", area.reduced(0, 1), juce::Justification::centredLeft, false);
}

void WaveformEditorContent::resized() {
    auto bounds = getLocalBounds();

    // Guard against too-small bounds (panel being resized very small)
    int minHeight = TIME_RULER_HEIGHT + 1;
    if (bounds.getHeight() < minHeight || bounds.getWidth() <= 0) {
        // Hide everything when too small to avoid zero-sized paint
        timeRuler_->setBounds(0, 0, 0, 0);
        viewport_->setBounds(0, 0, 0, 0);
        if (playheadOverlay_)
            playheadOverlay_->setBounds(0, 0, 0, 0);
        if (horizontalScrollBar_)
            horizontalScrollBar_->setBounds(0, 0, 0, 0);
        return;
    }

    rail_.setBounds(bounds.removeFromLeft(magda::EditorRail::kWidth));

    auto rulerArea = bounds.removeFromTop(TIME_RULER_HEIGHT);
    timeRuler_->setBounds(rulerArea);

    // Horizontal scroll/zoom bar at the bottom
    if (horizontalScrollBar_ && bounds.getHeight() > H_SCROLLBAR_HEIGHT) {
        auto scrollBarArea = bounds.removeFromBottom(H_SCROLLBAR_HEIGHT);
        horizontalScrollBar_->setBounds(scrollBarArea);
    } else if (horizontalScrollBar_) {
        horizontalScrollBar_->setBounds(0, 0, 0, 0);
    }

    // Viewport fills remaining space
    viewport_->setBounds(bounds);

    // Playhead overlay covers the viewport area
    if (playheadOverlay_) {
        playheadOverlay_->setBounds(bounds);
    }

    // Set grid minimum height to match viewport's visible height so waveform fills the space
    if (gridComponent_) {
        gridComponent_->setMinimumHeight(viewport_->getMaximumVisibleHeight());
        gridComponent_->setParentWidth(viewport_->getWidth());
    }

    // Update grid size
    updateGridSize();

    // Refresh the horizontal scroll bar — viewport width or content width
    // may have changed, which shifts the visible fraction.
    updateHorizontalScrollBar();
}

// ============================================================================
// Panel Lifecycle
// ============================================================================

void WaveformEditorContent::onActivated() {
    // Check for selected audio clip
    magda::ClipId selectedClip = magda::ClipManager::getInstance().getSelectedClip();
    if (selectedClip != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(selectedClip);
        if (clip && clip->isAudio()) {
            setClip(selectedClip);
        }
    }
}

void WaveformEditorContent::onDeactivated() {
    // Nothing to do
}

// ============================================================================
// Mouse Interaction
// ============================================================================

void WaveformEditorContent::mouseDown(const juce::MouseEvent& event) {
    bool overHeader = event.y < TIME_RULER_HEIGHT;
    if (overHeader) {
        headerDragActive_ = true;
        headerDragStartX_ = event.x;
        headerDragStartY_ = event.y;
        headerDragAnchorX_ = event.x - viewport_->getX();
        headerDragStartZoom_ = horizontalZoom_;
    }
}

void WaveformEditorContent::mouseDrag(const juce::MouseEvent& event) {
    if (headerDragActive_) {
        const int deltaX = event.x - headerDragStartX_;
        const int deltaY = headerDragStartY_ - event.y;
        const auto axis = std::abs(deltaX) > std::abs(deltaY) ? magda::GestureAxis::Horizontal
                                                              : magda::GestureAxis::Vertical;
        const int dragDelta = axis == magda::GestureAxis::Horizontal ? deltaX : deltaY;
        const auto gesture = magda::GestureRouter::getInstance().resolveDrag(
            magda::GestureContext::Waveform, magda::GestureArea::Header, axis, event.mods,
            static_cast<float>(dragDelta), {headerDragAnchorX_, headerDragStartY_});
        if (gesture.type != magda::GestureActionType::ZoomHorizontal)
            return;

        double newZoom = headerDragStartZoom_ * std::pow(2.0, gesture.magnitude);
        newZoom = juce::jlimit(MIN_ZOOM, MAX_ZOOM, newZoom);

        if (newZoom != horizontalZoom_) {
            if (dragDelta > 0) {
                setMouseCursor(magda::CursorManager::getInstance().getZoomInCursor());
            } else if (dragDelta < 0) {
                setMouseCursor(magda::CursorManager::getInstance().getZoomOutCursor());
            }

            performAnchorPointZoom(newZoom / horizontalZoom_, headerDragAnchorX_);
        }
    }
}

void WaveformEditorContent::mouseUp(const juce::MouseEvent& /*event*/) {
    headerDragActive_ = false;
}

void WaveformEditorContent::mouseMove(const juce::MouseEvent& event) {
    bool overHeader = event.y < TIME_RULER_HEIGHT;
    if (overHeader) {
        setMouseCursor(magda::CursorManager::getInstance().getZoomCursor());
    } else {
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
}

void WaveformEditorContent::mouseWheelMove(const juce::MouseEvent& event,
                                           const juce::MouseWheelDetails& wheel) {
    // Wheel scrolls the sample view horizontally, via GestureRouter (#1350).
    // The Waveform binding carries the editor's original sensitivity (800), so
    // magnitude reproduces the previous raw-delta * 800 step.
    const auto gesture = magda::GestureRouter::getInstance().resolve(
        magda::GestureContext::Waveform, wheel, event.mods, event.getPosition());
    if (gesture.type == magda::GestureActionType::ScrollHorizontal) {
        setVirtualScrollX(virtualScrollX_ - static_cast<int>(gesture.magnitude));
        return;
    }

    if (gesture.type == magda::GestureActionType::ZoomHorizontal) {
        int anchorX = event.x - viewport_->getX();
        performAnchorPointZoom(std::pow(2.0, static_cast<double>(gesture.magnitude)), anchorX);
    }
}

void WaveformEditorContent::mouseMagnify(const juce::MouseEvent& event, float scaleFactor) {
    int anchorX = event.x - viewport_->getX();
    performAnchorPointZoom(static_cast<double>(scaleFactor), anchorX);
}

// ============================================================================
// ClipManagerListener
// ============================================================================

void WaveformEditorContent::clipsChanged() {
    // Check if our clip was deleted
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (!clip) {
            editingClipId_ = magda::INVALID_CLIP_ID;
            gridComponent_->setClip(magda::INVALID_CLIP_ID);
        }
    }
}

void WaveformEditorContent::clipPropertyChanged(magda::ClipId clipId) {
    if (clipId == editingClipId_) {
        const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
        if (clip) {
            applyClipGridSettings();
            const double currentBpm = projectBpm();
            const double clipStart = axisClipStart(*clip, currentBpm);
            const double clipLength = axisClipLength(*clip, currentBpm);

            // Update clip boundaries (needed for resize)
            // and display info (offset marker, loop markers).
            gridComponent_->updateClipPosition(clipStart, clipLength);
            timeRuler_->setClipLength(clipLength);

            updateDisplayInfo(*clip);

            // Update warp mode state
            bool warpEnabled = magda::audioEventRef(*clip).warpEnabled;
            // No warp markers where an ARA plugin plays the clip (#1579).
            gridComponent_->setWarpMode(warpEnabled && !magda::araPluginForClip(editingClipId_));

            // Latched first: the edit below notifies, and lands back here.
            const bool wasWarpEnabled = std::exchange(wasWarpEnabled_, warpEnabled);
            if (warpEnabled && !wasWarpEnabled)
                magda::seedWarpMarkersFromTransients(editingClipId_,
                                                     cachedBpm_ > 0.0 ? cachedBpm_ : 120.0);
            else if (!warpEnabled && wasWarpEnabled)
                magda::clearWarpMarkers(editingClipId_);
            refreshWarpMarkers();
        }
        syncGainEnvelope();

        // Check if cached transients were invalidated (e.g. sensitivity changed)
        if (clip->isAudio() && !magda::audioEventRef(*clip).sourceFilePath().isEmpty()) {
            const auto* cached = magda::AudioThumbnailManager::getInstance().getCachedTransients(
                magda::audioEventRef(*clip).sourceFilePath());
            if (cached) {
                gridComponent_->setTransientTimes(*cached);
                transientsCached_ = true;
                setTransientsUpdating(false);
            } else {
                transientsCached_ = false;
                requestTransientDetection();
            }
        }

        updateGridSize();
        repaint();
    }
}

void WaveformEditorContent::transientsChanged(const juce::String& filePath) {
    // Detection finished for a clip we're no longer editing: drop the spinner
    // (it would otherwise stick — nothing else clears it).
    if (editingClipId_ == magda::INVALID_CLIP_ID) {
        setTransientsUpdating(false);
        return;
    }
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    if (clip == nullptr || !clip->isAudio()) {
        setTransientsUpdating(false);
        return;
    }
    if (magda::audioEventRef(*clip).sourceFilePath() != filePath)
        return;
    const auto* cached = magda::AudioThumbnailManager::getInstance().getCachedTransients(filePath);
    if (cached) {
        const double bpm = projectBpm();
        const double clipStart = axisClipStart(*clip, bpm);
        const double clipLength = axisClipLength(*clip, bpm);
        gridComponent_->setClip(editingClipId_);
        gridComponent_->updateClipPosition(clipStart, clipLength);
        timeRuler_->setClipLength(clipLength);
        updateDisplayInfo(*clip);
        updateGridSize();

        gridComponent_->setTransientTimes(*cached);
        gridComponent_->repaint();
        if (viewport_)
            viewport_->repaint();
        repaint();
        transientsCached_ = true;
        setTransientsUpdating(false);
        return;
    }

    transientsCached_ = false;
    setTransientsUpdating(true);
}

void WaveformEditorContent::clipSelectionChanged(magda::ClipId clipId) {
    // Auto-switch to the selected clip if it's an audio clip
    if (clipId != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
        if (clip && clip->isAudio()) {
            setClip(clipId);
        }
    }
}

// ============================================================================
// UndoManagerListener
// ============================================================================

void WaveformEditorContent::undoStateChanged() {
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        refreshWarpMarkers();
    }
}

// ============================================================================
// TimelineStateListener
// ============================================================================

void WaveformEditorContent::timelineStateChanged(const TimelineState& state, ChangeFlags changes) {
    // Playhead changes
    if (hasFlag(changes, ChangeFlags::Playhead)) {
        cachedEditPositionBeats_ = state.playhead.editPositionBeats;
        cachedPlaybackPositionBeats_ = state.playhead.playbackPositionBeats;
        // Session playhead is now per-clip (ClipInfo::sessionPlayheadBeats)
        cachedIsPlaying_ = state.playhead.isPlaying;
        movePlayhead();
    }

    // Tempo changes - BPM zoom scaling + ruler sync
    if (hasFlag(changes, ChangeFlags::Tempo)) {
        double newBpm = state.tempo.bpm;

        // A seconds axis rescales so a bar keeps its width; a beat axis already does.
        if (!cachedDisplayInfo_.musical && cachedBpm_ > 0.0 &&
            std::abs(newBpm - cachedBpm_) > 0.01) {
            horizontalZoom_ =
                juce::jlimit(MIN_ZOOM, MAX_ZOOM, horizontalZoom_ * newBpm / cachedBpm_);
            gridComponent_->setHorizontalZoom(horizontalZoom_);
        }
        cachedBpm_ = newBpm;

        // Sync tempo to the TimeRuler so beat grid and snap stay in sync
        syncRulerZoom();
        timeRuler_->setTimeSignature(state.tempo.timeSignatureNumerator,
                                     state.tempo.timeSignatureDenominator);

        // A free clip's seconds change with the tempo (#1157).
        if (editingClipId_ != magda::INVALID_CLIP_ID) {
            const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
            if (clip) {
                const double clipLength = axisClipLength(*clip, newBpm);
                const double clipStart = axisClipStart(*clip, newBpm);
                timeRuler_->setClipLength(clipLength);
                if (gridComponent_)
                    gridComponent_->updateClipPosition(clipStart, clipLength);
                updateDisplayInfo(*clip);
            }
        }
        updateGridSize();
        gridComponent_->repaint();
    }
}

// ============================================================================
// Public Methods
// ============================================================================

void WaveformEditorContent::setMultiClipSelection(
    const std::unordered_set<magda::ClipId>& clipIds) {
    juce::StringArray names;
    if (clipIds.size() > 1) {
        auto& cm = magda::ClipManager::getInstance();
        for (auto cid : clipIds) {
            if (const auto* clip = cm.getClip(cid))
                names.add(clip->name);
        }
        names.sort(true);
    }
    if (names == multiClipNames_)
        return;

    multiClipNames_ = std::move(names);
    if (!multiClipNames_.isEmpty()) {
        setClip(magda::INVALID_CLIP_ID);
        setTransientsUpdating(false);
        // Hide the grid so its own "No audio clip selected" empty state
        // doesn't show through underneath the placeholder.
        if (viewport_)
            viewport_->setVisible(false);
    } else if (viewport_) {
        viewport_->setVisible(true);
    }
    repaint();
}

void WaveformEditorContent::setClip(magda::ClipId clipId) {
    if (clipId != magda::INVALID_CLIP_ID) {
        multiClipNames_.clear();
        if (viewport_)
            viewport_->setVisible(true);
    }
    if (editingClipId_ != clipId) {
        editingClipId_ = clipId;
        transientsCached_ = false;
        gridComponent_->setClip(clipId);

        // Update time ruler with clip info
        const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
        if (clip) {
            setRelativeTimeMode(true);

            const double bpm = projectBpm();
            cachedBpm_ = bpm;

            // The axis first: the clip's span and the ruler's zoom are in its unit.
            updateDisplayInfo(*clip);
            const double clipStart = axisClipStart(*clip, bpm);
            const double clipLength = axisClipLength(*clip, bpm);
            gridComponent_->updateClipPosition(clipStart, clipLength);
            timeRuler_->setTimeOffset(0.0);
            timeRuler_->setClipLength(clipLength);
        }

        // Update warp mode state
        if (clip) {
            bool warpEnabled = magda::audioEventRef(*clip).warpEnabled;
            // No warp markers where an ARA plugin plays the clip (#1579).
            gridComponent_->setWarpMode(warpEnabled && !magda::araPluginForClip(editingClipId_));
            wasWarpEnabled_ = warpEnabled;

            refreshWarpMarkers();
        }
        syncGainEnvelope();

        // Check for cached transients or request async detection.
        if (clip && clip->isAudio() && !magda::audioEventRef(*clip).sourceFilePath().isEmpty()) {
            const auto* cached = magda::AudioThumbnailManager::getInstance().getCachedTransients(
                magda::audioEventRef(*clip).sourceFilePath());
            if (cached) {
                gridComponent_->setTransientTimes(*cached);
                transientsCached_ = true;
                setTransientsUpdating(false);
            } else {
                requestTransientDetection();
            }
        } else {
            // No audio target (deselected / multi-selection / MIDI): nothing
            // is being waited on — clear the spinner or it sticks forever.
            setTransientsUpdating(false);
        }

        updateGridSize();
        scrollToClipStart();
        repaint();
    }
}

void WaveformEditorContent::setRelativeTimeMode(bool relative) {
    juce::ignoreUnused(relative);

    const bool changed = !relativeTimeMode_;
    relativeTimeMode_ = true;

    gridComponent_->setRelativeMode(true);
    timeRuler_->setRelativeMode(true);

    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    if (clip && timeRuler_) {
        double bpm = cachedBpm_ > 0.0 ? cachedBpm_ : 120.0;
        updateDisplayInfo(*clip);
        timeRuler_->setTimeOffset(0.0);
        timeRuler_->setClipLength(axisClipLength(*clip, bpm));
    }

    updateGridSize();
    if (changed) {
        scrollToClipStart();
        repaint();
    }
}

void WaveformEditorContent::setPropertiesPanelOpen(bool open) {
    propertiesToggle_->updateSvgData(
        open ? BinaryData::right_close_svg : BinaryData::right_open_svg,
        open ? BinaryData::right_close_svgSize : BinaryData::right_open_svgSize);
}

void WaveformEditorContent::setGridSettingsFromUI(bool autoGrid, int numerator, int denominator) {
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;
    magda::ClipManager::getInstance().setClipGridSettings(editingClipId_, autoGrid, numerator,
                                                          denominator);
    applyClipGridSettings();
}

double WaveformEditorContent::getGridResolutionBeats() const {
    return gridComponent_ ? gridComponent_->getGridResolutionBeats() : 0.0;
}

void WaveformEditorContent::applyClipGridSettings() {
    if (!gridComponent_)
        return;

    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    double beats = 0.0;
    if (clip != nullptr && !clip->gridAutoGrid) {
        beats = 4.0 * clip->gridNumerator / static_cast<double>(clip->gridDenominator);
    } else {
        double signatureBeat = 1.0;
        if (auto* controller = magda::TimelineController::getCurrent())
            signatureBeat = controller->getState().tempo.signatureBeatLength();
        constexpr int minPixelSpacing = 20;
        const double frac = magda::GridConstants::findBeatSubdivision(
            pixelsPerBeat(), signatureBeat, minPixelSpacing);
        beats = frac > 0.0 ? frac : signatureBeat;
    }

    gridComponent_->setGridResolutionBeats(beats);
    if (timeRuler_)
        timeRuler_->setGridResolution(beats);
    if (clip != nullptr)
        applySnap(clip->gridSnapEnabled);
}

void WaveformEditorContent::setSnapEnabledFromUI(bool enabled) {
    if (editingClipId_ != magda::INVALID_CLIP_ID)
        magda::ClipManager::getInstance().setClipSnapEnabled(editingClipId_, enabled);
    applySnap(enabled);
}

void WaveformEditorContent::applySnap(bool enabled) {
    snapEnabled_ = enabled;
    if (gridComponent_)
        gridComponent_->setSnapEnabled(enabled);
    if (timeRuler_)
        timeRuler_->setSnapEnabled(enabled);
}

bool WaveformEditorContent::editingClipHasMultipleTakes() const {
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    return clip && clip->isAudio() && clip->audio().takes.size() > 1;
}

void WaveformEditorContent::syncGainEnvelope() {
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    const auto editable = clip && clip->isAudio();
    const auto takeLanes = editable && clip->audio().takes.size() > 1 && clip->takesExpanded;
    const auto shown = editable && clip->gainEnvelopeShown && !takeLanes &&
                       !araPluginForClip(clip->id).has_value();

    gridComponent_->setGainEnvelopeShown(shown);
}

bool WaveformEditorContent::areTakesExpanded() const {
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    return clip && clip->isAudio() && clip->takesExpanded;
}

void WaveformEditorContent::setTakesExpanded(bool expanded) {
    auto& cm = magda::ClipManager::getInstance();
    auto* clip = cm.getClip(editingClipId_);
    if (!clip || !clip->isAudio())
        return;
    clip->takesExpanded = expanded;
    cm.forceNotifyClipPropertyChanged(editingClipId_);
}

// ============================================================================
// Private Helpers
// ============================================================================

int WaveformEditorContent::getMaxVirtualScrollX() const {
    if (!gridComponent_ || !viewport_)
        return 0;
    juce::int64 maxScroll =
        gridComponent_->getVirtualContentWidth() - static_cast<juce::int64>(viewport_->getWidth());
    if (maxScroll <= 0)
        return 0;
    // Cap to INT_MAX so downstream int math stays safe
    return static_cast<int>(
        juce::jmin(maxScroll, static_cast<juce::int64>(std::numeric_limits<int>::max())));
}

void WaveformEditorContent::setVirtualScrollX(int x) {
    x = juce::jlimit(0, getMaxVirtualScrollX(), x);
    virtualScrollX_ = x;
    if (gridComponent_)
        gridComponent_->setScrollOffset(x, 0);
    if (timeRuler_)
        timeRuler_->setScrollOffset(x);
    refreshPlayhead();
    if (!isUpdatingFromScrollBar_)
        updateHorizontalScrollBar();
}

void WaveformEditorContent::updateHorizontalScrollBar() {
    if (!horizontalScrollBar_ || !gridComponent_ || !viewport_)
        return;
    const juce::int64 contentW = gridComponent_->getVirtualContentWidth();
    const int viewW = viewport_->getWidth();
    if (contentW <= 0 || viewW <= 0)
        return;
    const double start = static_cast<double>(virtualScrollX_) / static_cast<double>(contentW);
    const double end = static_cast<double>(virtualScrollX_ + viewW) / static_cast<double>(contentW);
    horizontalScrollBar_->setVisibleRange(start, juce::jmin(1.0, end));
}

void WaveformEditorContent::updateGridSize() {
    if (gridComponent_) {
        gridComponent_->updateGridSize();
        applyClipGridSettings();

        // Update time ruler length
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (clip && timeRuler_) {
            double fileDuration = 0.0;
            if (magda::audioEventRef(*clip).sourceFilePath().isNotEmpty()) {
                auto* thumbnail = magda::AudioThumbnailManager::getInstance().getThumbnail(
                    magda::audioEventRef(*clip).sourceFilePath());
                if (thumbnail) {
                    fileDuration = thumbnail->getTotalLength();
                }
            }
            double bpm = cachedBpm_ > 0.0 ? cachedBpm_ : 120.0;
            auto info = magda::ClipDisplayInfo::from(*clip, bpm, fileDuration);
            double totalTime = info.fileExtentTimeline();

            // Ensure the ruler extends at least to the right edge of the viewport.
            // Padding is in whole bars so the ruler ends on a musically sensible boundary.
            const double bar = timeRuler_->fromBeats(4.0);  // one 4/4 bar on the axis
            double viewportEndTime = 0.0;
            if (viewport_ && gridComponent_ && horizontalZoom_ > 0.0) {
                int viewW = viewport_->getWidth();
                viewportEndTime = static_cast<double>(virtualScrollX_ + viewW) / horizontalZoom_;
            }
            double rulerLength = juce::jmax(totalTime + bar * 4.0, viewportEndTime + bar);
            timeRuler_->setTimelineLength(rulerLength);
        }
    }
}

void WaveformEditorContent::scrollToClipStart() {
    // The clip's start marker sits at the left edge; the file can start well before it.
    setVirtualScrollX(static_cast<int>(cachedDisplayInfo_.offsetPositionSeconds * horizontalZoom_));
}

void WaveformEditorContent::updateDisplayInfo(const magda::ClipInfo& clip) {
    const double bpm = projectBpm();

    // Get file duration for source extent calculation
    double fileDuration = 0.0;
    if (audioEventRef(clip).sourceFilePath().isNotEmpty()) {
        auto* thumbnail = magda::AudioThumbnailManager::getInstance().getThumbnail(
            audioEventRef(clip).sourceFilePath());
        if (thumbnail) {
            fileDuration = thumbnail->getTotalLength();
        }
    }

    auto info = magda::ClipDisplayInfo::from(clip, bpm, fileDuration);
    const auto& previous = cachedDisplayInfo_;
    if (info.musical != previous.musical && previous.sourcePerUnit > 0.0 &&
        info.sourcePerUnit > 0.0) {
        // A new axis unit keeps the pixels per source second.
        horizontalZoom_ = juce::jlimit(
            MIN_ZOOM, MAX_ZOOM, horizontalZoom_ * info.sourcePerUnit / previous.sourcePerUnit);
        gridComponent_->setHorizontalZoom(horizontalZoom_);
    }
    cachedDisplayInfo_ = info;
    gridComponent_->setDisplayInfo(info);
    if (timeRuler_) {
        const auto unit =
            info.musical ? magda::TimeRuler::Unit::Beats : magda::TimeRuler::Unit::Seconds;
        if (timeRuler_->getUnit() != unit)
            timeRuler_->setUnit(unit);
        syncRulerZoom();
        timeRuler_->setBarOrigin(info.beatOnePositionSeconds);
    }

    // Update time ruler loop region (green when active, grey when disabled)
    // Display anchored at file start — loop markers at real source positions
    if (timeRuler_) {
        bool showMarkers = clip.loopEnabled && audioEventRef(clip).loopLengthSeconds() > 0.0;
        bool loopIsActive = clip.loopEnabled;
        double loopStartPos = info.loopStartPositionSeconds;
        double loopLen = info.loopLengthSeconds;
        timeRuler_->setLoopRegion(loopStartPos, loopLen, showMarkers, loopIsActive);

        // The start flag marks a looped clip's start, so the ruler draws no phase marker.
        timeRuler_->setLoopPhaseMarker(0.0, false);
        timeRuler_->setClipMarkersEnabled(true);
        timeRuler_->setClipStartFloor(0.0);
        timeRuler_->setClipMarkerSpan(info.clipEdgeSpan(axisClipLength(clip, bpm)));
    }
}

double WaveformEditorContent::projectBpm() const {
    if (auto* controller = magda::TimelineController::getCurrent())
        return controller->getState().tempo.bpm;
    return magda::DEFAULT_BPM;
}

double WaveformEditorContent::pixelsPerBeat() const {
    return horizontalZoom_ * timeRuler_->fromBeats(1.0);
}

void WaveformEditorContent::syncRulerZoom() {
    if (!timeRuler_)
        return;
    timeRuler_->setTempo(projectBpm());
    timeRuler_->setZoom(pixelsPerBeat());
}

void WaveformEditorContent::performAnchorPointZoom(double zoomFactor, int anchorX) {
    if (!std::isfinite(zoomFactor) || zoomFactor <= 0.0 || !gridComponent_)
        return;

    if (viewport_)
        anchorX = juce::jlimit(0, juce::jmax(0, viewport_->getWidth() - 1), anchorX);

    // anchorX is in viewport-local coordinates. Convert to time using current virtual scroll.
    double anchorTime = gridComponent_->pixelToTime(anchorX);
    const double maxAnchorTime =
        juce::jmax(0.0, static_cast<double>(gridComponent_->getVirtualContentWidth()) /
                            juce::jmax(1.0, horizontalZoom_));
    anchorTime = juce::jlimit(0.0, maxAnchorTime, anchorTime);

    // Apply zoom
    double newZoom = horizontalZoom_ * zoomFactor;
    newZoom = juce::jlimit(MIN_ZOOM, MAX_ZOOM, newZoom);

    if (newZoom != horizontalZoom_) {
        horizontalZoom_ = newZoom;

        // Update grid component
        gridComponent_->setHorizontalZoom(horizontalZoom_);

        syncRulerZoom();

        updateGridSize();

        // Recompute scroll so anchorTime stays at anchorX
        int newScrollX =
            static_cast<int>(anchorTime * horizontalZoom_) + GRID_LEFT_PADDING - anchorX;
        setVirtualScrollX(newScrollX);
    }
}

// ============================================================================
// Zoom to time range
// ============================================================================

void WaveformEditorContent::zoomToTimeRange(double startTime, double endTime) {
    if (endTime <= startTime)
        return;

    double duration = endTime - startTime;
    double padding = duration * 0.05;

    int viewWidth = viewport_ ? viewport_->getWidth() : getWidth();
    double newZoom = static_cast<double>(viewWidth) / (duration + padding * 2.0);
    newZoom = juce::jlimit(MIN_ZOOM, MAX_ZOOM, newZoom);

    horizontalZoom_ = newZoom;
    gridComponent_->setHorizontalZoom(horizontalZoom_);

    syncRulerZoom();

    updateGridSize();

    int scrollX = static_cast<int>((startTime - padding) * horizontalZoom_) + GRID_LEFT_PADDING;
    setVirtualScrollX(juce::jmax(0, scrollX));
}

// ============================================================================
// Warp Helpers
// ============================================================================

void WaveformEditorContent::refreshWarpMarkers() {
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;
    gridComponent_->setWarpMarkers(magda::getClipWarpMarkers(editingClipId_));
}

void WaveformEditorContent::requestTransientDetection() {
    if (transientsCached_)
        return;
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;

    setTransientsUpdating(true);
    if (magda::WarpMarkerManager::getInstance().getTransientTimes(editingClipId_)) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (clip && !magda::audioEventRef(*clip).sourceFilePath().isEmpty()) {
            const auto* cached = magda::AudioThumbnailManager::getInstance().getCachedTransients(
                magda::audioEventRef(*clip).sourceFilePath());
            if (cached) {
                gridComponent_->setTransientTimes(*cached);
                setTransientsUpdating(false);
            }
        }
        transientsCached_ = true;
    }
}

void WaveformEditorContent::setTransientsUpdating(bool updating) {
    if (transientsUpdating_ == updating)
        return;

    transientsUpdating_ = updating;
    transientSpinnerPhase_ = 0.0f;
    if (transientsUpdating_) {
        startTimerHz(30);
    } else {
        stopTimer();
    }
    repaint();
}

void WaveformEditorContent::timerCallback() {
    if (!transientsUpdating_) {
        stopTimer();
        return;
    }

    transientSpinnerPhase_ += 0.22f;
    if (transientSpinnerPhase_ > juce::MathConstants<float>::twoPi)
        transientSpinnerPhase_ -= juce::MathConstants<float>::twoPi;
    repaint();
}

// ============================================================================
// Slice Helpers
// ============================================================================

void WaveformEditorContent::sliceAtWarpMarkers() {
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;

    double tempo = cachedBpm_ > 0.0 ? cachedBpm_ : 120.0;
    magda::sliceClipAtWarpMarkers(editingClipId_, tempo);

    editingClipId_ = magda::INVALID_CLIP_ID;
    gridComponent_->setClip(magda::INVALID_CLIP_ID);
}

void WaveformEditorContent::sliceAtGrid() {
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;

    double bpm = cachedBpm_ > 0.0 ? cachedBpm_ : 120.0;
    double gridBeats = gridComponent_->getGridResolutionBeats();
    if (gridBeats <= 0.0)
        return;

    magda::sliceClipAtGrid(editingClipId_, gridBeats, bpm);

    editingClipId_ = magda::INVALID_CLIP_ID;
    gridComponent_->setClip(magda::INVALID_CLIP_ID);
}

void WaveformEditorContent::sliceWarpMarkersToDrumGrid() {
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;

    double tempo = cachedBpm_ > 0.0 ? cachedBpm_ : 120.0;
    magda::sliceWarpMarkersToDrumGrid(editingClipId_, tempo);
}

void WaveformEditorContent::sliceAtGridToDrumGrid() {
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;

    double bpm = cachedBpm_ > 0.0 ? cachedBpm_ : 120.0;
    double gridBeats = gridComponent_->getGridResolutionBeats();
    if (gridBeats <= 0.0)
        return;

    magda::sliceAtGridToDrumGrid(editingClipId_, gridBeats, bpm);
}

}  // namespace magda::daw::ui
