// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipComponent.hpp"

#include <BinaryData.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <ranges>
#include <unordered_set>

#include "../../dialogs/settings/SettingsLink.hpp"
#include "../../panels/state/PanelController.hpp"
#include "../../state/TimelineController.hpp"
#include "../../state/TimelineEvents.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/CursorManager.hpp"
#include "../../themes/FontManager.hpp"
#include "../../utils/SelectionPolicy.hpp"
#include "../common/EditTool.hpp"
#include "../common/Toast.hpp"
#include "../tracks/TrackContentPanel.hpp"
#include "../waveform/ClipWaveformPainter.hpp"
#include "../waveform/WarpedWaveformRenderer.hpp"
#include "ClipEnvelopeOverlay.hpp"
#include "ClipNotePainter.hpp"
#include "audio/AraTracks.hpp"
#include "audio/AudioThumbnailManager.hpp"
#include "core/ChordAnnotationCommands.hpp"
#include "core/ChordProgressionConverter.hpp"
#include "core/ClipCommands.hpp"
#include "core/ClipDisplayInfo.hpp"
#include "core/ClipOperations.hpp"
#include "core/ClipPropertyCommands.hpp"
#include "core/Config.hpp"
#include "core/GestureRouter.hpp"
#include "core/MidiClipEdit.hpp"
#include "core/MidiNoteCommands.hpp"
#include "core/PasteTargetResolver.hpp"
#include "core/SelectionManager.hpp"
#include "core/TempoUtils.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "core/WarpMarkerCommands.hpp"
#include "engine/AudioEngine.hpp"
#include "stem_separation/DemucsSeparator.hpp"
#include "stem_separation/StemSeparationService.hpp"
#include "transcription/TranscriptionService.hpp"
#include "ui/components/common/HelpText.hpp"

namespace magda {

namespace {
/// A seconds grid's lines are seconds: its step in beats is taken where the clip starts.
double sliceGridBeats(const TimelineState& state, double clipStartBeat) {
    if (!state.usesSecondsGrid())
        return state.getSnapBeatFraction(clipStartBeat);
    const double startSeconds = state.beatsToSeconds(clipStartBeat);
    return state.secondsToBeats(startSeconds + state.getSnapInterval()) - clipStartBeat;
}
}  // namespace

namespace {
/**
 * @brief Point the bottom panel at the editor for the clip's type.
 *
 * It never expands a collapsed panel: selecting a clip is not a request to reopen it (#1963).
 * MIDI is left to BottomPanel, which picks piano roll or drum grid by preference.
 */
void focusEditorTab(ClipId id) {
    const auto* c = ClipManager::getInstance().getClip(id);
    if (c != nullptr && c->isAudio())
        daw::ui::PanelController::getInstance().setActiveTabByType(
            daw::ui::PanelLocation::Bottom, daw::ui::PanelContentType::WaveformEditor);
}

/// The timeline's tempo map, when one is wired.
const TempoMap* currentTempoMap() {
    const auto* timeline = TimelineController::getCurrent();
    return timeline != nullptr ? timeline->tempoMap() : nullptr;
}

// Through the tempo map when it is wired, else at the constant bpm. Fades are
// seconds, so their limits are measured here.
double timelineLengthSeconds(const ClipInfo& clip, double bpm) {
    if (auto* tc = TimelineController::getCurrent(); tc && tc->tempoMap())
        return clip.getTimelineLength(*tc->tempoMap());
    return clip.getTimelineLength(bpm);
}

// Left-resize moves the clip start, so the preview has to carry the derived
// read position (audio anchor and loop start, MIDI anchor) across as well as the
// placement. Used for the dragged clip and every other clip in the selection.
void applyLeftResizePreview(ClipInfo& target, const ClipInfo& preview, double bpm) {
    ClipOperations::setBeatPlacement(target, preview.placement.startBeat,
                                     preview.placement.lengthBeats, bpm);
    if (auto* targetEvent = target.primaryEvent()) {
        targetEvent->sourceAnchorSamples = audioEventRef(preview).sourceAnchorSamples;
        targetEvent->loopStartSamples = audioEventRef(preview).loopStartSamples;
    }
    const auto loop = target.midiFold();
    MidiClipEdit::restore(target, preview.midiFold().anchorBeats, loop.loopStartBeats,
                          loop.loopLengthBeats);
}

// Undo the fields applyLeftResizePreview touched, so the resize commands capture the
// pre-drag state for undo.
void restoreLeftResizePreview(ClipInfo& target, const ClipInfo& snapshot, double bpm) {
    ClipOperations::setBeatPlacement(target, snapshot.placement.startBeat,
                                     snapshot.placement.lengthBeats, bpm);
    if (auto* targetEvent = target.primaryEvent()) {
        targetEvent->sourceAnchorSamples = audioEventRef(snapshot).sourceAnchorSamples;
        targetEvent->loopStartSamples = audioEventRef(snapshot).loopStartSamples;
    }
    const auto loop = target.midiFold();
    MidiClipEdit::restore(target, snapshot.midiFold().anchorBeats, loop.loopStartBeats,
                          loop.loopLengthBeats);
}

void showMidiClipLibrarySaveFailedAlert() {
    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::WarningIcon, "Save MIDI Clip Failed",
        "Could not write the MIDI clip file or add it to the media library.");
}

void showExternalEditorFailedAlert(const juce::String& message) {
    juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                           "Edit in External Editor Failed", message);
}

// Run chord detection on a MIDI clip and write the result onto the singleton
// chord track as a new "Progression" clip (canonical voicings + linked chord
// blocks). When `replace` is set the chord track's existing clips are cleared
// first; otherwise the new progression is appended. One undo step. (#1506)
void extractChordsToChordTrack(magda::ClipId sourceClipId, bool replace) {
    auto& cm = ClipManager::getInstance();
    const auto* source = cm.getClip(sourceClipId);
    if (source == nullptr || !source->isMidi() || source->midiNotes.empty())
        return;

    const auto extracted = magda::extractChordsFromNotes(source->midiNotes);
    if (extracted.empty()) {
        magda::daw::ui::Toast::showGlobal("No chords detected in clip");
        return;
    }

    // Span the chord clip over the source's beat range so the progression sits
    // beneath the notes it came from.
    const double clipStart = source->placement.startBeat;
    double extractEnd = 0.0;
    for (const auto& ex : extracted)
        extractEnd = std::max(extractEnd, ex.startBeat + ex.lengthBeats);
    const double clipLength = std::max(source->placement.lengthBeats, extractEnd);

    const auto chordTrackId = ensureChordTrackWithSeparator();
    if (chordTrackId == magda::INVALID_TRACK_ID)
        return;

    magda::CompoundOperationScope scope("Extract Chords to Chord Track");
    auto& undo = UndoManager::getInstance();

    if (replace) {
        for (const auto cid : cm.getClipsOnTrack(chordTrackId))
            undo.executeCommand(std::make_unique<DeleteClipCommand>(cid));
    }

    auto createCmd = std::make_unique<CreateClipCommand>(
        magda::ClipType::MIDI, chordTrackId, BeatPosition{clipStart}, BeatDuration{clipLength});
    auto* createPtr = createCmd.get();
    undo.executeCommand(std::move(createCmd));
    const auto newClipId = createPtr->getCreatedClipId();
    auto* newClip = cm.getClip(newClipId);
    if (newClip == nullptr)
        return;

    for (const auto& ex : extracted) {
        const int groupId = newClip->nextChordGroupId++;

        auto notes =
            magda::buildVoicingNotes(ex.root, ex.quality, ex.startBeat, ex.lengthBeats, 100);
        for (auto& n : notes)
            n.chordGroup = groupId;

        magda::ClipInfo::ChordAnnotation annotation;
        annotation.beatPosition = ex.startBeat;
        annotation.lengthBeats = ex.lengthBeats;
        annotation.chordName = ex.name;
        annotation.chordGroup = groupId;
        undo.executeCommand(std::make_unique<AddChordAnnotationCommand>(newClipId, annotation));

        if (!notes.empty())
            undo.executeCommand(std::make_unique<AddMultipleMidiNotesCommand>(
                newClipId, std::move(notes), "Add Chord Voicing"));
    }

    cm.forceNotifyClipPropertyChanged(newClipId);
    magda::daw::ui::Toast::showGlobal(
        replace ? juce::String("Replaced chord track with detected chords")
                : "Extracted " + juce::String(static_cast<int>(extracted.size())) +
                      " chords to chord track");
}

// Bake a chord-track progression onto a normal track as a plain, editable MIDI
// clip: the voicings come across as notes, the chord-lane annotations are
// dropped so the result is decoupled from the chord engine. (#1503)
void sendProgressionToTrack(magda::ClipId chordClipId, magda::TrackId targetTrackId) {
    auto& cm = ClipManager::getInstance();
    const auto* src = cm.getClip(chordClipId);
    if (src == nullptr || !src->isMidi() || targetTrackId == magda::INVALID_TRACK_ID)
        return;

    double tempo = 120.0;
    if (auto* tc = TimelineController::getCurrent())
        tempo = tc->getState().tempo.bpm;

    magda::CompoundOperationScope scope("Progression to MIDI Clip");
    auto& undo = UndoManager::getInstance();

    auto dupCmd = std::make_unique<DuplicateClipCommand>(
        chordClipId, BeatPosition{src->placement.startBeat}, targetTrackId, tempo);
    auto* dupPtr = dupCmd.get();
    undo.executeCommand(std::move(dupCmd));

    const auto newClipId = dupPtr->getDuplicatedClipId();
    auto* newClip = cm.getClip(newClipId);
    if (newClip == nullptr)
        return;

    // Strip the chord-ness: a plain MIDI clip with the voicings baked into notes.
    newClip->chordAnnotations.clear();
    for (auto& n : newClip->midiNotes)
        n.chordGroup = 0;
    newClip->name = src->name;
    cm.forceNotifyClipPropertyChanged(newClipId);

    magda::daw::ui::Toast::showGlobal("Progression copied as MIDI clip");
}

// Context-menu IDs for loop-record take selection (one per take), kept clear of
// the fixed item IDs and the 100-range quantize grid.
constexpr int kTakeMenuBaseId = 300;
constexpr int kTakeMenuMaxItems = 64;

// Context-menu IDs for "Send Progression to Track" (one per eligible track),
// kept clear of the take-selection range (300..363).
constexpr int kProgressionTargetBaseId = 400;

// Length of a crossfade created from the context menu (#1499). The handles
// resize it afterwards; setCrossfadeRegionBeats clamps it into both clips.
constexpr double kDefaultCrossfadeBeats = 0.5;

// Rounded rect of `bounds`, but only the part of it that falls inside
// `region`, with the corners kept where the clip's own corners are. `region`
// must be real geometry (a show-through stretch, #2003) — never the repaint
// damage rect, or a partial repaint redraws the shape around the damage
// instead of around the clip (#2026).
juce::Path makeClippedRoundedRectPath(juce::Rectangle<int> bounds, juce::Rectangle<int> region,
                                      float radius) {
    juce::Path path;

    if (bounds.isEmpty() || region.isEmpty())
        return path;

    const bool drawLeftEdge = region.getX() <= bounds.getX();
    const bool drawRightEdge = region.getRight() >= bounds.getRight();

    if (!drawLeftEdge && !drawRightEdge) {
        path.addRectangle(region.toFloat());
        return path;
    }

    const auto left = static_cast<float>(region.getX());
    const auto right = static_cast<float>(region.getRight());
    const auto top = static_cast<float>(region.getY());
    const auto bottom = static_cast<float>(region.getBottom());
    const auto boundsLeft = static_cast<float>(bounds.getX());
    const auto boundsRight = static_cast<float>(bounds.getRight());
    const float r = juce::jmin(radius, 0.5f * static_cast<float>(region.getHeight()),
                               0.5f * static_cast<float>(region.getWidth()));

    path.startNewSubPath(drawLeftEdge ? boundsLeft + r : left, top);
    path.lineTo(drawRightEdge ? boundsRight - r : right, top);

    if (drawRightEdge)
        path.quadraticTo(boundsRight, top, boundsRight, top + r);
    else
        path.lineTo(right, top);

    path.lineTo(drawRightEdge ? boundsRight : right, drawRightEdge ? bottom - r : bottom);

    if (drawRightEdge)
        path.quadraticTo(boundsRight, bottom, boundsRight - r, bottom);
    else
        path.lineTo(right, bottom);

    path.lineTo(drawLeftEdge ? boundsLeft + r : left, bottom);

    if (drawLeftEdge)
        path.quadraticTo(boundsLeft, bottom, boundsLeft, bottom - r);
    else
        path.lineTo(left, bottom);

    path.lineTo(drawLeftEdge ? boundsLeft : left, drawLeftEdge ? top + r : top);

    if (drawLeftEdge)
        path.quadraticTo(boundsLeft, top, boundsLeft + r, top);
    else
        path.lineTo(left, top);

    path.closeSubPath();
    return path;
}

void fillClippedRoundedRect(juce::Graphics& g, juce::Rectangle<int> bounds,
                            juce::Rectangle<int> region, juce::Colour colour, float radius) {
    g.setColour(colour);
    g.fillPath(makeClippedRoundedRectPath(bounds, region, radius));
}

float computeFadeGain(float alpha, FadeCurve curve) {
    const float a = alpha * juce::MathConstants<float>::halfPi;
    switch (curve) {
        case FadeCurve::Convex:
            return std::sin(a);
        case FadeCurve::Concave:
            return 1.0f - std::cos(a);
        case FadeCurve::SCurve: {
            float concave = 1.0f - std::cos(a);
            float convex = std::sin(a);
            return (1.0f - alpha) * concave + alpha * convex;
        }
        case FadeCurve::Linear:
        default:
            return alpha;
    }
}
}  // namespace

ClipComponent::ClipComponent(ClipId clipId, TrackContentPanel* parent)
    : clipId_(clipId), parentPanel_(parent) {
    setName("ClipComponent");

    // Register as ClipManager listener
    ClipManager::getInstance().addListener(this);

    // Check if this clip is currently selected
    isSelected_ = ClipManager::getInstance().getSelectedClip() == clipId_;
    syncGainEnvelope();
}

ClipComponent::~ClipComponent() {
    gainEnvelope_.reset();
    stopTimer();
    if (waveformListenerPath_.isNotEmpty())
        AudioThumbnailManager::getInstance().removeThumbnailChangeListener(waveformListenerPath_,
                                                                           this);
    ClipManager::getInstance().removeListener(this);
}

void ClipComponent::updateWaveformLoadListener(const juce::String& audioFilePath) {
    auto& mgr = AudioThumbnailManager::getInstance();
    auto* thumb = audioFilePath.isNotEmpty() ? mgr.getThumbnail(audioFilePath) : nullptr;
    // Listen only while the thumbnail exists and is still streaming in; once it
    // is fully loaded (or the clip has no audio) we want no listener.
    const juce::String wanted =
        (thumb != nullptr && !thumb->isFullyLoaded()) ? audioFilePath : juce::String();
    if (wanted == waveformListenerPath_)
        return;
    if (waveformListenerPath_.isNotEmpty())
        mgr.removeThumbnailChangeListener(waveformListenerPath_, this);
    waveformListenerPath_ = wanted;
    if (waveformListenerPath_.isNotEmpty())
        if (auto* t = mgr.getThumbnail(waveformListenerPath_))
            t->addChangeListener(this);
}

void ClipComponent::changeListenerCallback(juce::ChangeBroadcaster*) {
    // The thumbnail streamed in more samples. Repaint to fill the waveform
    // progressively, and drop the listener once it has finished loading.
    const auto* clip = getClipInfo();
    updateWaveformLoadListener(clip != nullptr ? magda::audioEventRef(*clip).sourceFilePath()
                                               : juce::String());
    repaint();
}

void ClipComponent::paint(juce::Graphics& g) {
    if (getWidth() < 1 || getHeight() < 1)
        return;

    const auto* clip = getClipInfo();
    if (!clip) {
        return;
    }

    // Time maps across the whole clip (extent); shapes use the part that can show (bounds).
    // The damaged region decides whether to paint, never what to paint: a rounded rect
    // built from it gets its corners at the damage edge instead of at the clip's (#2026).
    const auto extent = extentBounds();
    const auto bounds = shapeOf(extent);
    if (!bounds.intersects(g.getClipBounds()))
        return;

    const auto overlaps = overlapDisplay(*clip);

    // Draw based on clip type
    if (isChordClip(*clip)) {
        paintChordClip(g, *clip, extent);
    } else if (clip->isAudio()) {
        paintAudioClip(g, *clip, extent, overlaps.showThrough);
    } else {
        paintMidiClip(g, *clip, extent, overlaps.showThrough);
    }

    // Draw header (name)
    paintClipHeader(g, *clip, extent);

    const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;

    // Loop boundary lines, after the header so they run through it: where a MIDI clip goes back
    // to its loop start (V1), or every pass of an audio clip's source region.
    const auto* loopEvent = clip->primaryEvent();
    const double beatsPerSecondForLoop = tempo / 60.0;
    const double clipLengthInBeats = displayLengthBeats(*clip);
    const auto fold = clip->midiFold();
    double loopCutLengthBeats = 0.0;
    if (clip->isMidi()) {
        loopCutLengthBeats = fold.loops() ? fold.loopLengthBeats : 0.0;
    } else if (clip->loopEnabled && loopEvent != nullptr) {
        if (const double srcLength = loopEvent->loopLengthSeconds(); srcLength > 0.0)
            loopCutLengthBeats = (loopEvent->autoTempo && loopEvent->loopLengthBeats() > 0.0)
                                     ? loopEvent->loopLengthBeats()
                                     : srcLength / loopEvent->speedRatio * beatsPerSecondForLoop;
    }

    const double beatRange = juce::jmax(1.0, clipLengthInBeats);
    const auto clipBounds = extent;
    // Below a few pixels per loop the hairlines would turn the clip into a solid mass.
    constexpr float MIN_HAIRLINE_PIXEL_WIDTH = 4.0f;
    const float loopPixelWidth =
        static_cast<float>(loopCutLengthBeats / beatRange) * clipBounds.getWidth();
    if (loopCutLengthBeats > 0.0 && loopPixelWidth >= MIN_HAIRLINE_PIXEL_WIDTH) {
        const auto visibleColumns = g.getClipBounds().getHorizontalRange();
        const auto ink = deriveClipInk(displayColour(*clip));
        const auto lineTop =
            static_cast<float>(clipBounds.getY() + headerHeight() + (headerHeight() > 0 ? 2 : 0));
        const auto lineBottom = static_cast<float>(clipBounds.getBottom());
        auto drawBoundary = [&](double boundaryBeat) {
            // Rounded the way the grid places a beat, so a boundary on a bar meets its line.
            int bx = static_cast<int>(boundaryBeat / beatRange * clipBounds.getWidth() + 0.5);
            if (parentPanel_ != nullptr && !isDragging_) {
                const double zoom = parentPanel_->getZoom();
                const double start = clip->placement.startBeat;
                bx = juce::roundToInt((start + boundaryBeat) * zoom) -
                     juce::roundToInt(start * zoom);
            }

            // A dashed divider through the body in the clip's ink, fading towards the bottom.
            // The body starts where the header fill (2px past the header) ends.
            if (!visibleColumns.contains(clipBounds.getX() + bx))
                return;
            const auto lineX = static_cast<float>(clipBounds.getX() + bx);
            g.setGradientFill(juce::ColourGradient::vertical(ink.withAlpha(0.65f), lineTop,
                                                             ink.withAlpha(0.15f), lineBottom));
            for (float dy = lineTop; dy < lineBottom; dy += 6.0f)
                g.fillRect(lineX, dy, 1.0f, juce::jmin(3.0f, lineBottom - dy));
        };
        if (clip->isMidi()) {
            forEachLoopReturn(fold, clipLengthInBeats, drawBoundary);
        } else {
            for (double at = loopCutLengthBeats; at < clipLengthInBeats; at += loopCutLengthBeats)
                drawBoundary(at);
        }
    }

    // Where another clip is playing with this one (#2003). An overlap that
    // plays only the clip on top looks exactly like a single clip and is meant
    // to: it sounds like one. An overlap that plays both does not, so it is
    // hatched, on both clips of the pair. It stays inside the body: hatching
    // the header too turned the clip into a black striped block that read as
    // broken rather than as stacked.
    if (!overlaps.bothPlay.empty() && parentPanel_ != nullptr) {
        const auto body = bounds.withTrimmedTop(headerHeight());

        for (const auto& range : overlaps.bothPlay) {
            const auto region = coveringRangeBounds(range, body);
            if (region.isEmpty())
                continue;

            juce::Graphics::ScopedSaveState clipped(g);
            g.reduceClipRegion(region);

            g.setColour(juce::Colours::black.withAlpha(0.22f));
            g.fillRect(region);

            // Diagonal hatch, one line every 6px, running the full height so it
            // reads at any clip size.
            g.setColour(juce::Colours::white.withAlpha(0.10f));
            const auto height = static_cast<float>(region.getHeight());
            for (float x = static_cast<float>(region.getX()) - height;
                 x < static_cast<float>(region.getRight()); x += 6.0f) {
                g.drawLine(x, static_cast<float>(region.getBottom()), x + height,
                           static_cast<float>(region.getY()), 1.0f);
            }

            // Edges of the stretch both play, so where the overlap starts and ends reads at a
            // glance.
            g.setColour(ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION).withAlpha(0.85f));
            g.drawVerticalLine(region.getX(), static_cast<float>(region.getY()),
                               static_cast<float>(region.getBottom()));
            g.drawVerticalLine(region.getRight() - 1, static_cast<float>(region.getY()),
                               static_cast<float>(region.getBottom()));
        }
    }

    // Draw resize handles if selected
    if (isSelected_) {
        paintResizeHandles(g, extent);
    }

    // A clip an ARA plugin plays raw has no fades or volume of MAGDA's to show (#1579).
    const bool mixHandles = clip->isAudio() && !magda::araPluginForClip(clip->id).has_value();

    // Draw fade handles (selected audio clips only)
    if (isSelected_ && mixHandles) {
        paintFadeHandles(g, *clip, extent);
    }

    // Draw volume line (audio clips with non-zero volume, or when hovering/dragging) and, on a
    // selected clip, the handle that drags it; a shown gain envelope takes their place (#3064).
    if (mixHandles && !clip->gainEnvelopeShown) {
        if (std::abs(clip->volumeDB) > 0.01f || hoverVolumeHandle_ ||
            dragMode_ == DragMode::VolumeDrag) {
            auto wfArea =
                extent.reduced(2, 0).withTrimmedTop(headerHeight() + 2).withTrimmedBottom(2);
            paintVolumeLine(g, *clip, wfArea);
        }
        if (isSelected_)
            paintVolumeHandle(g);
    }

    // Marquee highlight overlay (during marquee drag)
    if (isMarqueeHighlighted_) {
        g.setColour(juce::Colours::white.withAlpha(0.2f));
        g.fillRoundedRectangle(bounds.toFloat(), CORNER_RADIUS);
    }

    // Disabled (#1736): the clip is already drawn in grey; a hatch over the body says "off".
    if (!clip->enabled) {
        const auto body = bounds.withTrimmedTop(headerHeight());
        juce::Graphics::ScopedSaveState clipped(g);
        g.reduceClipRegion(body);
        g.setColour(juce::Colours::black.withAlpha(0.25f));
        g.fillRect(body);
        g.setColour(juce::Colours::white.withAlpha(0.07f));
        const auto h = static_cast<float>(body.getHeight());
        for (float x = static_cast<float>(body.getX()) - h; x < static_cast<float>(body.getRight());
             x += 6.0f)
            g.drawLine(x, static_cast<float>(body.getBottom()), x + h,
                       static_cast<float>(body.getY()), 1.0f);
    }

    if (isShownSelected())
        paintSelectionOutline(g, bounds);

    // Frozen overlay — dim clip on frozen tracks
    auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
    if (trackInfo && trackInfo->frozen) {
        g.setColour(juce::Colours::black.withAlpha(0.35f));
        g.fillRoundedRectangle(bounds.toFloat(), CORNER_RADIUS);
    }

    // Session mode overlay — dim arrangement clips when track is in Session mode
    if (trackInfo && trackInfo->playbackMode == TrackPlaybackMode::Session &&
        clip->view == ClipView::Arrangement) {
        g.setColour(juce::Colours::black.withAlpha(0.35f));
        g.fillRoundedRectangle(bounds.toFloat(), CORNER_RADIUS);
    }
}

size_t ClipComponent::computeWaveformHash(const ClipInfo& clip) {
    size_t h = 0;
    auto combine = [&](size_t v) { h ^= v + 0x9e3779b9 + (h << 6) + (h >> 2); };
    combine(std::hash<juce::String>{}(audioEventRef(clip).sourceFilePath()));
    combine(std::hash<double>{}(clip.placement.lengthBeats));
    combine(std::hash<double>{}(audioEventRef(clip).anchorSeconds()));
    combine(std::hash<double>{}(audioEventRef(clip).speedRatio));
    combine(std::hash<float>{}(clip.volumeDB));
    combine(std::hash<float>{}(clip.gainDB));
    combine(std::hash<bool>{}(audioEventRef(clip).reversed));
    combine(std::hash<bool>{}(clip.loopEnabled));
    combine(std::hash<double>{}(audioEventRef(clip).loopStartSeconds()));
    combine(std::hash<double>{}(audioEventRef(clip).loopLengthSeconds()));
    combine(std::hash<double>{}(clip.midiFold().loopStartBeats));
    combine(std::hash<double>{}(clip.midiFold().loopLengthBeats));
    combine(std::hash<double>{}(clip.midiFold().anchorBeats));
    combine(std::hash<long long>{}(audioEventRef(clip).loopLengthSamples));
    combine(static_cast<size_t>(audioEventRef(clip).loopLengthIntent));
    combine(std::hash<double>{}(audioEventRef(clip).musicalLoopLengthBeats));
    combine(std::hash<double>{}(audioEventRef(clip).interpTotalBeats));
    combine(std::hash<bool>{}(audioEventRef(clip).warpEnabled));
    combine(std::hash<bool>{}(audioEventRef(clip).autoTempo));
    combine(std::hash<double>{}(audioEventRef(clip).fadeInSeconds));
    combine(std::hash<double>{}(audioEventRef(clip).fadeOutSeconds));
    combine(static_cast<size_t>(clip.colour.getARGB()));
    return h;
}

void ClipComponent::timerCallback() {
    // Polls the cursor only: what hovering draws is repainted by the event that changes it (#3747).
    if (mouseIsOver_) {
        const auto mods = juce::ModifierKeys::currentModifiers;
        if (!updateDragCursor(mods))
            updateCursor(mods);
    } else {
        stopTimer();
    }
}

void ClipComponent::paintAudioClipDirect(juce::Graphics& g, const ClipInfo& clip,
                                         juce::Rectangle<int> waveformArea, double lengthBeats,
                                         juce::Colour waveColourOverride) {
    // Rendering lives in the shared painter (also used by the automation
    // clip editor's track ghost); this wrapper supplies the arrangement
    // component's state: tempo, selection stroke, and resize-drag preview.
    daw::ui::ClipWaveformSpec spec;
    spec.tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
    spec.colour = waveColourOverride.isTransparent() ? juce::Colours::black : waveColourOverride;
    spec.thick = isSelected_ || SelectionManager::getInstance().isClipSelected(clipId_);
    spec.raw = magda::araPluginForClip(clip.id).has_value();
    if (isDragging_ && dragMode_ == DragMode::ResizeLeft) {
        spec.previewOffset = audioEventRef(resizePreviewClip_).anchorSeconds();
        spec.previewLoopStart = audioEventRef(resizePreviewClip_).loopStartSeconds();
    }
    daw::ui::paintClipWaveform(g, clip, clipId_, waveformArea, lengthBeats, spec);
}

void ClipComponent::paintAudioClip(juce::Graphics& g, const ClipInfo& clip,
                                   juce::Rectangle<int> bounds,
                                   const std::vector<BeatRange>& showThrough) {
    if (!bounds.intersects(g.getClipBounds()))
        return;

    auto waveformArea =
        bounds.reduced(2, 0).withTrimmedTop(headerHeight() + 2).withTrimmedBottom(2);

    const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
    const double lengthBeats = displayLengthBeats(clip);

    // Repaint as the thumbnail streams in (progressive fill). Registering a
    // change listener is reliable regardless of mouse hover, unlike the old
    // poll timer which only repainted while hovered, so long loads no longer
    // look frozen until they finish.
    updateWaveformLoadListener(audioEventRef(clip).sourceFilePath());

    // Draw directly — no offscreen cache.  AudioThumbnail is already a
    // pre-computed waveform cache (512 samples/point) so drawing from it is fast.
    // Ghost clips paint a translucent body + dimmed waveform so link-group
    // members read as mirrors of shared content.
    const bool ghosted = ClipManager::getInstance().isGhostClip(clipId_);
    const auto colour = displayColour(clip);
    paintClipBody(g, shapeOf(bounds), bodyColour(clip), showThrough);

    // A shown gain envelope dims the waveform under it, as the audio editor does (#3064), and
    // so does an ARA plugin playing the clip raw, whose MAGDA settings are off (#1579).
    auto waveColour = deriveClipInk(colour);
    if (magda::araPluginForClip(clip.id).has_value())
        waveColour = waveColour.withAlpha(0.4f);
    else if (clip.gainEnvelopeShown)
        waveColour = waveColour.withAlpha(0.35f);
    else if (ghosted)
        waveColour = waveColour.withAlpha(0.5f);
    if (const auto path = audioEventRef(clip).sourceFilePath(); path.isNotEmpty()) {
        // A centre line per channel lane, under the peaks.
        const auto* thumbnail = AudioThumbnailManager::getInstance().getThumbnail(path);
        const int lanes =
            thumbnail != nullptr ? juce::jlimit(1, 2, thumbnail->getNumChannels()) : 1;
        const float laneH =
            static_cast<float>(waveformArea.getHeight()) / static_cast<float>(lanes);
        g.setColour(waveColour.withMultipliedAlpha(0.3f));
        const auto centreLines = shapeOf(waveformArea);
        for (int lane = 0; lane < lanes; ++lane)
            g.fillRect(static_cast<float>(centreLines.getX()),
                       static_cast<float>(waveformArea.getY()) +
                           laneH * (static_cast<float>(lane) + 0.5f),
                       static_cast<float>(centreLines.getWidth()), 1.0f);

        // Headroom: peaks stop short of the lane edges.
        const auto peaks = waveformArea.reduced(0, juce::jmax(1, waveformArea.getHeight() / 14));
        paintAudioClipDirect(g, clip, peaks, lengthBeats, waveColour);
    }

    g.setColour(deriveTrackSwatch(colour, 0.9f));
    g.drawRect(shapeOf(bounds), 1);

    // Fade overlays (crossfaded edges show the overlap-derived fade, #1499)
    const auto fades = computeEffectiveFades(clip);
    if (fades.fadeInSeconds > 0.0 || fades.fadeOutSeconds > 0.0) {
        // Fades are seconds, drawn at the project tempo.
        const double pps = lengthBeats > 0.0 && isValidBpm(tempo)
                               ? waveformArea.getWidth() / lengthBeats * tempo / 60.0
                               : 0.0;
        if (pps > 0.0)
            paintFadeOverlays(g, clip, fades, waveformArea, pps);
    }
}

bool ClipComponent::previewPlacementBeats(double tempo, double& startBeat,
                                          double& lengthBeats) const {
    const auto* clip = getClipInfo();
    if (clip == nullptr || !isCurrentlyDragging() || isDuplicating_ || !isValidBpm(tempo))
        return false;

    const bool resizing = dragMode_ == DragMode::ResizeLeft || dragMode_ == DragMode::ResizeRight ||
                          dragMode_ == DragMode::StretchLeft ||
                          dragMode_ == DragMode::StretchRight ||
                          dragMode_ == DragMode::CrossfadeIn || dragMode_ == DragMode::CrossfadeOut;

    startBeat = previewStartBeats_;
    lengthBeats =
        (resizing && previewLengthBeats_ > 0.0) ? previewLengthBeats_ : clip->placement.lengthBeats;
    return true;
}

ClipComponent::OverlapDisplay ClipComponent::overlapDisplay(const ClipInfo& clip) const {
    // Mid-drag the model still holds the placement the clip had when the mouse
    // went down, so asking it draws the overlaps the clip used to have: they
    // stay on screen for the whole gesture and only correct themselves on
    // release — a fade hanging off a clip that has already been dragged clear,
    // and one appearing under a clip on its way into the middle of another. The
    // previewed lane answers for where the clips are right now (#2003).
    if (parentPanel_ != nullptr) {
        const auto previewLane = parentPanel_->previewLaneClips(clip.trackId);
        if (!previewLane.empty()) {
            return {computeBothPlayRanges(previewLane, clipId_),
                    computeShowThroughRanges(previewLane, clipId_)};
        }
    }
    return {bothPlayRanges_, showThroughRanges_};
}

ClipComponent::EffectiveFades ClipComponent::computeEffectiveFades(const ClipInfo& clip) const {
    const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;

    // Previewed while a clip in this lane is being dragged, committed
    // otherwise — the same distinction the overlap display makes.
    if (parentPanel_ != nullptr) {
        const auto previewLane = parentPanel_->previewLaneClips(clip.trackId);
        if (!previewLane.empty())
            return ClipManager::effectiveFadesIn(previewLane, clipId_, tempo);
    }
    return ClipManager::getInstance().getEffectiveFades(clipId_, tempo);
}

std::vector<ClipId> ClipComponent::selectedClipsInTimelineOrder() const {
    const auto& selected = SelectionManager::getInstance().getSelectedClips();
    std::vector<ClipId> ordered(selected.begin(), selected.end());

    auto& clipManager = ClipManager::getInstance();
    const auto startBeat = [&clipManager](ClipId id) {
        const auto* clip = clipManager.getClip(id);
        return clip != nullptr ? clip->placement.startBeat : 0.0;
    };
    std::ranges::sort(ordered, {}, startBeat);
    return ordered;
}

ClipId ClipComponent::findCrossfadeNeighbour(bool atStart) const {
    return ClipManager::getInstance().findCrossfadeNeighbour(clipId_, atStart);
}

void ClipComponent::paintClipBody(juce::Graphics& g, juce::Rectangle<int> bounds,
                                  juce::Colour bgColour,
                                  const std::vector<BeatRange>& showThrough) {
    if (showThrough.empty()) {
        g.setColour(bgColour);
        g.fillRoundedRectangle(bounds.toFloat(), CORNER_RADIUS);
        return;
    }

    // This clip is not silencing what it stands on, so its body must not hide
    // it either: those stretches are left translucent and the clip underneath
    // shows through, waveform or notes and all (#2003). This clip's own content
    // is painted over the top afterwards, so both read in the overlap.
    juce::RectangleList<int> solid(bounds);
    for (const auto& range : showThrough) {
        const auto region = coveringRangeBounds(range, bounds);
        if (!region.isEmpty())
            solid.subtract(region);
    }
    for (const auto& part : solid)
        fillClippedRoundedRect(g, bounds, part, bgColour, CORNER_RADIUS);
    for (const auto& range : showThrough) {
        const auto region = coveringRangeBounds(range, bounds);
        if (!region.isEmpty())
            fillClippedRoundedRect(g, bounds, region, bgColour.withAlpha(0.28f), CORNER_RADIUS);
    }
}

void ClipComponent::paintMidiClip(juce::Graphics& g, const ClipInfo& clip,
                                  juce::Rectangle<int> bounds,
                                  const std::vector<BeatRange>& showThrough) {
    if (!bounds.intersects(g.getClipBounds()))
        return;

    // Ghost clips paint a translucent body + dimmed notes (see paintAudioClip).
    const bool ghosted = ClipManager::getInstance().isGhostClip(clipId_);
    const auto colour = displayColour(clip);
    paintClipBody(g, shapeOf(bounds), bodyColour(clip), showThrough);

    auto noteArea = bounds.withTrimmedTop(headerHeight() + 3).withTrimmedBottom(3).reduced(1, 0);
    const auto ink = deriveClipInk(colour);
    paintMidiNotes(g, clip, noteArea, ghosted ? ink.withAlpha(0.5f) : ink);

    g.setColour(deriveTrackSwatch(colour, 0.9f));
    g.drawRect(shapeOf(bounds), 1);
}

void ClipComponent::paintMidiNotes(juce::Graphics& g, const ClipInfo& clip,
                                   juce::Rectangle<int> noteArea, juce::Colour noteColour) {
    // Rendering lives in the shared painter (also used by the panel's drag ghosts); this
    // wrapper supplies the resize-drag preview.
    const auto& offsetSource =
        isDragging_ && dragMode_ == DragMode::ResizeLeft ? resizePreviewClip_ : clip;
    daw::ui::paintClipMidiNotes(g, clip, noteArea, noteColour, displayLengthBeats(clip),
                                offsetSource.midiFold());
}

double ClipComponent::displayLengthBeats(const ClipInfo& clip) const {
    return isDragging_ && previewLengthBeats_ > 0.0 ? previewLengthBeats_
                                                    : clip.placement.lengthBeats;
}

bool ClipComponent::isChordClip(const ClipInfo& clip) {
    const auto* track = TrackManager::getInstance().getTrack(clip.trackId);
    return track != nullptr && track->type == TrackType::Chord;
}

void ClipComponent::paintChordClip(juce::Graphics& g, const ClipInfo& clip,
                                   juce::Rectangle<int> bounds) {
    if (!bounds.intersects(g.getClipBounds()))
        return;

    const bool selected = isSelected_ || SelectionManager::getInstance().isClipSelected(clipId_);

    // Translucent base so the timeline shows through (track-map style) rather
    // than a solid pastel card. Selection makes the clip body read as the track
    // colour while keeping the black selected header separate.
    auto bgColour = deriveTrackSwatch(clip.colour, selected ? 0.24f : 0.16f);
    g.setColour(bgColour);
    g.fillRoundedRectangle(shapeOf(bounds).toFloat(), CORNER_RADIUS);

    auto blockArea = bounds.withTrimmedTop(headerHeight() + 2).withTrimmedBottom(2).reduced(2, 0);
    if (!clip.chordAnnotations.empty() && blockArea.getHeight() > 5 && blockArea.getWidth() > 2) {
        const double beatRange = juce::jmax(1.0, displayLengthBeats(clip));

        g.setFont(FontManager::getInstance().getUIFont(11.0f));
        // The chord blocks (glassy card + spine) take the chord track's colour
        // live, so they stay correct after a track recolour (matches the
        // piano-roll grid notes for chord clips).
        auto blockColour = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
        if (auto* chordTrack = magda::TrackManager::getInstance().getTrack(
                magda::TrackManager::getInstance().getChordTrackId()))
            blockColour = chordTrack->colour;

        // A block cut to the damage keeps its spine, corners and outline outside it (#3768).
        constexpr double kEdgeMargin = 16.0;
        const auto damage = g.getClipBounds();
        const double pixelsPerBeat = blockArea.getWidth() / beatRange;

        auto drawBlock = [&](const juce::String& name, double startBeat, double lengthBeats) {
            const double visibleStart = juce::jmax(0.0, startBeat);
            const double visibleEnd = juce::jmin(beatRange, startBeat + lengthBeats);
            if (visibleEnd - visibleStart <= 0.0)
                return;
            const auto span = daw::ui::visibleSpan(blockArea, visibleStart, visibleEnd, beatRange,
                                                   damage, 2.0, kEdgeMargin);
            if (span.isEmpty())
                return;
            const double blockX = blockArea.getX() + visibleStart * pixelsPerBeat;
            const double blockWidth = (visibleEnd - visibleStart) * pixelsPerBeat;
            juce::Rectangle<float> block(span.getStart(), static_cast<float>(blockArea.getY()),
                                         span.getLength(),
                                         static_cast<float>(blockArea.getHeight()));
            auto inner = block.reduced(1.0f, 0.0f);
            // Glassy translucent block: a soft vertical gradient instead of a
            // flat pastel fill, with a bright top edge and a solid accent spine.
            g.setGradientFill(juce::ColourGradient(blockColour.withAlpha(0.42f), inner.getX(),
                                                   inner.getY(), blockColour.withAlpha(0.14f),
                                                   inner.getX(), inner.getBottom(), false));
            g.fillRoundedRectangle(inner, 2.0f);
            g.setColour(blockColour.withAlpha(0.85f));
            g.fillRect(inner.getX(), inner.getY(), 2.0f, inner.getHeight());  // accent spine
            g.setColour(juce::Colours::white.withAlpha(0.12f));
            g.drawRoundedRectangle(inner, 2.0f, 1.0f);  // subtle glass edge
            // The label box is the text's own width from the block's true start, so it neither
            // depends on the damage nor grows with the zoom.
            const double textWidth =
                juce::GlyphArrangement::getStringWidth(g.getCurrentFont(), name) + 8.0;
            const double labelWidth = std::min(blockWidth, textWidth);
            if (blockWidth > MIN_WIDTH_FOR_NAME && blockX + labelWidth > damage.getX() &&
                blockX < damage.getRight()) {
                const auto label =
                    juce::Rectangle<double>(blockX, block.getY(), labelWidth, block.getHeight());
                g.setColour(juce::Colours::white);
                g.drawText(name, label.toNearestInt().reduced(4, 0),
                           juce::Justification::centredLeft, true);
            }
        };

        // Chords sit on content beats, so they are drawn where the fold plays them, as the
        // notes are.
        forEachPlayedRange(
            clip.midiFold(), beatRange, [&](const MidiFoldPass& pass, double from, double to) {
                for (const auto& chord : clip.chordAnnotations) {
                    const double start = juce::jmax(chord.beatPosition, from);
                    const double end = juce::jmin(chord.beatPosition + chord.lengthBeats, to);
                    if (start < end)
                        drawBlock(chord.chordName, pass.timelineOfContentZero + start, end - start);
                }
            });
    }

    g.setColour(deriveTrackSwatch(clip.colour, 0.45f));
    g.drawRoundedRectangle(shapeOf(bounds).toFloat(), CORNER_RADIUS, 1.0f);
}

juce::Colour ClipComponent::displayColour(const ClipInfo& clip) const {
    // A disabled clip (#1736) loses its colour, header and all.
    return clip.enabled ? clip.colour : juce::Colour(0xFF707070);
}

bool ClipComponent::isShownSelected() const {
    return isSelected_ || SelectionManager::getInstance().isClipSelected(clipId_);
}

juce::Colour ClipComponent::bodyColour(const ClipInfo& clip) const {
    auto colour = deriveClipTint(displayColour(clip));
    if (isShownSelected())
        colour = colour.brighter(0.3f);
    if (ClipManager::getInstance().isGhostClip(clipId_))
        colour = colour.withAlpha(0.55f);
    return colour;
}

void ClipComponent::paintSelectionOutline(juce::Graphics& g, juce::Rectangle<int> bounds) {
    g.setColour(ActiveTheme::getTextColour());
    g.drawRect(bounds.toFloat().reduced(0.75f), 1.5f);
}

namespace {

enum class StatusGlyph { BeatMode, Warp, Reverse };

/** @brief A header status mark (beat mode, warp, reverse), drawn into @p box. */
void paintStatusGlyph(juce::Graphics& g, juce::Rectangle<float> box, StatusGlyph glyph) {
    const auto b = box.withSizeKeepingCentre(9.0f, 9.0f);
    const juce::PathStrokeType stroke(1.2f, juce::PathStrokeType::curved,
                                      juce::PathStrokeType::rounded);
    juce::Path p;
    switch (glyph) {
        case StatusGlyph::BeatMode:
            g.setFont(FontManager::getInstance().getUIFont(12.0f));
            g.drawText(juce::CharPointer_UTF8("\xe2\x99\xa9"), box, juce::Justification::centred,
                       false);
            return;
        case StatusGlyph::Warp:
            p.startNewSubPath(b.getX(), b.getBottom());
            p.lineTo(b.getX() + b.getWidth() * 0.4f, b.getY());
            p.lineTo(b.getX() + b.getWidth() * 0.6f, b.getBottom());
            p.lineTo(b.getRight(), b.getY());
            g.strokePath(p, stroke);
            return;
        case StatusGlyph::Reverse:
            p.startNewSubPath(b.getRight(), b.getCentreY());
            p.lineTo(b.getX(), b.getCentreY());
            p.startNewSubPath(b.getX() + 3.5f, b.getCentreY() - 3.5f);
            p.lineTo(b.getX(), b.getCentreY());
            p.lineTo(b.getX() + 3.5f, b.getCentreY() + 3.5f);
            g.strokePath(p, stroke);
            return;
    }
}

}  // namespace

void ClipComponent::paintClipHeader(juce::Graphics& g, const ClipInfo& clip,
                                    juce::Rectangle<int> bounds) {
    // Compact lanes have no header bar: the name and marks sit on the body.
    const bool compact = headerHeight() == 0;
    auto headerArea = bounds.removeFromTop(HEADER_HEIGHT);
    if (!headerArea.withBottom(headerArea.getBottom() + 2).intersects(g.getClipBounds()))
        return;

    const auto colour = displayColour(clip);
    // Full bar fades the header up into the clip colour, so the fade holds at any zoom; Spine
    // keeps it flat (#3307).
    const bool fullBar = Config::getInstance().getTrackColourStyle() == "full";
    if (!compact) {
        // 2px past its bottom, where the body's content area starts.
        const auto fill = shapeOf(headerArea.withBottom(headerArea.getBottom() + 2));
        if (fullBar)
            g.setGradientFill(deriveTrackHeadGradient(colour, 0.0f, fill.toFloat().getBottomLeft(),
                                                      fill.toFloat().getTopLeft()));
        else
            g.setColour(deriveTrackSwatch(colour));
        g.fillRect(fill);
    }
    const auto headerForeground =
        compact ? ActiveTheme::getTextColour()
                : (fullBar ? trackHeadNameColour() : juce::Colours::white).withAlpha(0.92f);

    // Ghost clips (link-group members) show a link glyph at the left of the
    // header and an italicised name.
    const bool ghosted = ClipManager::getInstance().isGhostClip(clipId_);
    if (ghosted && headerArea.getWidth() > HEADER_HEIGHT + 4) {
        auto iconArea = headerArea.removeFromLeft(HEADER_HEIGHT).reduced(3);
        if (iconArea.intersects(g.getClipBounds())) {
            static const auto linkIcon = juce::Drawable::createFromImageData(
                BinaryData::link_flat_svg, BinaryData::link_flat_svgSize);
            if (linkIcon) {
                auto themedIcon = linkIcon->createCopy();
                themedIcon->replaceColour(juce::Colour(0xFFB3B3B3), headerForeground);
                ActiveTheme::applyToSvgIcon(*themedIcon);
                themedIcon->drawWithin(g, iconArea.toFloat(), juce::RectanglePlacement::centred,
                                       1.0f);
            }
        }
    }

    // Chord clips show the chord glyph at the left of the header.
    if (isChordClip(clip) && headerArea.getWidth() > HEADER_HEIGHT + 4) {
        auto iconArea = headerArea.removeFromLeft(HEADER_HEIGHT).reduced(3);
        if (iconArea.intersects(g.getClipBounds())) {
            static const auto chordIcon = juce::Drawable::createFromImageData(
                BinaryData::iconchordboldm_svg, BinaryData::iconchordboldm_svgSize);
            if (chordIcon) {
                auto themedIcon = chordIcon->createCopy();
                themedIcon->replaceColour(juce::Colour(0xFFB3B3B3), headerForeground);
                ActiveTheme::applyToSvgIcon(*themedIcon);
                themedIcon->drawWithin(g, iconArea.toFloat(), juce::RectanglePlacement::centred,
                                       1.0f);
            }
        }
    }

    // Played by an ARA plugin on the track (#1579): its initial, as the inspector shows it.
    if (const auto ara = magda::araPluginForClip(clip.id);
        ara.has_value() && headerArea.getWidth() > HEADER_HEIGHT + 4) {
        const auto chipArea = headerArea.removeFromLeft(HEADER_HEIGHT).reduced(2, 3);
        if (chipArea.intersects(g.getClipBounds())) {
            g.setColour(headerForeground.withAlpha(0.22f));
            g.fillRoundedRectangle(chipArea.toFloat(), 2.0f);
            g.setColour(headerForeground);
            g.setFont(FontManager::getInstance().getUIFont(9.5f).boldened());
            g.drawText(ara->substring(0, 1).toUpperCase(), chipArea, juce::Justification::centred,
                       false);
        }
    }

    // Status marks at the right, outermost first: reverse, warp, beat mode.
    std::vector<StatusGlyph> marks;
    if (clip.isAudio() && audioEventRef(clip).reversed)
        marks.push_back(StatusGlyph::Reverse);
    if (clip.isAudio() && audioEventRef(clip).warpEnabled)
        marks.push_back(StatusGlyph::Warp);
    if (clip.isAudio() && audioEventRef(clip).autoTempo)
        marks.push_back(StatusGlyph::BeatMode);
    constexpr int markW = 13;
    if (headerArea.getWidth() > MIN_WIDTH_FOR_NAME + markW * static_cast<int>(marks.size())) {
        headerArea.removeFromRight(3);
        if (!compact && fullBar && !marks.empty()) {
            // On the colour end of the fade, white marks sit in a dark socket (#3307).
            const int width = markW * static_cast<int>(marks.size());
            g.setColour(headMarkSocket());
            g.fillRoundedRectangle(
                headerArea.withLeft(headerArea.getRight() - width).toFloat().reduced(0.0f, 2.0f),
                3.0f);
        }
        const auto markInk = compact ? headerForeground : juce::Colours::white.withAlpha(0.92f);
        g.setColour(markInk.withMultipliedAlpha(0.85f));
        for (auto mark : marks)
            paintStatusGlyph(g, headerArea.removeFromRight(markW).toFloat(), mark);
    }

    // Clip name (italic for ghost clips, with the instance index appended —
    // group members share their name, the #index tells them apart)
    if (bounds.getWidth() > MIN_WIDTH_FOR_NAME) {
        auto nameArea = headerArea.withWidth(juce::jmin(headerArea.getWidth(), 300)).reduced(4, 0);
        // expanded: the full-bar socket reaches 3 px past the name on each side.
        if (nameArea.expanded(3, 0).intersects(g.getClipBounds())) {
            auto nameFont = FontManager::getInstance().getUIFont(10.5f);
            g.setFont(ghosted ? nameFont.italicised() : nameFont);
            auto displayName = clip.name;
            if (ghosted) {
                const int groupIndex = ClipManager::getInstance().getLinkGroupIndex(clipId_);
                if (groupIndex > 0)
                    displayName += " #" + juce::String(groupIndex);
            }
            if (compact) {
                // A shadow keeps the name readable over the waveform.
                g.setColour(deriveClipTint(colour).withAlpha(0.9f));
                g.drawText(displayName, nameArea.translated(1, 1), juce::Justification::centredLeft,
                           true);
            }
            if (!compact && fullBar) {
                // The name sits in a dark socket, as the marks do, so it reads on any colour.
                const auto textWidth =
                    juce::GlyphArrangement::getStringWidthInt(g.getCurrentFont(), displayName);
                g.setColour(headMarkSocket());
                g.fillRoundedRectangle(
                    nameArea.withWidth(juce::jmin(nameArea.getWidth(), textWidth))
                        .expanded(3, 0)
                        .toFloat()
                        .reduced(0.0f, 2.0f),
                    3.0f);
                g.setColour(juce::Colours::white.withAlpha(0.92f));
            } else {
                g.setColour(headerForeground);
            }
            g.drawText(displayName, nameArea, juce::Justification::centredLeft, true);
        }
    }
}

void ClipComponent::paintResizeHandles(juce::Graphics& g, juce::Rectangle<int> bounds) {
    auto handleColour = juce::Colours::white.withAlpha(0.5f);

    // Left handle
    auto leftHandle = bounds.removeFromLeft(RESIZE_HANDLE_WIDTH);
    if (hoverLeftEdge_) {
        g.setColour(handleColour);
        g.fillRect(leftHandle);
    }

    // Right handle
    auto rightHandle = bounds.removeFromRight(RESIZE_HANDLE_WIDTH);
    if (hoverRightEdge_) {
        g.setColour(handleColour);
        g.fillRect(rightHandle);
    }
}

void ClipComponent::paintFadeOverlays(juce::Graphics& g, const ClipInfo& clip,
                                      const EffectiveFades& fades,
                                      juce::Rectangle<int> waveformArea, double pixelsPerSecond) {
    constexpr int NUM_STEPS = 32;
    auto areaTop = static_cast<float>(waveformArea.getY());
    auto areaBottom = static_cast<float>(waveformArea.getBottom());
    float areaHeight = areaBottom - areaTop;
    auto areaLeft = static_cast<float>(waveformArea.getX());
    auto areaRight = static_cast<float>(waveformArea.getRight());

    // The counterpart curve of a crossfade (the other clip's fade across the
    // same overlap) — drawn by both components of the pair so the X reads the
    // same whichever one is on top. Only when the other clip crossfades too:
    // with AUTO-XFADE on one side there is no X, just this clip's fade over a
    // neighbour that plays flat through it (#2003).
    auto strokeCounterpartCurve = [&](float regionStartPx, float regionWidthPx, FadeCurve type,
                                      bool descending) {
        juce::Path curve;
        for (int i = 0; i <= NUM_STEPS; ++i) {
            float alpha = static_cast<float>(i) / static_cast<float>(NUM_STEPS);
            float gain = computeFadeGain(descending ? 1.0f - alpha : alpha, type);
            float x = regionStartPx + alpha * regionWidthPx;
            float y = areaTop + (1.0f - gain) * areaHeight;
            if (i == 0)
                curve.startNewSubPath(x, y);
            else
                curve.lineTo(x, y);
        }
        g.setColour(juce::Colours::white.withAlpha(0.35f));
        g.strokePath(curve, juce::PathStrokeType(1.5f));
    };

    // Fade-in overlay
    if (fades.fadeInSeconds > 0.0) {
        float fadeInPx = juce::jmin(static_cast<float>(fades.fadeInSeconds * pixelsPerSecond),
                                    static_cast<float>(waveformArea.getWidth()));
        if (fadeInPx > 1.0f) {
            // Build overlay path: darkens area above the fade curve
            juce::Path overlay;
            overlay.startNewSubPath(areaLeft, areaTop);
            overlay.lineTo(areaLeft + fadeInPx, areaTop);

            // Trace the fade curve from right to left (gain 1→0)
            for (int i = NUM_STEPS; i >= 0; --i) {
                float alpha = static_cast<float>(i) / static_cast<float>(NUM_STEPS);
                float gain =
                    computeFadeGain(alpha, static_cast<FadeCurve>(audioEventRef(clip).fadeInType));
                float x = areaLeft + alpha * fadeInPx;
                float y = areaTop + (1.0f - gain) * areaHeight;
                overlay.lineTo(x, y);
            }
            overlay.closeSubPath();

            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillPath(overlay);

            // Stroke the fade curve line
            juce::Path curveLine;
            for (int i = 0; i <= NUM_STEPS; ++i) {
                float alpha = static_cast<float>(i) / static_cast<float>(NUM_STEPS);
                float gain =
                    computeFadeGain(alpha, static_cast<FadeCurve>(audioEventRef(clip).fadeInType));
                float x = areaLeft + alpha * fadeInPx;
                float y = areaTop + (1.0f - gain) * areaHeight;
                if (i == 0)
                    curveLine.startNewSubPath(x, y);
                else
                    curveLine.lineTo(x, y);
            }
            g.setColour(juce::Colours::white.withAlpha(0.6f));
            g.strokePath(curveLine, juce::PathStrokeType(1.5f));

            // Crossfade: overlay the previous clip's fade-out curve (the X)
            if (fades.xfIn) {
                const auto* other = ClipManager::getInstance().getClip(fades.xfIn->leftClipId);
                if (other != nullptr && other->autoCrossfade)
                    strokeCounterpartCurve(
                        areaLeft, fadeInPx,
                        static_cast<FadeCurve>(audioEventRef(*other).fadeOutType), true);
            }
        }
    }

    // Fade-out overlay
    if (fades.fadeOutSeconds > 0.0) {
        float fadeOutPx = juce::jmin(static_cast<float>(fades.fadeOutSeconds * pixelsPerSecond),
                                     static_cast<float>(waveformArea.getWidth()));
        if (fadeOutPx > 1.0f) {
            float fadeStart = areaRight - fadeOutPx;

            // Build overlay path: darkens area above the fade curve
            juce::Path overlay;
            overlay.startNewSubPath(fadeStart, areaTop);
            overlay.lineTo(areaRight, areaTop);
            // Right edge down to bottom (gain = 0 at right edge)
            overlay.lineTo(areaRight, areaBottom);

            // Trace the fade curve from right to left (gain 0→1)
            for (int i = NUM_STEPS; i >= 0; --i) {
                float alpha = static_cast<float>(i) / static_cast<float>(NUM_STEPS);
                // alpha=0 at fadeStart (gain=1), alpha=1 at areaRight (gain=0)
                float gain = computeFadeGain(
                    1.0f - alpha, static_cast<FadeCurve>(audioEventRef(clip).fadeOutType));
                float x = fadeStart + alpha * fadeOutPx;
                float y = areaTop + (1.0f - gain) * areaHeight;
                overlay.lineTo(x, y);
            }
            overlay.closeSubPath();

            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillPath(overlay);

            // Stroke the fade curve line
            juce::Path curveLine;
            for (int i = 0; i <= NUM_STEPS; ++i) {
                float alpha = static_cast<float>(i) / static_cast<float>(NUM_STEPS);
                float gain = computeFadeGain(
                    1.0f - alpha, static_cast<FadeCurve>(audioEventRef(clip).fadeOutType));
                float x = fadeStart + alpha * fadeOutPx;
                float y = areaTop + (1.0f - gain) * areaHeight;
                if (i == 0)
                    curveLine.startNewSubPath(x, y);
                else
                    curveLine.lineTo(x, y);
            }
            g.setColour(juce::Colours::white.withAlpha(0.6f));
            g.strokePath(curveLine, juce::PathStrokeType(1.5f));

            // Crossfade: overlay the next clip's fade-in curve (the X)
            if (fades.xfOut) {
                const auto* other = ClipManager::getInstance().getClip(fades.xfOut->rightClipId);
                if (other != nullptr && other->autoCrossfade)
                    strokeCounterpartCurve(fadeStart, fadeOutPx,
                                           static_cast<FadeCurve>(audioEventRef(*other).fadeInType),
                                           false);
            }
        }
    }
}

void ClipComponent::paintFadeHandles(juce::Graphics& g, const ClipInfo& clip,
                                     juce::Rectangle<int> bounds) {
    auto waveformArea =
        bounds.reduced(2, 0).withTrimmedTop(headerHeight() + 2).withTrimmedBottom(2);
    if (waveformArea.getWidth() <= 0 || waveformArea.getHeight() <= 0)
        return;

    const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
    double clipDisplayLength = clip.getTimelineLength(tempo);
    double pixelsPerSecond = (clipDisplayLength > 0.0)
                                 ? static_cast<double>(waveformArea.getWidth()) / clipDisplayLength
                                 : 0.0;
    if (pixelsPerSecond <= 0.0)
        return;

    auto hs = static_cast<float>(FADE_HANDLE_SIZE);
    float half = hs * 0.5f;
    auto waveTop = static_cast<float>(waveformArea.getY());

    auto handleColour = ActiveTheme::getColour(ActiveTheme::ACCENT_ATTENTION);
    const auto fades = computeEffectiveFades(clip);

    // Fade-in handle: only visible on hover
    if (hoverFadeIn_) {
        auto fadeInPx = static_cast<float>(fades.fadeInSeconds * pixelsPerSecond);
        float cx = static_cast<float>(waveformArea.getX()) + fadeInPx;
        g.setColour(handleColour);
        g.fillRect(cx - half, waveTop, hs, hs);
    }

    // Fade-out handle: only visible on hover
    if (hoverFadeOut_) {
        auto fadeOutPx = static_cast<float>(fades.fadeOutSeconds * pixelsPerSecond);
        float cx = static_cast<float>(waveformArea.getRight()) - fadeOutPx;
        g.setColour(handleColour);
        g.fillRect(cx - half, waveTop, hs, hs);
    }
}

void ClipComponent::paintVolumeLine(juce::Graphics& g, const ClipInfo& clip,
                                    juce::Rectangle<int> waveformArea) {
    if (waveformArea.getWidth() <= 0 || waveformArea.getHeight() <= 0)
        return;

    float gainLinear = juce::Decibels::decibelsToGain(clip.volumeDB);
    gainLinear = juce::jlimit(0.0f, 1.0f, gainLinear);

    // Y position: top = 0 dB (unity/full), bottom = -inf (silence)
    float lineY = static_cast<float>(waveformArea.getY()) +
                  (1.0f - gainLinear) * static_cast<float>(waveformArea.getHeight());

    // Draw the gain line
    auto lineColour = juce::Colours::white.withAlpha(
        hoverVolumeHandle_ || dragMode_ == DragMode::VolumeDrag ? 0.8f : 0.4f);
    g.setColour(lineColour);
    auto visibleWaveformArea = waveformArea.getIntersection(g.getClipBounds());
    if (visibleWaveformArea.isEmpty())
        return;
    g.drawHorizontalLine(static_cast<int>(lineY), static_cast<float>(visibleWaveformArea.getX()),
                         static_cast<float>(visibleWaveformArea.getRight()));

    // Show dB text during drag. Compact clips draw their name over the waveform, so they show none.
    if (dragMode_ == DragMode::VolumeDrag && headerHeight() > 0) {
        juce::String dbText;
        if (volumeDragAdjustsGain_)
            dbText = "Gain +" + juce::String(clip.gainDB, 1) + " dB";
        else if (clip.volumeDB <= -100.0f)
            dbText = "-inf dB";
        else
            dbText = juce::String(clip.volumeDB, 1) + " dB";
        // At the right, above the line or else below it, clear of the header and the handle;
        // not drawn where it fits neither way.
        const auto font = FontManager::getInstance().getUIFont(10.0f);
        const int textWidth = juce::GlyphArrangement::getStringWidthInt(font, dbText) + 2;
        constexpr int textHeight = 14;
        const auto handle =
            interaction::clipVolumeHandleBounds(makeHitSnapshot()).getSmallestIntegerContainer();
        const int line = static_cast<int>(lineY);
        for (const int top : {line - textHeight, line + 1}) {
            const juce::Rectangle<int> box(waveformArea.getRight() - 4 - textWidth, top, textWidth,
                                           textHeight);
            if (waveformArea.contains(box) && !box.intersects(handle)) {
                g.setColour(juce::Colours::white);
                g.setFont(font);
                g.drawText(dbText, box, juce::Justification::centredRight);
                break;
            }
        }
    }
}

void ClipComponent::commitGainDrag() {
    auto& cm = ClipManager::getInstance();
    std::vector<std::pair<ClipId, float>> finalGains;
    const auto restore = [&](ClipId cid, const ClipInfo& before) {
        if (auto* c = cm.getClip(cid)) {
            finalGains.emplace_back(cid, c->gainDB);
            c->gainDB = before.gainDB;
        }
    };
    restore(clipId_, dragStartClipSnapshot_);
    for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_)
        restore(cid, snap);
    dragStartSelectedFadeSnapshots_.clear();

    // Always a compound: gain commands merge with the one before them, which would fold
    // two separate drags into one undo step.
    auto& undo = UndoManager::getInstance();
    undo.beginCompoundOperation("Adjust Gain");
    for (const auto& [cid, db] : finalGains)
        undo.executeCommand(std::make_unique<SetClipGainDBCommand>(cid, db));
    undo.endCompoundOperation();
}

void ClipComponent::paintVolumeHandle(juce::Graphics& g) {
    const auto handle = interaction::clipVolumeHandleBounds(makeHitSnapshot());
    if (handle.isEmpty())
        return;
    const bool dragging = dragMode_ == DragMode::VolumeDrag;
    const bool active = hoverVolumeHandle_ || dragging;
    g.setColour(juce::Colours::white.withAlpha(active ? 0.9f : 0.6f));

    // A diamond while Shift would make the drag change gain instead of volume.
    const bool gain = dragging
                          ? volumeDragAdjustsGain_
                          : mouseIsOver_ && juce::ModifierKeys::getCurrentModifiers().isShiftDown();
    if (!gain) {
        g.fillRect(handle);
        return;
    }
    const auto d = handle.expanded(1.0f);
    juce::Path diamond;
    diamond.startNewSubPath(d.getCentreX(), d.getY());
    diamond.lineTo(d.getRight(), d.getCentreY());
    diamond.lineTo(d.getCentreX(), d.getBottom());
    diamond.lineTo(d.getX(), d.getCentreY());
    diamond.closeSubPath();
    g.fillPath(diamond);
}

void ClipComponent::repaintVolumeHandle() {
    if (isSelected_)
        repaint(interaction::clipVolumeHandleBounds(makeHitSnapshot())
                    .expanded(2.0f)
                    .getSmallestIntegerContainer());
}

void ClipComponent::resized() {
    // Clip bounds are set by parent; the envelope follows them.
    syncGainEnvelope();
}

void ClipComponent::syncGainEnvelope() {
    const auto* clip = getClipInfo();
    const auto shown = clip != nullptr && clip->isAudio() && clip->gainEnvelopeShown &&
                       !magda::araPluginForClip(clip->id).has_value();
    if (!shown) {
        gainEnvelope_.reset();
        return;
    }

    if (!gainEnvelope_) {
        ClipEnvelopeOverlay::Hooks hooks;
        // Trims and fade handles stay the clip's; with Move or Range, all of it does.
        hooks.clipKeepsPress = [this](juce::Point<int> p) {
            return TrackContentPanel::zoneMode() != interaction::ZoneMode::Split ||
                   isOnLeftEdge(p.x) || isOnRightEdge(p.x) ||
                   (isSelected_ && (isOnFadeInHandle(p.x, p.y) || isOnFadeOutHandle(p.x, p.y)));
        };
        hooks.pressed = [this] {
            if (!SelectionManager::getInstance().isClipSelected(clipId_))
                SelectionManager::getInstance().selectClip(clipId_);
        };
        hooks.showContextMenu = [this] { showContextMenu(); };
        gainEnvelope_ =
            std::make_unique<ClipEnvelopeOverlay>(clipId_, *this, parentPanel_, std::move(hooks));
    }

    // The waveform's own area (paintAudioClip).
    gainEnvelope_->layout(shapeOf(
        extentBounds().reduced(2, 0).withTrimmedTop(headerHeight() + 2).withTrimmedBottom(2)));
}

bool ClipComponent::hitTest(int x, int y) {
    if (x < 0 || x >= getWidth() || y < 0 || y >= getHeight())
        return false;

    // Slice, Glue and Erase belong to the panel, which also sweeps the Erase across clips.
    const auto tool = EditToolState::arrangement().getTool();
    if ((tool == EditTool::Slice || tool == EditTool::Glue || tool == EditTool::Erase) &&
        !juce::ModifierKeys::getCurrentModifiers().isPopupMenu())
        return false;

    // Selection edges remain draggable across the lane. Inside the selection,
    // only the lower time-selection zone passes through to the panel; the upper
    // zone must still be able to start an ordinary clip drag after a trim. The
    // copy-drag modifier passes through anywhere inside the selection, so it
    // copies the selected slice rather than this whole clip (#3308).
    if (parentPanel_ != nullptr) {
        const auto mods = juce::ModifierKeys::getCurrentModifiers();
        // The Range tool has no edges: a copy drag anywhere in the selection copies the selection.
        if (TrackContentPanel::zoneMode() == interaction::ZoneMode::Range)
            return mods.isPopupMenu() ||
                   !magda::GestureRouter::getInstance().isDuplicateOnDrag(
                       magda::GestureContext::Arrangement, mods) ||
                   !parentPanel_->pointInTimeSelection(getX() + x, getY() + y);
        if (!mods.isPopupMenu() && !isOnLeftEdge(x) && !isOnRightEdge(x)) {
            const bool plain = !mods.isAnyModifierKeyDown();
            const bool copyDrag = magda::GestureRouter::getInstance().isDuplicateOnDrag(
                magda::GestureContext::Arrangement, mods);
            const int panelX = getX() + x;
            const int panelY = getY() + y;
            if (parentPanel_->pointOnTimeSelectionEdge(panelX, panelY))
                return !plain;
            if (parentPanel_->pointInTimeSelection(panelX, panelY) &&
                (copyDrag || (plain && !parentPanel_->pointInUpperTrackZone(panelY))))
                return false;
        }
    }

    return true;
}

// ============================================================================
// Mouse Handling
// ============================================================================

void ClipComponent::captureMultiResizeSnapshots() {
    dragStartSelectedClipSnapshots_.clear();

    const auto& selected = SelectionManager::getInstance().getSelectedClips();
    if (selected.size() <= 1 || selected.count(clipId_) == 0)
        return;

    auto& cm = ClipManager::getInstance();
    for (auto cid : selected) {
        if (cid == clipId_)
            continue;
        if (const auto* c = cm.getClip(cid))
            dragStartSelectedClipSnapshots_[cid] = *c;
    }
}

void ClipComponent::mouseDown(const juce::MouseEvent& e) {
    snapBypass_.press(e.mods);
    const auto* clip = getClipInfo();
    if (!clip) {
        return;
    }

    // Check if track is frozen
    auto* trackInfoForFreeze = TrackManager::getInstance().getTrack(clip->trackId);
    bool isFrozen = trackInfoForFreeze && trackInfoForFreeze->frozen;

    // Ensure parent panel has keyboard focus so shortcuts work
    if (parentPanel_) {
        parentPanel_->grabKeyboardFocus();
    }

    auto& selectionManager = SelectionManager::getInstance();
    bool isAlreadySelected = selectionManager.isClipSelected(clipId_);

    const bool isModifiedSelectionClick = magda::isToggleSelectClick(e.mods) && !e.mods.isAltDown();
    const bool isBladeClick = e.mods.isAltDown() && e.mods.isCommandDown() && !e.mods.isShiftDown();
    const bool isEraseClick = e.mods.isShiftDown() && e.mods.isCtrlDown();

    // The Range tool edits nothing, so it works on a frozen track too.
    const bool plainPress = !e.mods.isAltDown() && !e.mods.isCommandDown() &&
                            !e.mods.isCtrlDown() && !e.mods.isShiftDown() && !e.mods.isPopupMenu();
    const auto forwardToPanel = [this, &e] {
        dragMode_ = DragMode::None;
        forwardingToPanel_ = true;
        parentPanel_->forwardLowerZoneMouseDown(e.getEventRelativeTo(parentPanel_));
    };
    if (plainPress && parentPanel_ != nullptr &&
        TrackContentPanel::zoneMode() == interaction::ZoneMode::Range) {
        forwardToPanel();
        return;
    }

    // Frozen tracks: allow selection (so piano roll shows content) but block editing
    if (isFrozen && (!e.mods.isPopupMenu() || isModifiedSelectionClick)) {
        // Still allow click-to-select and modifier-click toggle
        if (isModifiedSelectionClick) {
            selectionManager.toggleClipSelection(clipId_);
        } else if (magda::isRangeSelectClick(e.mods)) {
            selectionManager.extendSelectionTo(clipId_);
        } else {
            selectionManager.selectClip(clipId_);
        }
        isSelected_ = selectionManager.isClipSelected(clipId_);
        focusEditorTab(clipId_);
        dragMode_ = DragMode::None;
        repaint();
        return;
    }

    // The volume handle takes the press the cursor shows (#1719): only on a clip already
    // selected, and ahead of the lower-half time selection.
    const auto pressed = interaction::clipHit(e.x, e.y, makeHitSnapshot());
    const bool onVolumeHandle = pressed.zone == interaction::ClipZone::Volume;
    const bool gainOnHandle = onVolumeHandle && e.mods.isShiftDown() && !e.mods.isAltDown() &&
                              !e.mods.isCommandDown() && !e.mods.isCtrlDown();

    // Lower half of the clip body is a time-selection zone, just like empty lane
    // space: forward a plain click there to the panel so it draws an I-beam time
    // selection instead of grabbing/moving the clip. (Grabbing an *existing*
    // selection is handled earlier by hitTest making this component transparent,
    // so the panel owns that drag directly.) Edges keep resize priority, and the
    // clip-op modifiers (select/copy/blade/erase/context) are handled elsewhere.
    const bool plainLowerZoneClick =
        parentPanel_ != nullptr && !onVolumeHandle && pressed.lowerHalf && plainPress;
    if (plainLowerZoneClick) {
        forwardToPanel();
        return;
    }

    // Shift+Ctrl-click acts as an eraser for the clip under the cursor. If the
    // clicked clip is part of a multi-selection, erase the selected group.
    if (isEraseClick) {
        std::vector<ClipId> clipIds;
        const auto& selected = selectionManager.getSelectedClips();
        if (selected.count(clipId_) && selected.size() > 1) {
            clipIds.assign(selected.begin(), selected.end());
        } else {
            clipIds.push_back(clipId_);
        }

        dragMode_ = DragMode::None;
        juce::MessageManager::callAsync([clipIds = std::move(clipIds)]() {
            if (clipIds.size() > 1)
                UndoManager::getInstance().beginCompoundOperation("Delete Clips");

            for (auto id : clipIds) {
                UndoManager::getInstance().executeCommand(std::make_unique<DeleteClipCommand>(id));
            }

            if (clipIds.size() > 1)
                UndoManager::getInstance().endCompoundOperation();

            SelectionManager::getInstance().clearSelection();
        });
        return;
    }

    // Shift+edge = stretch (falls through to drag setup); Shift+body = range
    // select from the anchor, applied immediately. Dragging afterwards moves
    // the selected range via the multi-drag path.
    bool didRangeSelect = false;
    // Cmd-click toggles the selection on release; dragged, it moves and keeps overlaps (#3664).
    pendingSelectionToggle_ = isModifiedSelectionClick;
    pendingCopyDragAction_ = false;
    pendingCopyDragIsGhost_ = false;
    if (magda::GestureRouter::getInstance().isDuplicateAsGhostOnDrag(
            magda::GestureContext::Arrangement, e.mods)) {
        // Ghost-copy modifier (default Alt+Shift): checked before the Shift
        // branch, which would otherwise swallow the combination. The copy
        // joins the source's link group and mirrors its content.
        pendingCopyDragAction_ = true;
        pendingCopyDragIsGhost_ = true;
    } else if (e.mods.isShiftDown()) {
        if (magda::isRangeSelectClick(e.mods) && !gainOnHandle) {
            selectionManager.extendSelectionTo(clipId_);
            didRangeSelect = true;
            isSelected_ = selectionManager.isClipSelected(clipId_);
            if (isSelected_) {
                focusEditorTab(clipId_);
            }
        }
    } else if (magda::GestureRouter::getInstance().isDuplicateOnDrag(
                   magda::GestureContext::Arrangement, e.mods)) {
        // Copy-drag modifier on the body (default Alt, customisable in
        // Preferences → Gestures): copy on drag, edit cursor on click — both
        // resolve later, so the selection stays untouched for now.
        pendingCopyDragAction_ = true;
    }

    // Handle Cmd+Alt+click for blade/split (click-only gesture, no drag)
    if (isBladeClick) {
        // Calculate split time from click position
        if (parentPanel_) {
            auto parentPos = e.getEventRelativeTo(parentPanel_).getPosition();
            double splitBeat = parentPanel_->pixelToBeats(parentPos.x);

            if (snapBeatsToGrid)
                splitBeat = snapBeatsToGrid(splitBeat);

            if (splitBeat > clip->placement.startBeat && splitBeat < clip->placement.endBeat()) {
                if (onClipSplit) {
                    onClipSplit(clipId_, splitBeat);
                }
            }
        }
        dragMode_ = DragMode::None;
        return;
    }

    // If clicking on a clip that's already part of a multi-selection,
    // keep the selection and prepare for potential multi-drag
    size_t selectedCount = selectionManager.getSelectedClipCount();

    if (pendingCopyDragAction_ || pendingSelectionToggle_) {
        // Selection deferred: a drag start decides it, a plain release copies or toggles
    } else if (didRangeSelect) {
        isSelected_ = selectionManager.isClipSelected(clipId_);
    } else if (isAlreadySelected && selectedCount > 1) {
        isSelected_ = true;
        shouldDeselectOnMouseUp_ = true;
    } else {
        selectionManager.selectClip(clipId_);
        isSelected_ = true;

        // Notify parent to update piano roll
        if (onClipSelected) {
            onClipSelected(clipId_);
        }
    }

    // Store drag start info - use parent's coordinate space so position
    // is stable when we move the component via setBounds()
    if (parentPanel_) {
        dragStartPos_ = e.getEventRelativeTo(parentPanel_).getPosition();
        dragStartScrollX_ = parentPanel_->getScrollX();
    } else {
        dragStartPos_ = e.getPosition();
    }
    dragStartBoundsPos_ = getBounds().getPosition();
    dragStartLength_ = clip->getTimelineLength(parentPanel_ ? parentPanel_->getTempo() : 120.0);
    dragStartBeats_ = clip->placement.startBeat;
    dragStartTrackId_ = clip->trackId;

    // Which lanes this drag may land on (#2179), worked out once here rather
    // than per frame. A multi-clip drag replaces it in startMultiClipDrag with
    // the whole selection's answer; this covers the single-clip case, which is
    // the panel's only way to know a drag has begun.
    if (parentPanel_)
        parentPanel_->beginClipDragTargets({clipId_}, clipId_);

    // Cache file duration for resize clamping
    dragStartFileDuration_ = 0.0;
    if (clip->isAudio() && magda::audioEventRef(*clip).sourceFilePath().isNotEmpty()) {
        auto* thumbnail = AudioThumbnailManager::getInstance().getThumbnail(
            magda::audioEventRef(*clip).sourceFilePath());
        if (thumbnail)
            dragStartFileDuration_ = thumbnail->getTotalLength();
    }

    // Initialize preview state
    previewLengthBeats_ = clip->placement.lengthBeats;
    previewStartBeats_ = dragStartBeats_;
    isDragging_ = false;

    // Determine drag mode based on click position
    // Fade handles take priority over resize edges (they check y-range, edges don't), but only
    // on a clip selected before this press: an unselected clip shows none (#3869).
    if (isAlreadySelected && pressed.onFadeIn) {
        if (e.mods.isShiftDown()) {
            // Shift+click: cycle fade-in type (1→2→3→4→1)
            int newType = (magda::audioEventRef(*clip).fadeInType % 4) + 1;
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetClipFadeInTypeCommand>(clipId_, newType));
            dragMode_ = DragMode::None;
            repaint();
            return;
        }
        // Crossfaded start edge: the handle drives the overlap with the
        // previous clip (moves its end) instead of this clip's own fade-in.
        if (auto xfIn = computeEffectiveFades(*clip).xfIn) {
            if (const auto* other = ClipManager::getInstance().getClip(xfIn->leftClipId)) {
                dragMode_ = DragMode::CrossfadeIn;
                crossfadeDragPair_ = *xfIn;
                dragStartClipSnapshot_ = *clip;
                crossfadeOtherSnapshot_ = *other;
                repaint();
                return;
            }
        }
        dragMode_ = DragMode::FadeIn;
        dragStartFadeIn_ = magda::audioEventRef(*clip).fadeInSeconds;
        dragStartClipSnapshot_ = *clip;
        // Capture selected clips' state for multi-fade
        dragStartSelectedFadeSnapshots_.clear();
        const auto& selected = SelectionManager::getInstance().getSelectedClips();
        if (selected.size() > 1 && selected.count(clipId_)) {
            auto& cm = ClipManager::getInstance();
            for (auto cid : selected) {
                if (cid == clipId_)
                    continue;
                const auto* c = cm.getClip(cid);
                if (c && c->isAudio())
                    dragStartSelectedFadeSnapshots_[cid] = *c;
            }
        }
        repaint();
        return;
    }
    if (isAlreadySelected && pressed.onFadeOut) {
        if (e.mods.isShiftDown()) {
            // Shift+click: cycle fade-out type (1→2→3→4→1)
            int newType = (magda::audioEventRef(*clip).fadeOutType % 4) + 1;
            UndoManager::getInstance().executeCommand(
                std::make_unique<SetClipFadeOutTypeCommand>(clipId_, newType));
            dragMode_ = DragMode::None;
            repaint();
            return;
        }
        // Crossfaded end edge: the handle drives the overlap with the next
        // clip (moves its start) instead of this clip's own fade-out.
        if (auto xfOut = computeEffectiveFades(*clip).xfOut) {
            if (const auto* other = ClipManager::getInstance().getClip(xfOut->rightClipId)) {
                dragMode_ = DragMode::CrossfadeOut;
                crossfadeDragPair_ = *xfOut;
                dragStartClipSnapshot_ = *clip;
                crossfadeOtherSnapshot_ = *other;
                repaint();
                return;
            }
        }
        dragMode_ = DragMode::FadeOut;
        dragStartFadeOut_ = magda::audioEventRef(*clip).fadeOutSeconds;
        dragStartClipSnapshot_ = *clip;
        // Capture selected clips' state for multi-fade
        dragStartSelectedFadeSnapshots_.clear();
        const auto& selected = SelectionManager::getInstance().getSelectedClips();
        if (selected.size() > 1 && selected.count(clipId_)) {
            auto& cm = ClipManager::getInstance();
            for (auto cid : selected) {
                if (cid == clipId_)
                    continue;
                const auto* c = cm.getClip(cid);
                if (c && c->isAudio())
                    dragStartSelectedFadeSnapshots_[cid] = *c;
            }
        }
        repaint();
        return;
    }

    if (onVolumeHandle) {
        dragMode_ = DragMode::VolumeDrag;
        volumeDragAdjustsGain_ = gainOnHandle;
        dragStartVolumeDB_ = clip->volumeDB;
        dragStartClipSnapshot_ = *clip;
        // Capture selected clips' state for multi-volume
        dragStartSelectedFadeSnapshots_.clear();
        const auto& selected = SelectionManager::getInstance().getSelectedClips();
        if (selected.size() > 1 && selected.count(clipId_)) {
            auto& cm = ClipManager::getInstance();
            for (auto cid : selected) {
                if (cid == clipId_)
                    continue;
                const auto* c = cm.getClip(cid);
                if (c && c->isAudio())
                    dragStartSelectedFadeSnapshots_[cid] = *c;
            }
        }
        repaint();
        return;
    }

    // Shift+edge = stretch mode (time-stretches audio source or scales MIDI notes). An audio
    // clip an ARA plugin plays is not MAGDA's to stretch (#1579), so there it resizes.
    const auto canStretch = [](const ClipInfo& c) {
        if (c.isMidi())
            return true;
        return c.isAudio() && magda::audioEventRef(c).sourceFilePath().isNotEmpty() &&
               !magda::araPluginForClip(c.id).has_value();
    };
    if (pressed.onLeftEdge) {
        if (e.mods.isShiftDown() && canStretch(*clip)) {
            dragMode_ = DragMode::StretchLeft;
            dragStartSpeedRatio_ = magda::audioEventRef(*clip).speedRatio;
            dragStartClipSnapshot_ = *clip;
        } else {
            dragMode_ = DragMode::ResizeLeft;
            dragStartClipSnapshot_ = *clip;
            resizePreviewClip_ = *clip;
            // Capture original state of other selected clips so the drag can
            // preview them resizing together (the commit path already does)
            captureMultiResizeSnapshots();

            // Mirror of the ResizeRight clamp below: the gesture applies one
            // delta to every selected clip, so it has to stop at whichever
            // clip meets a non-selected neighbour first. Without this the
            // preview runs straight through clips the user cannot see, and
            // resolveOverlaps silently trims or deletes them on mouse up.
            multiResizeMaxLeftBeats_ = std::numeric_limits<double>::max();
            multiResizeMaxLeftToZeroBeats_ = std::numeric_limits<double>::max();
            const auto& selectedLeft = SelectionManager::getInstance().getSelectedClips();
            if (selectedLeft.size() > 1 && selectedLeft.count(clipId_)) {
                auto& cm = ClipManager::getInstance();
                for (auto cid : selectedLeft) {
                    const auto* c = cm.getClip(cid);
                    if (!c)
                        continue;

                    const double cStart = c->placement.startBeat;
                    // Bar 0 is a hard wall even with no neighbour in the way.
                    multiResizeMaxLeftBeats_ = juce::jmin(multiResizeMaxLeftBeats_, cStart);
                    multiResizeMaxLeftToZeroBeats_ =
                        juce::jmin(multiResizeMaxLeftToZeroBeats_, cStart);

                    for (auto otherId : cm.getClipsOnTrack(c->trackId)) {
                        if (selectedLeft.count(otherId))
                            continue;
                        const auto* other = cm.getClip(otherId);
                        if (other && other->placement.startBeat < cStart) {
                            const double gap = cStart - other->placement.endBeat();
                            multiResizeMaxLeftBeats_ = juce::jmin(multiResizeMaxLeftBeats_, gap);
                        }
                    }
                }
                multiResizeMaxLeftBeats_ = juce::jmax(0.0, multiResizeMaxLeftBeats_);
            }
        }
    } else if (pressed.onRightEdge) {
        if (e.mods.isShiftDown() && canStretch(*clip)) {
            dragMode_ = DragMode::StretchRight;
            dragStartSpeedRatio_ = magda::audioEventRef(*clip).speedRatio;
            dragStartClipSnapshot_ = *clip;
        } else {
            dragMode_ = DragMode::ResizeRight;
            dragStartClipSnapshot_ = *clip;
            // Capture original lengths of other selected clips for multi-resize
            captureMultiResizeSnapshots();
            multiResizeMaxRightBeats_ = std::numeric_limits<double>::max();
            const auto& selected = SelectionManager::getInstance().getSelectedClips();
            if (selected.size() > 1 && selected.count(clipId_)) {
                auto& cm = ClipManager::getInstance();
                for (auto cid : selected) {
                    const auto* c = cm.getClip(cid);
                    if (!c)
                        continue;

                    // Find max resize before hitting next non-selected clip
                    const double cStart = c->placement.startBeat;
                    const double cEnd = c->placement.endBeat();
                    for (auto otherId : cm.getClipsOnTrack(c->trackId)) {
                        if (selected.count(otherId))
                            continue;
                        const auto* other = cm.getClip(otherId);
                        if (other && other->placement.startBeat > cStart) {
                            const double gap = other->placement.startBeat - cEnd;
                            multiResizeMaxRightBeats_ = juce::jmin(multiResizeMaxRightBeats_, gap);
                        }
                    }
                }
            }
        }
    } else {
        dragMode_ = DragMode::Move;
    }

    repaint();
}

void ClipComponent::mouseDrag(const juce::MouseEvent& e) {
    // Lower-zone time-selection gesture: keep driving the panel's selection.
    if (forwardingToPanel_) {
        if (parentPanel_)
            parentPanel_->forwardLowerZoneMouseDrag(e.getEventRelativeTo(parentPanel_));
        return;
    }

    if (dragMode_ == DragMode::None || !parentPanel_) {
        return;
    }

    const auto* clip = getClipInfo();
    if (!clip) {
        return;
    }

    // Block editing on frozen tracks
    auto* trackInfoDrag = TrackManager::getInstance().getTrack(clip->trackId);
    if (trackInfoDrag && trackInfoDrag->frozen) {
        return;
    }

    // Force the grid overlay to repaint cleanly for this drag tick. Moving the
    // clip via setBounds only invalidates the clip's own region; the overlay
    // sibling stacked above the viewport otherwise keeps stale grid lines over
    // the area the clip just left (a trail, most visible with audio waveforms).
    if (parentPanel_ && parentPanel_->onClipDragOverlayRepaint)
        parentPanel_->onClipDragOverlayRepaint();

    // A pending Alt action resolves to copy-drag once a real drag starts
    // (a plain Alt release places the edit cursor in mouseUp instead)
    if (pendingCopyDragAction_) {
        if (e.getDistanceFromDragStart() < 4)
            return;  // still a click
        pendingCopyDragAction_ = false;
        auto& sm = SelectionManager::getInstance();
        const bool partOfMultiSelection =
            sm.getSelectedClipCount() > 1 && sm.isClipSelected(clipId_);
        if (dragMode_ == DragMode::Move && !partOfMultiSelection) {
            if (!sm.isClipSelected(clipId_)) {
                sm.selectClip(clipId_);
                isSelected_ = true;
                if (onClipSelected) {
                    onClipSelected(clipId_);
                }
            }
            isDuplicating_ = true;
            isDuplicatingGhost_ = pendingCopyDragIsGhost_;
        }
    }

    // A Cmd press that drags moves what a plain press would, the clip or its selection.
    if (pendingSelectionToggle_) {
        if (e.getDistanceFromDragStart() < 4)
            return;  // still a click
        pendingSelectionToggle_ = false;
        auto& sm = SelectionManager::getInstance();
        if (!sm.isClipSelected(clipId_)) {
            sm.selectClip(clipId_);
            isSelected_ = true;
            if (onClipSelected)
                onClipSelected(clipId_);
        }
    }

    // Check if this is a multi-clip drag
    auto& selectionManager = SelectionManager::getInstance();
    bool isMultiDrag = dragMode_ == DragMode::Move && selectionManager.getSelectedClipCount() > 1 &&
                       selectionManager.isClipSelected(clipId_);

    if (isMultiDrag) {
        // Delegate to parent for coordinated multi-clip movement
        if (!isDragging_) {
            // Copy or move is decided here, so Alt held now means copy, not ignore the grid.
            snapBypass_.press(e.mods);
            parentPanel_->startMultiClipDrag(
                clipId_, e.getEventRelativeTo(parentPanel_).getMouseDownPosition());
            isDragging_ = true;
        }
        parentPanel_->updateMultiClipDrag(e.getEventRelativeTo(parentPanel_).getPosition(),
                                          snapBeatsToGrid && !snapBypass_.update(e.mods));
        updateDragCursor(e.mods);
        return;
    }

    const bool snaps = snapBeatsToGrid && !snapBypass_.update(e.mods);

    // Single clip drag logic. Drawn on top while it moves; a click alone keeps the order that
    // plays (#3664).
    if (!isDragging_)
        toFront(false);
    isDragging_ = true;
    updateDragCursor(e.mods);

    // Convert pixel delta to time delta
    // getZoom() returns pixels per beat (ppb)
    double pixelsPerBeat = parentPanel_->getZoom();
    if (pixelsPerBeat <= 0) {
        return;
    }
    double tempoBPM = parentPanel_->getTempo();

    // Use parent's coordinate space for stable delta calculation
    // (component position changes during drag, but parent doesn't move)
    auto parentPos = e.getEventRelativeTo(parentPanel_).getPosition();
    const int deltaX = parentPos.x - dragStartPos_.x +
                       static_cast<int>(parentPanel_->getScrollX() - dragStartScrollX_);
    double deltaBeats = deltaX / pixelsPerBeat;

    switch (dragMode_) {
        case DragMode::Move: {
            const double rawStartBeats = juce::jmax(0.0, dragStartBeats_ + deltaBeats);
            double finalBeats = rawStartBeats;

            // Magnetic snap: if close to grid, snap to it
            if (snaps) {
                const double snappedBeats = snapBeatsToGrid(rawStartBeats);
                if (std::abs(snappedBeats - rawStartBeats) * pixelsPerBeat <=
                    SNAP_THRESHOLD_PIXELS) {
                    finalBeats = snappedBeats;
                }
            }

            previewStartBeats_ = finalBeats;

            if (isDuplicating_) {
                // Alt+drag duplicate: show ghost at the NEW position, following the
                // mouse onto the target track, keeping the original in place.
                const auto* clip = getClipInfo();
                if (clip && parentPanel_) {
                    int ghostX = parentPanel_->beatsToPixel(finalBeats);
                    int ghostWidth =
                        parentPanel_->beatsToPixel(finalBeats + clip->placement.lengthBeats) -
                        ghostX;

                    // Follow the mouse vertically so the ghost lands on whatever
                    // track the copy will drop onto (matches the mouseUp target).
                    int ghostY = getY();
                    int ghostH = getHeight();
                    const int localY =
                        e.getScreenPosition().y - parentPanel_->getScreenBounds().getPosition().y;
                    const int trackIndex = parentPanel_->clipDragTargetLane(
                        dragStartTrackId_, parentPanel_->clipDragSlotDelta(localY));
                    if (trackIndex >= 0) {
                        ghostY = parentPanel_->getTrackYPosition(trackIndex);
                        ghostH = parentPanel_->getTrackTotalHeight(trackIndex);
                    }

                    juce::Rectangle<int> ghostBounds(ghostX, ghostY, juce::jmax(10, ghostWidth),
                                                     ghostH);
                    parentPanel_->setClipGhost(clipId_, ghostBounds, clip->colour);
                }
                // Don't move the original clip component
            } else {
                // Normal move: update component position
                int newX = parentPanel_->beatsToPixel(finalBeats);
                int newWidth =
                    parentPanel_->beatsToPixel(finalBeats + clip->placement.lengthBeats) - newX;
                setExtent({newX, getY(), juce::jmax(10, newWidth), getHeight()});

                // Show ghost on the track the drop will actually use, which is
                // the nearest lane that can hold this clip rather than whichever
                // one the pointer is over (#2179). Resolved through the panel so
                // the ghost and the mouseUp commit cannot disagree.
                auto screenPos = e.getScreenPosition();
                auto parentPos = parentPanel_->getScreenBounds().getPosition();
                int localY = screenPos.y - parentPos.y;
                const int slotDelta = parentPanel_->clipDragSlotDelta(localY);
                const int trackIndex =
                    parentPanel_->clipDragTargetLane(dragStartTrackId_, slotDelta);

                if (trackIndex >= 0 && parentPanel_->clipDragTargetTrackId(
                                           dragStartTrackId_, slotDelta) != dragStartTrackId_) {
                    // Landing somewhere else — show ghost
                    int targetY = parentPanel_->getTrackYPosition(trackIndex);
                    int targetH = parentPanel_->getTrackTotalHeight(trackIndex);
                    const auto* clip = getClipInfo();
                    juce::Rectangle<int> ghostBounds(newX, targetY, juce::jmax(10, newWidth),
                                                     targetH);
                    parentPanel_->setClipGhost(clipId_, ghostBounds,
                                               clip ? clip->colour : juce::Colours::grey);
                } else {
                    // Staying on the source track — no ghost to draw
                    parentPanel_->clearClipGhost(clipId_);
                }
            }
            break;
        }

        case DragMode::ResizeLeft: {
            // Resizing from the left moves the start only, worked out in beats.
            const auto& startPlacement = dragStartClipSnapshot_.placement;
            const double beatsPerSecond = tempoBPM / 60.0;
            const double endBeats = startPlacement.endBeat();
            const double rawStartBeats = juce::jmax(0.0, startPlacement.startBeat + deltaBeats);
            double finalStartBeats = rawStartBeats;
            if (snaps) {
                const double snappedBeats = snapBeatsToGrid(rawStartBeats);
                if (std::abs(snappedBeats - rawStartBeats) * pixelsPerBeat <= SNAP_THRESHOLD_PIXELS)
                    finalStartBeats = snappedBeats;
            }
            finalStartBeats = juce::jmin(
                finalStartBeats, endBeats - ClipOperations::MIN_CLIP_LENGTH * beatsPerSecond);

            // A non-looped audio clip can't start before its file does.
            const auto* tempoMap = currentTempoMap();
            if (dragStartFileDuration_ > 0.0 && !clip->loopEnabled &&
                dragStartClipSnapshot_.isAudio())
                if (const auto fileStart = ClipOperations::timelineBeatForSourceSeconds(
                        dragStartClipSnapshot_, 0.0, startPlacement.startBeat, tempoBPM, tempoMap))
                    finalStartBeats = juce::jmax(finalStartBeats, *fileStart);

            // Clamp so no clip in the selection overruns a preceding
            // non-selected clip (or bar 0). Cmd keeps the overlap, so only bar 0 stops it (#3664).
            if (!dragStartSelectedClipSnapshots_.empty())
                finalStartBeats = juce::jmax(
                    finalStartBeats, startPlacement.startBeat -
                                         (e.mods.isCommandDown() ? multiResizeMaxLeftToZeroBeats_
                                                                 : multiResizeMaxLeftBeats_));

            const double finalLenBeats = endBeats - finalStartBeats;
            previewStartBeats_ = finalStartBeats;
            previewLengthBeats_ = finalLenBeats;

            // Compute preview clip from scratch (single source of truth)
            resizePreviewClip_ = dragStartClipSnapshot_;
            ClipOperations::resizeContainerFromLeftBeats(resizePreviewClip_, finalLenBeats,
                                                         tempoBPM, tempoMap);
            if (!resizePreviewClip_.loopEnabled && resizePreviewClip_.isAudio()) {
                if (auto* previewEvent = resizePreviewClip_.primaryEvent())
                    previewEvent->loopStartSamples = previewEvent->sourceAnchorSamples;
            }

            // Throttled: sync to the engine for waveform/audio playback
            if (resizeThrottle_.check()) {
                auto& cm = magda::ClipManager::getInstance();
                if (auto* mutableClip = cm.getClip(clipId_)) {
                    applyLeftResizePreview(*mutableClip, resizePreviewClip_, tempoBPM);

                    std::vector<magda::ClipId> changedClips;
                    changedClips.push_back(clipId_);

                    // Also preview the other selected clips with the same delta,
                    // each recomputed from its own pre-drag snapshot
                    const double lengthDeltaBeats = finalLenBeats - startPlacement.lengthBeats;
                    for (const auto& [cid, snapshot] : dragStartSelectedClipSnapshots_) {
                        auto* otherClip = cm.getClip(cid);
                        if (!otherClip)
                            continue;

                        ClipInfo otherPreview = snapshot;
                        ClipOperations::resizeContainerFromLeftBeats(
                            otherPreview, otherPreview.placement.lengthBeats + lengthDeltaBeats,
                            tempoBPM, tempoMap);
                        if (auto* otherEvent = otherPreview.primaryEvent();
                            otherEvent != nullptr && !otherPreview.loopEnabled) {
                            otherEvent->loopStartSamples = otherEvent->sourceAnchorSamples;
                        }

                        applyLeftResizePreview(*otherClip, otherPreview, tempoBPM);
                        changedClips.push_back(cid);
                    }

                    cm.forceNotifyMultipleClipPropertiesChanged(changedClips);
                }
            }

            // Position using beats domain (matches updateClipComponentPositions)
            int newX = parentPanel_->beatsToPixel(finalStartBeats);
            int newWidth = parentPanel_->beatsToPixel(finalStartBeats + finalLenBeats) - newX;
            setExtent({newX, getY(), juce::jmax(10, newWidth), getHeight()});
            break;
        }

        case DragMode::ResizeRight: {
            // Resizing from the right changes the length only, worked out in beats.
            const auto& startPlacement = dragStartClipSnapshot_.placement;
            const double beatsPerSecond = tempoBPM / 60.0;
            const double rawEndBeats = startPlacement.endBeat() + deltaBeats;
            double finalEndBeats = rawEndBeats;
            if (snaps) {
                const double snappedEndBeats = snapBeatsToGrid(rawEndBeats);
                if (std::abs(snappedEndBeats - rawEndBeats) * pixelsPerBeat <=
                    SNAP_THRESHOLD_PIXELS)
                    finalEndBeats = snappedEndBeats;
            }
            double finalLengthBeats = juce::jmax(ClipOperations::MIN_CLIP_LENGTH * beatsPerSecond,
                                                 finalEndBeats - startPlacement.startBeat);

            // A non-looped audio clip can't run past the end of its file.
            if (dragStartFileDuration_ > 0.0 && !clip->loopEnabled &&
                dragStartClipSnapshot_.isAudio()) {
                finalLengthBeats =
                    juce::jmin(finalLengthBeats,
                               ClipOperations::beatsRemainingInSource(
                                   dragStartClipSnapshot_, audioEventRef(dragStartClipSnapshot_),
                                   dragStartFileDuration_, tempoBPM, currentTempoMap()));
            }

            // Clamp to avoid overlapping next non-selected clip, unless Cmd keeps it (#3664)
            if (!dragStartSelectedClipSnapshots_.empty() && !e.mods.isCommandDown()) {
                finalLengthBeats = juce::jmin(finalLengthBeats, startPlacement.lengthBeats +
                                                                    multiResizeMaxRightBeats_);
            }

            previewLengthBeats_ = finalLengthBeats;

            // Throttled update so waveform editor stays in sync during drag
            if (resizeThrottle_.check()) {
                auto& cm = magda::ClipManager::getInstance();
                if (auto* mutableClip = cm.getClip(clipId_)) {
                    const double lengthDeltaBeats = finalLengthBeats - startPlacement.lengthBeats;
                    ClipOperations::resizeContainerFromRightBeats(*mutableClip, finalLengthBeats,
                                                                  tempoBPM);

                    std::vector<magda::ClipId> changedClips;
                    changedClips.push_back(clipId_);

                    // Also update other selected clips with the same delta
                    for (const auto& [cid, snapshot] : dragStartSelectedClipSnapshots_) {
                        if (auto* otherClip = cm.getClip(cid)) {
                            const double otherLenBeats =
                                juce::jmax(ClipOperations::MIN_CLIP_LENGTH * beatsPerSecond,
                                           snapshot.placement.lengthBeats + lengthDeltaBeats);
                            ClipOperations::resizeContainerFromRightBeats(*otherClip, otherLenBeats,
                                                                          tempoBPM);
                            changedClips.push_back(cid);
                        }
                    }

                    cm.forceNotifyMultipleClipPropertiesChanged(changedClips);
                }
            }

            int newX = parentPanel_->beatsToPixel(startPlacement.startBeat);
            int newWidth =
                parentPanel_->beatsToPixel(startPlacement.startBeat + finalLengthBeats) - newX;
            setExtent({newX, getY(), juce::jmax(10, newWidth), getHeight()});
            break;
        }

        case DragMode::StretchRight: {
            // Shift+right edge: stretch clip proportionally
            const auto& startPlacement = dragStartClipSnapshot_.placement;
            const double rawEndBeats = startPlacement.endBeat() + deltaBeats;
            double finalEndBeats = rawEndBeats;

            if (snaps) {
                const double snappedEndBeats = snapBeatsToGrid(rawEndBeats);
                if (std::abs(snappedEndBeats - rawEndBeats) * pixelsPerBeat <=
                    SNAP_THRESHOLD_PIXELS) {
                    finalEndBeats = snappedEndBeats;
                }
            }

            const double minLengthBeats = ClipOperations::MIN_CLIP_LENGTH * tempoBPM / 60.0;
            const double rawLengthBeats =
                juce::jmax(minLengthBeats, finalEndBeats - startPlacement.startBeat);

            // Clamp stretch ratio
            double stretchRatio = rawLengthBeats / startPlacement.lengthBeats;
            stretchRatio = juce::jlimit(0.25, 4.0, stretchRatio);
            const double finalLengthBeats = startPlacement.lengthBeats * stretchRatio;

            // For audio: compute speed ratio (longer = slower)
            double newSpeedRatio = dragStartSpeedRatio_ / stretchRatio;

            previewLengthBeats_ = finalLengthBeats;

            int newX = parentPanel_->beatsToPixel(startPlacement.startBeat);
            int newWidth =
                parentPanel_->beatsToPixel(startPlacement.startBeat + finalLengthBeats) - newX;
            setExtent({newX, getY(), juce::jmax(10, newWidth), getHeight()});

            // Throttled live update
            if (stretchThrottle_.check()) {
                auto& cm = ClipManager::getInstance();
                if (auto* mutableClip = cm.getClip(clipId_)) {
                    if (mutableClip->isMidi()) {
                        // Scale MIDI notes from original snapshot
                        mutableClip->midiNotes = dragStartClipSnapshot_.midiNotes;
                        ClipOperations::stretchMidiNotes(*mutableClip, stretchRatio);
                        ClipOperations::resizeContainerFromRightBeats(*mutableClip,
                                                                      finalLengthBeats, tempoBPM);
                    } else {
                        ClipOperations::stretchAbsolute(*mutableClip, newSpeedRatio,
                                                        finalLengthBeats, tempoBPM);
                    }
                    cm.forceNotifyClipPropertyChanged(clipId_);
                }
            }
            break;
        }

        case DragMode::FadeIn: {
            auto wfArea = extentBounds().reduced(2, headerHeight() + 2);
            double pps = (dragStartLength_ > 0.0)
                             ? static_cast<double>(wfArea.getWidth()) / dragStartLength_
                             : 0.0;
            if (pps > 0.0) {
                auto fadeInPx = static_cast<double>(e.x - wfArea.getX());
                double newFadeIn = juce::jmax(0.0, fadeInPx / pps);
                const auto* ci = getClipInfo();
                double maxFadeIn =
                    ci ? timelineLengthSeconds(*ci, tempoBPM) - audioEventRef(*ci).fadeOutSeconds
                       : dragStartLength_;
                newFadeIn = juce::jmin(newFadeIn, juce::jmax(0.0, maxFadeIn));
                double fadeDelta = newFadeIn - dragStartFadeIn_;
                auto& cm = ClipManager::getInstance();
                cm.setFadeIn(clipId_, newFadeIn);
                for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                    const auto* c = cm.getClip(cid);
                    if (!c)
                        continue;
                    double otherFade =
                        juce::jmax(0.0, audioEventRef(snap).fadeInSeconds + fadeDelta);
                    otherFade = juce::jmin(
                        otherFade, juce::jmax(0.0, timelineLengthSeconds(*c, tempoBPM) -
                                                       magda::audioEventRef(*c).fadeOutSeconds));
                    cm.setFadeIn(cid, otherFade);
                }
                repaint();
            }
            break;
        }

        case DragMode::FadeOut: {
            auto wfArea = extentBounds().reduced(2, headerHeight() + 2);
            double pps = (dragStartLength_ > 0.0)
                             ? static_cast<double>(wfArea.getWidth()) / dragStartLength_
                             : 0.0;
            if (pps > 0.0) {
                auto fadeOutPx = static_cast<double>(wfArea.getRight() - e.x);
                double newFadeOut = juce::jmax(0.0, fadeOutPx / pps);
                const auto* ci = getClipInfo();
                double maxFadeOut =
                    ci ? timelineLengthSeconds(*ci, tempoBPM) - audioEventRef(*ci).fadeInSeconds
                       : dragStartLength_;
                newFadeOut = juce::jmin(newFadeOut, juce::jmax(0.0, maxFadeOut));
                double fadeDelta = newFadeOut - dragStartFadeOut_;
                auto& cm = ClipManager::getInstance();
                cm.setFadeOut(clipId_, newFadeOut);
                for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                    const auto* c = cm.getClip(cid);
                    if (!c)
                        continue;
                    double otherFade =
                        juce::jmax(0.0, audioEventRef(snap).fadeOutSeconds + fadeDelta);
                    otherFade = juce::jmin(
                        otherFade, juce::jmax(0.0, timelineLengthSeconds(*c, tempoBPM) -
                                                       magda::audioEventRef(*c).fadeInSeconds));
                    cm.setFadeOut(cid, otherFade);
                }
                repaint();
            }
            break;
        }

        case DragMode::CrossfadeIn: {
            // This clip's geometry is fixed; the handle moves the previous
            // clip's end (the overlap end). Overlap start = our start.
            const auto wfArea = extentBounds().reduced(2, headerHeight() + 2);
            if (wfArea.getWidth() > 0) {
                const double beatsPerPixel =
                    dragStartClipSnapshot_.placement.lengthBeats / wfArea.getWidth();
                double px = juce::jmax(0.0, static_cast<double>(e.x - wfArea.getX()));
                double newEndBeat = crossfadeDragPair_.startBeat + px * beatsPerPixel;
                ClipManager::getInstance().setCrossfadeRegionBeats(
                    crossfadeDragPair_.leftClipId, crossfadeDragPair_.rightClipId,
                    crossfadeDragPair_.startBeat, newEndBeat, tempoBPM);
                repaint();
            }
            break;
        }

        case DragMode::CrossfadeOut: {
            // The handle moves the next clip's start (the overlap start).
            // Overlap end = our end.
            const auto wfArea = extentBounds().reduced(2, headerHeight() + 2);
            if (wfArea.getWidth() > 0) {
                const double beatsPerPixel =
                    dragStartClipSnapshot_.placement.lengthBeats / wfArea.getWidth();
                double px = juce::jmax(0.0, static_cast<double>(wfArea.getRight() - e.x));
                double newStartBeat = crossfadeDragPair_.endBeat - px * beatsPerPixel;
                ClipManager::getInstance().setCrossfadeRegionBeats(
                    crossfadeDragPair_.leftClipId, crossfadeDragPair_.rightClipId, newStartBeat,
                    crossfadeDragPair_.endBeat, tempoBPM);
                repaint();
            }
            break;
        }

        case DragMode::VolumeDrag: {
            // Convert vertical delta to dB (~1 dB per 2px, up = louder)
            auto parentPos = e.getEventRelativeTo(parentPanel_).getPosition();
            int deltaY = parentPos.y - dragStartPos_.y;
            float dbDelta = static_cast<float>(-deltaY) * 0.5f;  // Up = louder
            auto& cm = ClipManager::getInstance();
            if (volumeDragAdjustsGain_) {
                cm.setClipGainDB(clipId_, dragStartClipSnapshot_.gainDB + dbDelta);
                for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_)
                    cm.setClipGainDB(cid, snap.gainDB + dbDelta);
                repaint();
                break;
            }
            float newGainDB = juce::jlimit(-100.0f, 0.0f, dragStartVolumeDB_ + dbDelta);
            cm.setClipVolumeDB(clipId_, newGainDB);
            for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                float otherDB = juce::jlimit(-100.0f, 0.0f, snap.volumeDB + dbDelta);
                cm.setClipVolumeDB(cid, otherDB);
            }
            repaint();
            break;
        }

        case DragMode::StretchLeft: {
            // Shift+left edge: stretch from left, right edge stays fixed
            const auto& startPlacement = dragStartClipSnapshot_.placement;
            const double endBeats = startPlacement.endBeat();
            const double rawStartBeats = juce::jmax(0.0, startPlacement.startBeat + deltaBeats);
            double finalStartBeats = rawStartBeats;

            if (snaps) {
                const double snappedBeats = snapBeatsToGrid(rawStartBeats);
                if (std::abs(snappedBeats - rawStartBeats) * pixelsPerBeat <=
                    SNAP_THRESHOLD_PIXELS) {
                    finalStartBeats = snappedBeats;
                }
            }

            finalStartBeats = juce::jmin(
                finalStartBeats, endBeats - ClipOperations::MIN_CLIP_LENGTH * tempoBPM / 60.0);

            // Clamp stretch ratio
            double stretchRatio = (endBeats - finalStartBeats) / startPlacement.lengthBeats;
            stretchRatio = juce::jlimit(0.25, 4.0, stretchRatio);
            const double finalLengthBeats = startPlacement.lengthBeats * stretchRatio;
            finalStartBeats = endBeats - finalLengthBeats;

            // For audio: compute speed ratio (longer = slower)
            double newSpeedRatio = dragStartSpeedRatio_ / stretchRatio;

            previewStartBeats_ = finalStartBeats;
            previewLengthBeats_ = finalLengthBeats;

            int newX = parentPanel_->beatsToPixel(finalStartBeats);
            int newWidth = parentPanel_->beatsToPixel(endBeats) - newX;
            setExtent({newX, getY(), juce::jmax(10, newWidth), getHeight()});

            // Throttled live update
            if (stretchThrottle_.check()) {
                auto& cm = ClipManager::getInstance();
                if (auto* mutableClip = cm.getClip(clipId_)) {
                    if (mutableClip->isMidi()) {
                        mutableClip->midiNotes = dragStartClipSnapshot_.midiNotes;
                        ClipOperations::stretchMidiNotes(*mutableClip, stretchRatio);
                        ClipOperations::setBeatPlacement(*mutableClip, finalStartBeats,
                                                         finalLengthBeats, tempoBPM);
                    } else {
                        ClipOperations::stretchAbsoluteFromLeft(
                            *mutableClip, newSpeedRatio, finalLengthBeats, endBeats, tempoBPM);
                    }
                    cm.forceNotifyClipPropertyChanged(clipId_);
                }
            }
            break;
        }

        default:
            break;
    }

    // A crossfade belongs to a pair, and only this component is repainting
    // itself as it moves. The clip on the other side of the joint has to redraw
    // too, or the fade it is about to gain or lose stays as it was until the
    // mouse comes up (#2003). Throttled: this runs on every drag callback.
    if (parentPanel_ != nullptr && crossfadeRepaintThrottle_.check()) {
        if (const auto* dragged = getClipInfo())
            parentPanel_->repaintClipsOnTrack(dragged->trackId);
    }

    // Emit real-time preview event via ClipManager (for global listeners like PianoRoll)
    ClipManager::getInstance().notifyClipDragPreview(clipId_, previewStartBeats_,
                                                     displayLengthBeats(*clip));
}

void ClipComponent::mouseUp(const juce::MouseEvent& e) {
    // Finish a forwarded lower-zone time-selection gesture on the panel.
    if (forwardingToPanel_) {
        forwardingToPanel_ = false;
        if (parentPanel_)
            parentPanel_->forwardLowerZoneMouseUp(e.getEventRelativeTo(parentPanel_));
        return;
    }

    // Handle right-click for context menu
    if (e.mods.isPopupMenu() && !(e.mods.isShiftDown() && e.mods.isCtrlDown())) {
        showContextMenu();
        return;
    }

    // Cmd-click released without a drag toggles the clip's selection.
    if (pendingSelectionToggle_) {
        pendingSelectionToggle_ = false;
        if (!isDragging_) {
            auto& sm = SelectionManager::getInstance();
            sm.toggleClipSelection(clipId_);
            isSelected_ = sm.isClipSelected(clipId_);
            if (isSelected_)
                focusEditorTab(clipId_);
            dragMode_ = DragMode::None;
            repaint();
            return;
        }
    }

    // Alt+click released without a drag: place the edit cursor at the click
    // position (the documented gesture; Cmd+Alt is the blade, Alt+drag copies)
    if (pendingCopyDragAction_) {
        pendingCopyDragAction_ = false;
        pendingCopyDragIsGhost_ = false;
        if (!isDragging_) {
            if (parentPanel_) {
                auto parentPos = e.getEventRelativeTo(parentPanel_).getPosition();
                double cursorBeats = parentPanel_->pixelToBeats(parentPos.x);
                if (snapBeatsToGrid)
                    cursorBeats = snapBeatsToGrid(cursorBeats);
                if (auto* controller = TimelineController::getCurrent())
                    controller->dispatch(SetEditCursorEvent{cursorBeats});
            }
            dragMode_ = DragMode::None;
            return;
        }
    }

    // Check if we were doing a multi-clip drag
    auto& selectionManager = SelectionManager::getInstance();
    if (isDragging_ && parentPanel_ && selectionManager.getSelectedClipCount() > 1 &&
        selectionManager.isClipSelected(clipId_) && dragMode_ == DragMode::Move) {
        // Finish multi-clip drag via parent. A drop that deletes a clip rebuilds the
        // components, this one included, so nothing is touched after it.
        dragMode_ = DragMode::None;
        isDragging_ = false;
        shouldDeselectOnMouseUp_ = false;
        parentPanel_->finishMultiClipDrag(e.mods.isCommandDown());
        return;
    }

    if (isDragging_ && dragMode_ != DragMode::None) {
        // Clear drag state BEFORE committing so that clipPropertyChanged notifications
        // aren't skipped — this allows the parent to relayout the component to match
        // the committed clip data, preventing a flash of stretched waveform.
        auto savedDragMode = dragMode_;
        dragMode_ = DragMode::None;
        isDragging_ = false;
        isCommitting_ = true;
        const double commitTempoBPM = parentPanel_ ? parentPanel_->getTempo() : 120.0;
        // Cmd at the drop keeps what the clip lands on, both playing (#3664).
        const bool keepsOverlap = e.mods.isCommandDown();
        const bool snaps = snapBeatsToGrid && !snapBypass_.update(e.mods);

        // SafePointer guard: any commit below can trigger rebuildClipComponents()
        // (overlap resolution, model listeners relayouting the arrangement),
        // which destroys this component mid-switch. Checked after the switch
        // before touching any member.
        juce::Component::SafePointer<ClipComponent> safeThis(this);

        // Now apply snapping and commit to ClipManager
        switch (savedDragMode) {
            case DragMode::Move: {
                double finalStartBeats = previewStartBeats_;
                if (snaps)
                    finalStartBeats = snapBeatsToGrid(finalStartBeats);
                finalStartBeats = juce::jmax(0.0, finalStartBeats);

                // Determine target track — the same resolution the ghost used,
                // so the lane under the ghost at the moment of release is the
                // lane the clip lands on (#2179).
                TrackId targetTrackId = dragStartTrackId_;
                if (parentPanel_) {
                    auto screenPos = e.getScreenPosition();
                    auto parentPos = parentPanel_->getScreenBounds().getPosition();
                    int localY = screenPos.y - parentPos.y;
                    targetTrackId = parentPanel_->clipDragTargetTrackId(
                        dragStartTrackId_, parentPanel_->clipDragSlotDelta(localY));
                    // Nothing below reads them, and the commit can destroy this
                    // component before any later exit could clear them.
                    parentPanel_->endClipDragTargets();
                }

                if (isDuplicating_) {
                    // Clear the ghost before creating the duplicate
                    if (parentPanel_) {
                        parentPanel_->clearClipGhost(clipId_);
                    }

                    // Copy-on-drag: create duplicate at final position via undo command
                    double dupTempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                    auto cmd = std::make_unique<DuplicateClipCommand>(
                        clipId_, BeatPosition{finalStartBeats}, targetTrackId, dupTempo, -1,
                        isDuplicatingGhost_);
                    cmd->setKeepsOverlap(keepsOverlap);
                    auto* cmdPtr = cmd.get();
                    UndoManager::getInstance().executeCommand(std::move(cmd));
                    // Select the duplicate — must happen before SafePointer check
                    // because rebuildClipComponents() during execute destroys this
                    // component, making safeThis null and skipping the selection.
                    ClipId newClipId = cmdPtr->getDuplicatedClipId();
                    if (newClipId != INVALID_CLIP_ID) {
                        SelectionManager::getInstance().selectClip(newClipId);
                    }
                    if (safeThis == nullptr)
                        return;
                    // Reset duplication state
                    isDuplicating_ = false;
                    isDuplicatingGhost_ = false;
                    duplicateClipId_ = INVALID_CLIP_ID;
                } else {
                    // Clear cross-track ghost before committing
                    if (parentPanel_) {
                        parentPanel_->clearClipGhost(clipId_);
                    }

                    // Normal move: to the new beat and track in one step, so what it trims is
                    // only what it lands on.
                    if (onClipMoved) {
                        onClipMoved(clipId_, finalStartBeats,
                                    targetTrackId != dragStartTrackId_ ? targetTrackId
                                                                       : INVALID_TRACK_ID,
                                    keepsOverlap);
                        if (safeThis == nullptr)
                            return;
                    }
                }
                break;
            }

            case DragMode::ResizeLeft: {
                resizeThrottle_.reset();
                const auto& startPlacement = dragStartClipSnapshot_.placement;
                const double endBeats = startPlacement.startBeat + startPlacement.lengthBeats;
                double finalStartBeats = previewStartBeats_;
                if (snaps)
                    finalStartBeats = snapBeatsToGrid(finalStartBeats);
                finalStartBeats = juce::jmax(0.0, finalStartBeats);
                const double finalLengthBeats =
                    juce::jmax(ClipOperations::MIN_CLIP_LENGTH * commitTempoBPM / 60.0,
                               endBeats - finalStartBeats);

                // Restore only the fields modified by the throttled drag updates.
                // ResizeClipCommand needs the original state to compute correctly.
                {
                    auto& cm = ClipManager::getInstance();
                    if (auto* c = cm.getClip(clipId_)) {
                        restoreLeftResizePreview(*c, dragStartClipSnapshot_, commitTempoBPM);
                    }
                    // Same for the other selected clips previewed during the drag
                    for (const auto& [cid, snapshot] : dragStartSelectedClipSnapshots_) {
                        if (auto* c = cm.getClip(cid))
                            restoreLeftResizePreview(*c, snapshot, commitTempoBPM);
                    }
                }

                dragStartSelectedClipSnapshots_.clear();
                if (onClipResized) {
                    onClipResized(clipId_, finalLengthBeats, true, keepsOverlap);
                }
                break;
            }

            case DragMode::ResizeRight: {
                resizeThrottle_.reset();
                const double startBeat = dragStartClipSnapshot_.placement.startBeat;
                double endBeats = startBeat + previewLengthBeats_;
                if (snaps)
                    endBeats = snapBeatsToGrid(endBeats);
                const double finalLengthBeats = juce::jmax(
                    ClipOperations::MIN_CLIP_LENGTH * commitTempoBPM / 60.0, endBeats - startBeat);

                // Restore all clips to pre-drag state before committing.
                // Throttled drag updates modified lengths directly — the
                // commands need original state for correct undo capture.
                {
                    auto& cm = ClipManager::getInstance();
                    if (auto* c = cm.getClip(clipId_)) {
                        ClipOperations::setBeatPlacement(
                            *c, dragStartClipSnapshot_.placement.startBeat,
                            dragStartClipSnapshot_.placement.lengthBeats, commitTempoBPM);
                    }
                    for (const auto& [cid, snapshot] : dragStartSelectedClipSnapshots_) {
                        if (auto* c = cm.getClip(cid)) {
                            ClipOperations::setBeatPlacement(*c, snapshot.placement.startBeat,
                                                             snapshot.placement.lengthBeats,
                                                             commitTempoBPM);
                        }
                    }
                }

                dragStartSelectedClipSnapshots_.clear();
                if (onClipResized) {
                    onClipResized(clipId_, finalLengthBeats, false, keepsOverlap);
                }
                break;
            }

            case DragMode::FadeIn: {
                // Capture final fade value before restoring
                double finalFadeIn = 0.0;
                {
                    auto wfArea = extentBounds().reduced(2, headerHeight() + 2);
                    double pps = (dragStartLength_ > 0.0)
                                     ? static_cast<double>(wfArea.getWidth()) / dragStartLength_
                                     : 0.0;
                    if (pps > 0.0) {
                        auto fadeInPx = static_cast<double>(e.x - wfArea.getX());
                        finalFadeIn = juce::jmax(0.0, fadeInPx / pps);
                        const auto* ci = getClipInfo();
                        double maxFadeIn = ci ? timelineLengthSeconds(*ci, commitTempoBPM) -
                                                    audioEventRef(*ci).fadeOutSeconds
                                              : dragStartLength_;
                        finalFadeIn = juce::jmin(finalFadeIn, juce::jmax(0.0, maxFadeIn));
                    }
                }
                {
                    // Restore all clips to pre-drag state for correct undo capture
                    auto& cm = ClipManager::getInstance();
                    if (auto* e = primaryEventOf(cm.getClip(clipId_)))
                        e->fadeInSeconds =
                            magda::audioEventRef(dragStartClipSnapshot_).fadeInSeconds;
                    for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                        if (auto* e = primaryEventOf(cm.getClip(cid)))
                            e->fadeInSeconds = audioEventRef(snap).fadeInSeconds;
                    }

                    double fadeDelta = finalFadeIn - dragStartFadeIn_;
                    bool isMulti = !dragStartSelectedFadeSnapshots_.empty();
                    if (isMulti)
                        UndoManager::getInstance().beginCompoundOperation("Adjust Fades");

                    auto cmd = std::make_unique<SetFadeCommand>(clipId_, dragStartClipSnapshot_);
                    cm.setFadeIn(clipId_, finalFadeIn);
                    UndoManager::getInstance().executeCommand(std::move(cmd));

                    for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                        const auto* c = cm.getClip(cid);
                        if (!c)
                            continue;
                        double otherFade =
                            juce::jmax(0.0, audioEventRef(snap).fadeInSeconds + fadeDelta);
                        otherFade = juce::jmin(
                            otherFade,
                            juce::jmax(0.0, timelineLengthSeconds(*c, commitTempoBPM) -
                                                magda::audioEventRef(*c).fadeOutSeconds));
                        cm.setFadeIn(cid, otherFade);
                        auto otherCmd = std::make_unique<SetFadeCommand>(cid, snap);
                        UndoManager::getInstance().executeCommand(std::move(otherCmd));
                    }

                    if (isMulti)
                        UndoManager::getInstance().endCompoundOperation();
                }
                dragStartSelectedFadeSnapshots_.clear();
                break;
            }

            case DragMode::FadeOut: {
                // Capture final fade value before restoring
                double finalFadeOut = 0.0;
                {
                    auto wfArea = extentBounds().reduced(2, headerHeight() + 2);
                    double pps = (dragStartLength_ > 0.0)
                                     ? static_cast<double>(wfArea.getWidth()) / dragStartLength_
                                     : 0.0;
                    if (pps > 0.0) {
                        auto fadeOutPx = static_cast<double>(wfArea.getRight() - e.x);
                        finalFadeOut = juce::jmax(0.0, fadeOutPx / pps);
                        const auto* ci = getClipInfo();
                        double maxFadeOut = ci ? timelineLengthSeconds(*ci, commitTempoBPM) -
                                                     audioEventRef(*ci).fadeInSeconds
                                               : dragStartLength_;
                        finalFadeOut = juce::jmin(finalFadeOut, juce::jmax(0.0, maxFadeOut));
                    }
                }
                {
                    // Restore all clips to pre-drag state for correct undo capture
                    auto& cm = ClipManager::getInstance();
                    if (auto* e = primaryEventOf(cm.getClip(clipId_)))
                        e->fadeOutSeconds =
                            magda::audioEventRef(dragStartClipSnapshot_).fadeOutSeconds;
                    for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                        if (auto* e = primaryEventOf(cm.getClip(cid)))
                            e->fadeOutSeconds = audioEventRef(snap).fadeOutSeconds;
                    }

                    double fadeDelta = finalFadeOut - dragStartFadeOut_;
                    bool isMulti = !dragStartSelectedFadeSnapshots_.empty();
                    if (isMulti)
                        UndoManager::getInstance().beginCompoundOperation("Adjust Fades");

                    auto cmd = std::make_unique<SetFadeCommand>(clipId_, dragStartClipSnapshot_);
                    cm.setFadeOut(clipId_, finalFadeOut);
                    UndoManager::getInstance().executeCommand(std::move(cmd));

                    for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                        const auto* c = cm.getClip(cid);
                        if (!c)
                            continue;
                        double otherFade =
                            juce::jmax(0.0, audioEventRef(snap).fadeOutSeconds + fadeDelta);
                        otherFade = juce::jmin(
                            otherFade, juce::jmax(0.0, timelineLengthSeconds(*c, commitTempoBPM) -
                                                           magda::audioEventRef(*c).fadeInSeconds));
                        cm.setFadeOut(cid, otherFade);
                        auto otherCmd = std::make_unique<SetFadeCommand>(cid, snap);
                        UndoManager::getInstance().executeCommand(std::move(otherCmd));
                    }

                    if (isMulti)
                        UndoManager::getInstance().endCompoundOperation();
                }
                dragStartSelectedFadeSnapshots_.clear();
                break;
            }

            case DragMode::CrossfadeIn:
            case DragMode::CrossfadeOut: {
                const bool isIn = savedDragMode == DragMode::CrossfadeIn;

                // Capture the final overlap region from the mouse position
                double finalStart = crossfadeDragPair_.startBeat;
                double finalEnd = crossfadeDragPair_.endBeat;
                const auto wfArea = extentBounds().reduced(2, headerHeight() + 2);
                if (wfArea.getWidth() > 0) {
                    const double beatsPerPixel =
                        dragStartClipSnapshot_.placement.lengthBeats / wfArea.getWidth();
                    if (isIn) {
                        double px = juce::jmax(0.0, static_cast<double>(e.x - wfArea.getX()));
                        finalEnd = crossfadeDragPair_.startBeat + px * beatsPerPixel;
                    } else {
                        double px = juce::jmax(0.0, static_cast<double>(wfArea.getRight() - e.x));
                        finalStart = crossfadeDragPair_.endBeat - px * beatsPerPixel;
                    }
                }

                // Restore both clips to pre-drag state so the command captures
                // it as the undo state, then apply the final region undoably.
                auto& cm = ClipManager::getInstance();
                if (auto* c = cm.getClip(clipId_))
                    *c = dragStartClipSnapshot_;
                const ClipId otherId =
                    isIn ? crossfadeDragPair_.leftClipId : crossfadeDragPair_.rightClipId;
                if (auto* c = cm.getClip(otherId))
                    *c = crossfadeOtherSnapshot_;

                UndoManager::getInstance().executeCommand(std::make_unique<SetCrossfadeCommand>(
                    crossfadeDragPair_.leftClipId, crossfadeDragPair_.rightClipId, finalStart,
                    finalEnd, commitTempoBPM));
                break;
            }

            case DragMode::VolumeDrag: {
                // Restore all clips to pre-drag state for correct undo capture
                auto& cm = ClipManager::getInstance();
                if (volumeDragAdjustsGain_) {
                    commitGainDrag();
                    break;
                }
                const auto* current = cm.getClip(clipId_);
                float finalDB = current ? current->volumeDB : dragStartVolumeDB_;
                float dbDelta = finalDB - dragStartVolumeDB_;

                if (auto* c = cm.getClip(clipId_))
                    c->volumeDB = dragStartClipSnapshot_.volumeDB;
                for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                    if (auto* c = cm.getClip(cid))
                        c->volumeDB = snap.volumeDB;
                }

                bool isMulti = !dragStartSelectedFadeSnapshots_.empty();
                if (isMulti)
                    UndoManager::getInstance().beginCompoundOperation("Adjust Volumes");

                cm.setClipVolumeDB(clipId_, finalDB);
                auto cmd = std::make_unique<SetVolumeCommand>(clipId_, dragStartClipSnapshot_);
                UndoManager::getInstance().executeCommand(std::move(cmd));

                for (auto& [cid, snap] : dragStartSelectedFadeSnapshots_) {
                    float otherDB = juce::jlimit(-100.0f, 0.0f, snap.volumeDB + dbDelta);
                    cm.setClipVolumeDB(cid, otherDB);
                    auto otherCmd = std::make_unique<SetVolumeCommand>(cid, snap);
                    UndoManager::getInstance().executeCommand(std::move(otherCmd));
                }

                if (isMulti)
                    UndoManager::getInstance().endCompoundOperation();
                dragStartSelectedFadeSnapshots_.clear();
                break;
            }

            case DragMode::StretchRight: {
                stretchThrottle_.reset();

                const auto& startPlacement = dragStartClipSnapshot_.placement;
                double endBeats = startPlacement.startBeat + previewLengthBeats_;
                if (snaps)
                    endBeats = snapBeatsToGrid(endBeats);

                // Clamp stretch ratio
                double stretchRatio =
                    (endBeats - startPlacement.startBeat) / startPlacement.lengthBeats;
                stretchRatio = juce::jlimit(0.25, 4.0, stretchRatio);
                const double finalLengthBeats = startPlacement.lengthBeats * stretchRatio;
                double newSpeedRatio = dragStartSpeedRatio_ / stretchRatio;

                // Restore original state for undo capture, then apply final
                double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                auto& cm = ClipManager::getInstance();
                if (auto* clip = cm.getClip(clipId_)) {
                    if (clip->isMidi()) {
                        clip->midiNotes = dragStartClipSnapshot_.midiNotes;
                        ClipOperations::stretchMidiNotes(*clip, stretchRatio);
                        ClipOperations::resizeContainerFromRightBeats(*clip, finalLengthBeats,
                                                                      tempo);
                    } else {
                        ClipOperations::stretchAbsolute(*clip, newSpeedRatio, finalLengthBeats,
                                                        tempo);
                    }
                    cm.forceNotifyClipPropertyChanged(clipId_);
                }

                // Register with undo system (beforeState saved at mouseDown)
                auto cmd = std::make_unique<StretchClipCommand>(clipId_, dragStartClipSnapshot_);
                UndoManager::getInstance().executeCommand(std::move(cmd));
                break;
            }

            case DragMode::StretchLeft: {
                stretchThrottle_.reset();

                const auto& startPlacement = dragStartClipSnapshot_.placement;
                const double endBeats = startPlacement.endBeat();
                double finalStartBeats = previewStartBeats_;
                if (snaps)
                    finalStartBeats = snapBeatsToGrid(finalStartBeats);

                // Clamp stretch ratio
                double stretchRatio = (endBeats - finalStartBeats) / startPlacement.lengthBeats;
                stretchRatio = juce::jlimit(0.25, 4.0, stretchRatio);
                const double finalLengthBeats = startPlacement.lengthBeats * stretchRatio;
                double newSpeedRatio = dragStartSpeedRatio_ / stretchRatio;

                // Apply final values
                double tempoLeft = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                auto& cm = ClipManager::getInstance();
                if (auto* clip = cm.getClip(clipId_)) {
                    if (clip->isMidi()) {
                        clip->midiNotes = dragStartClipSnapshot_.midiNotes;
                        ClipOperations::stretchMidiNotes(*clip, stretchRatio);
                        ClipOperations::setBeatPlacement(*clip, endBeats - finalLengthBeats,
                                                         finalLengthBeats, tempoLeft);
                    } else {
                        ClipOperations::stretchAbsoluteFromLeft(
                            *clip, newSpeedRatio, finalLengthBeats, endBeats, tempoLeft);
                    }
                    cm.forceNotifyClipPropertyChanged(clipId_);
                }

                // Register with undo system (beforeState saved at mouseDown)
                auto cmd = std::make_unique<StretchClipCommand>(clipId_, dragStartClipSnapshot_);
                UndoManager::getInstance().executeCommand(std::move(cmd));
                break;
            }

            default:
                break;
        }
        // The commit may have destroyed this component (see SafePointer above);
        // touch no members after this point if it did.
        if (safeThis == nullptr)
            return;
        isCommitting_ = false;
    } else {
        // No drag occurred — if this was a plain click on a multi-selected clip,
        // reduce to single selection (standard DAW behavior)
        if (shouldDeselectOnMouseUp_) {
            auto& sm = SelectionManager::getInstance();
            sm.selectClip(clipId_);
            isSelected_ = true;

            if (onClipSelected) {
                onClipSelected(clipId_);
            }
        }

        dragMode_ = DragMode::None;
        isDragging_ = false;
    }

    shouldDeselectOnMouseUp_ = false;

    // Gesture over: the pre-drag cursor may be stale for wherever the mouse
    // ended up (#1720). mouseIsOver_ still gates this inside the helper.
    refreshHoverFromMouse();
}

juce::String ClipComponent::getTooltip() {
    using Zone = interaction::ClipZone;
    const auto* clip = getClipInfo();
    if (clip == nullptr)
        return {};
    const auto* track = TrackManager::getInstance().getTrack(clip->trackId);
    if (track != nullptr && track->frozen &&
        TrackContentPanel::zoneMode() != interaction::ZoneMode::Range)
        return helpText("Click to select the clip. The track is frozen, so you cannot edit it. "
                        "Right-click for its menu.");

    const auto at = getMouseXYRelative();
    const bool araPlayed = clip->isAudio() && magda::araPluginForClip(clipId_).has_value();
    switch (interaction::clipHit(at.x, at.y, makeHitSnapshot()).zone) {
        case Zone::FadeIn:
            return computeEffectiveFades(*clip).xfIn
                       ? "Crossfade: drag to change how much the clip overlaps the previous clip. "
                         "Shift-click to change the shape."
                       : "Fade in: drag to change its length. Shift-click to change its shape.";
        case Zone::FadeOut:
            return computeEffectiveFades(*clip).xfOut
                       ? "Crossfade: drag to change how much the clip overlaps the next clip. "
                         "Shift-click to change the shape."
                       : "Fade out: drag to change its length. Shift-click to change its shape.";
        case Zone::Volume:
            return "Volume of the clip: drag up or down. Shift-drag to change the gain.";
        case Zone::EdgeLeft:
            return helpText(araPlayed ? "Drag to change where the clip starts. Press Alt while "
                                        "dragging to ignore the grid."
                                      : "Drag to change where the clip starts. Shift-drag to "
                                        "stretch the clip. Press Alt while dragging to ignore the "
                                        "grid.");
        case Zone::EdgeRight:
            return helpText(araPlayed ? "Drag to change where the clip ends. Press Alt while "
                                        "dragging to ignore the grid."
                                      : "Drag to change where the clip ends. Shift-drag to stretch "
                                        "the clip. Press Alt while dragging to ignore the grid.");
        case Zone::LowerHalf:
            return "Drag to select a time range. Double-click to open or close the clip editor. "
                   "Right-click for the clip menu.";
        case Zone::Body:
            break;
    }
    // The copy modifier can be changed in Preferences.
    const bool altCopies = GestureRouter::getInstance().isDuplicateOnDrag(
        GestureContext::Arrangement, juce::ModifierKeys(juce::ModifierKeys::altModifier));
    return helpText(altCopies
                        ? "Drag to move the clip. Alt-drag to copy it. Press Alt while dragging "
                          "to ignore the grid. Cmd-click to select "
                          "several clips. Double-click to open or close the clip editor. "
                          "Right-click for the clip menu."
                        : "Drag to move the clip. Press Alt while dragging to ignore the grid. "
                          "Cmd-click to select several clips. "
                          "Double-click to open or close the clip editor. Right-click for "
                          "the clip menu.");
}

void ClipComponent::mouseMove(const juce::MouseEvent& e) {
    bool wasHoverLeft = hoverLeftEdge_;
    bool wasHoverRight = hoverRightEdge_;
    bool wasHoverFadeIn = hoverFadeIn_;
    bool wasHoverFadeOut = hoverFadeOut_;
    bool wasHoverVolume = hoverVolumeHandle_;

    bool wasHoverLowerZone = hoverLowerZone_;

    // Zone model lives in the shared hit tester (#1719). Notes on the zones:
    // the lower half (away from the resize edges) is the time-selection zone
    // — when a time selection covers this point hitTest() makes the clip
    // transparent, so the panel handles the grab/resize cursor there. Fade
    // and volume handles exist on selected audio clips only.
    const auto hit = interaction::clipHit(e.x, e.y, makeHitSnapshot());
    hoverLeftEdge_ = hit.onLeftEdge;
    hoverRightEdge_ = hit.onRightEdge;
    hoverLowerZone_ = hit.lowerHalf;
    hoverFadeIn_ = hit.onFadeIn;
    hoverFadeOut_ = hit.onFadeOut;
    hoverVolumeHandle_ = hit.onVolume;

    // Always update cursor to check modifier-driven tools.
    updateCursor(e.mods);

    if (hoverLeftEdge_ != wasHoverLeft || hoverRightEdge_ != wasHoverRight ||
        hoverFadeIn_ != wasHoverFadeIn || hoverFadeOut_ != wasHoverFadeOut ||
        hoverVolumeHandle_ != wasHoverVolume || hoverLowerZone_ != wasHoverLowerZone) {
        repaint();
    }
}

void ClipComponent::mouseEnter(const juce::MouseEvent& e) {
    mouseIsOver_ = true;
    startTimer(50);
    updateCursor(e.mods);
    repaintVolumeHandle();  // entering with Shift held shows the diamond
}

void ClipComponent::mouseExit(const juce::MouseEvent& /*e*/) {
    mouseIsOver_ = false;
    hoverLeftEdge_ = false;
    hoverRightEdge_ = false;
    hoverFadeIn_ = false;
    hoverFadeOut_ = false;
    hoverVolumeHandle_ = false;
    hoverLowerZone_ = false;
    updateCursor();
    repaint();
}

void ClipComponent::modifierKeysChanged(const juce::ModifierKeys& mods) {
    // Modifier tools (Alt copy, Cmd+Alt blade, Shift+Ctrl erase, Shift
    // stretch) must swap the cursor without waiting for a mouse move
    // (#1720). The hover flags don't depend on modifiers, so re-running the
    // cursor table is enough. During a drag the gesture owns the cursor.
    if (mouseIsOver_ && !juce::Component::isMouseButtonDownAnywhere())
        updateCursor(mods);
    updateDragCursor(mods);
    if (isDragging_)
        interaction::replayDrag();
    if (mouseIsOver_)
        repaintVolumeHandle();
    juce::Component::modifierKeysChanged(mods);
}

void ClipComponent::refreshHoverFromMouse() {
    if (!mouseIsOver_ || juce::Component::isMouseButtonDownAnywhere())
        return;

    const auto pos = getMouseXYRelative();
    const auto hit = interaction::clipHit(pos.x, pos.y, makeHitSnapshot());
    hoverLeftEdge_ = hit.onLeftEdge;
    hoverRightEdge_ = hit.onRightEdge;
    hoverLowerZone_ = hit.lowerHalf;
    hoverFadeIn_ = hit.onFadeIn;
    hoverFadeOut_ = hit.onFadeOut;
    hoverVolumeHandle_ = hit.onVolume;
    updateCursor(juce::ModifierKeys::getCurrentModifiers());
    repaint();
}

void ClipComponent::mouseDoubleClick(const juce::MouseEvent& /*e*/) {
    if (onClipDoubleClicked) {
        onClipDoubleClicked(clipId_);
    }
}

// ============================================================================
// ClipManagerListener
// ============================================================================

void ClipComponent::clipsChanged() {
    // Ignore updates while dragging to prevent flicker
    if (isDragging_) {
        return;
    }

    // Clip may have been deleted
    const auto* clip = getClipInfo();
    if (!clip) {
        // This clip was deleted - parent should remove this component
        return;
    }
    repaint();
}

void ClipComponent::clipPropertyChanged(ClipId clipId) {
    // Ignore updates while dragging to prevent flicker
    if (isDragging_) {
        return;
    }

    if (clipId == clipId_) {
        syncGainEnvelope();
        repaint();
        return;
    }

    // A same-track audio neighbour's geometry drives this clip's crossfade
    // rendering (#1499): moving it out of (or into) the overlap must refresh
    // the fade display here, not just on the moved clip.
    const auto* clip = getClipInfo();
    if (clip && clip->isAudio()) {
        const auto* other = ClipManager::getInstance().getClip(clipId);
        if (other && other->isAudio() && other->trackId == clip->trackId)
            repaint();
    }
}

void ClipComponent::clipSelectionChanged(ClipId clipId) {
    // Ignore updates while dragging to prevent flicker
    if (isDragging_) {
        return;
    }

    bool wasSelected = isSelected_;
    // Check both single clip selection and multi-clip selection
    isSelected_ = (clipId == clipId_) || SelectionManager::getInstance().isClipSelected(clipId_);

    if (wasSelected != isSelected_) {
        repaint();
    }
}

// ============================================================================
// Selection
// ============================================================================

void ClipComponent::setExtent(juce::Rectangle<int> extent) {
    constexpr int margin = HorizontalMapping::offscreenMargin;
    const int parentWidth = getParentComponent() != nullptr ? getParentWidth() : extent.getRight();
    const int left = juce::jlimit(-margin, parentWidth + margin, extent.getX());
    const int right = juce::jlimit(left + 1, parentWidth + margin + 1, extent.getRight());

    const int cut = left - extent.getX();
    const bool extentChanged = cut != cutLeft_ || extent.getWidth() != extentWidth_;
    cutLeft_ = cut;
    extentWidth_ = extent.getWidth();

    const juce::Rectangle<int> visible(left, extent.getY(), right - left, extent.getHeight());
    if (visible != getBounds()) {
        setBounds(visible);
    } else if (extentChanged) {
        // Same window over a different part of the clip: nothing else repaints it.
        syncGainEnvelope();
        repaint();
    }
}

juce::Rectangle<int> ClipComponent::coveringRangeBounds(const BeatRange& range,
                                                        juce::Rectangle<int> bounds) const {
    if (parentPanel_ == nullptr)
        return {};
    const int clipLeft = getX();
    const int from = parentPanel_->beatsToPixel(range.start.value) - clipLeft;
    const int to = parentPanel_->beatsToPixel(range.end.value) - clipLeft;
    return bounds.getIntersection(
        juce::Rectangle<int>(from, bounds.getY(), juce::jmax(1, to - from), bounds.getHeight()));
}

namespace {

/// Repaint only when the ranges actually moved: these are pushed on every lane
/// update, most of which change nothing.
bool sameRanges(const std::vector<BeatRange>& a, const std::vector<BeatRange>& b) {
    const auto samePair = [](const auto& pair) {
        constexpr double tolBeats = 1e-6;
        const auto& [lhs, rhs] = pair;
        return std::abs(lhs.start.value - rhs.start.value) < tolBeats &&
               std::abs(lhs.end.value - rhs.end.value) < tolBeats;
    };
    return a.size() == b.size() && std::ranges::all_of(std::views::zip(a, b), samePair);
}

}  // namespace

void ClipComponent::setBothPlayRanges(std::vector<BeatRange> ranges) {
    if (sameRanges(ranges, bothPlayRanges_))
        return;
    bothPlayRanges_ = std::move(ranges);
    repaint();
}

void ClipComponent::setShowThroughRanges(std::vector<BeatRange> ranges) {
    if (sameRanges(ranges, showThroughRanges_))
        return;
    showThroughRanges_ = std::move(ranges);
    repaint();
}

void ClipComponent::setSelected(bool selected) {
    if (isSelected_ != selected) {
        isSelected_ = selected;
        // Selection changes the hit zones under a stationary mouse (fade and
        // volume handles appear, the body becomes grabbable) — re-derive the
        // hover flags and cursor instead of waiting for a mouse move (#1720).
        refreshHoverFromMouse();
        repaint();
    }
}

void ClipComponent::setMarqueeHighlighted(bool highlighted) {
    if (isMarqueeHighlighted_ != highlighted) {
        isMarqueeHighlighted_ = highlighted;
        repaint();
    }
}

bool ClipComponent::isPartOfMultiSelection() const {
    auto& selectionManager = SelectionManager::getInstance();
    return selectionManager.getSelectedClipCount() > 1 && selectionManager.isClipSelected(clipId_);
}

// ============================================================================
// Helpers
// ============================================================================

bool ClipComponent::isOnLeftEdge(int x) const {
    return x < extentBounds().getX() + RESIZE_HANDLE_WIDTH;
}

bool ClipComponent::isOnRightEdge(int x) const {
    return x > extentBounds().getRight() - RESIZE_HANDLE_WIDTH;
}

// The fade/volume handle geometry lives in the shared hit tester (#1721);
// these delegate so gesture dispatch and the cursor share one zone model.
// The raw (selection-ungated) variants match the historical predicates —
// callers apply their own isSelected_ gates.
bool ClipComponent::isOnFadeInHandle(int x, int y) const {
    return interaction::clipFadeInHandleHit(x, y, makeHitSnapshot());
}

bool ClipComponent::isOnFadeOutHandle(int x, int y) const {
    return interaction::clipFadeOutHandleHit(x, y, makeHitSnapshot());
}

interaction::ClipSnapshot ClipComponent::makeHitSnapshot() const {
    interaction::ClipSnapshot s;
    s.left = extentBounds().getX();
    s.width = extentBounds().getWidth();
    s.height = getHeight();
    s.selected = isSelected_;
    s.zones = TrackContentPanel::zoneMode();

    const auto* clip = getClipInfo();
    s.isAudio = clip != nullptr && clip->isAudio();
    if (s.isAudio) {
        const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
        s.clipLengthSeconds = clip->getTimelineLength(tempo);
        const auto fades = computeEffectiveFades(*clip);
        s.fadeInSeconds = fades.fadeInSeconds;
        s.fadeOutSeconds = fades.fadeOutSeconds;
        s.volumeGainLinear = juce::Decibels::decibelsToGain(clip->volumeDB);
        s.volumeLineShown = !clip->gainEnvelopeShown;
        s.mixHandles = !magda::araPluginForClip(clip->id).has_value();
    }
    return s;
}

bool ClipComponent::placesOnDrop() const {
    // A copy drag leaves its source where it is.
    return isDragging_ && !isDuplicating_ &&
           (dragMode_ == DragMode::Move || dragMode_ == DragMode::ResizeLeft ||
            dragMode_ == DragMode::ResizeRight);
}

bool ClipComponent::updateDragCursor(const juce::ModifierKeys& mods) {
    const bool placing = placesOnDrop();
    const bool keeps = placing && mods.isCommandDown();
    if (keeps != dropKeepsOverlap_) {
        dropKeepsOverlap_ = keeps;
        const auto* clip = getClipInfo();
        if (parentPanel_ != nullptr && clip != nullptr)
            parentPanel_->repaintClipsOnTrack(clip->trackId);
    }
    if (isDragging_ && isDuplicating_) {
        setMouseCursor(interaction::toJuceCursor(isDuplicatingGhost_
                                                     ? interaction::CursorKind::GhostCopy
                                                     : interaction::CursorKind::Copying));
        return true;
    }
    if (!placing)
        return false;
    if (mods.isCommandDown())
        setMouseCursor(interaction::toJuceCursor(interaction::CursorKind::Overlap));
    else if (parentPanel_ != nullptr && parentPanel_->isCopyingMultipleClips())
        setMouseCursor(interaction::toJuceCursor(interaction::CursorKind::Copying));
    else
        updateCursor(mods.withoutFlags(juce::ModifierKeys::altModifier));  // not a copy
    return true;
}

void ClipComponent::updateCursor(const juce::ModifierKeys& mods) {
    // Cursor policy lives in the shared hit tester's table (#1719); the
    // hover flags were derived from the same hit test in mouseMove, so the
    // cursor always matches what a click here would do.
    const auto* clip = getClipInfo();
    const auto* track =
        clip != nullptr ? TrackManager::getInstance().getTrack(clip->trackId) : nullptr;

    interaction::ClipHit hit;
    // A frozen track's clips can be selected but not edited.
    if (track == nullptr || !track->frozen) {
        hit.onLeftEdge = hoverLeftEdge_;
        hit.onRightEdge = hoverRightEdge_;
        hit.onFadeIn = hoverFadeIn_;
        hit.onFadeOut = hoverFadeOut_;
        hit.onVolume = hoverVolumeHandle_;
        hit.zones = TrackContentPanel::zoneMode();
    }
    hit.lowerHalf = hoverLowerZone_;

    const bool isClipSelected = SelectionManager::getInstance().isClipSelected(clipId_);
    setMouseCursor(interaction::toJuceCursor(
        interaction::clipCursor(hit, isClipSelected, interaction::ModifierSnapshot::from(mods))));
}

const ClipInfo* ClipComponent::getClipInfo() const {
    return ClipManager::getInstance().getClip(clipId_);
}

void ClipComponent::showContextMenu() {
    auto& clipManager = ClipManager::getInstance();
    auto& selectionManager = SelectionManager::getInstance();

    // Get selection state
    bool hasSelection = selectionManager.getSelectedClipCount() > 0;
    bool isMultiSelection = selectionManager.getSelectedClipCount() > 1;
    bool isThisClipSelected = selectionManager.isClipSelected(clipId_);

    // If right-clicking on an unselected clip, select it first
    if (!isThisClipSelected) {
        selectionManager.selectClip(clipId_);
        hasSelection = true;
        isMultiSelection = false;
    }

    // Check if track is frozen — disable destructive editing if so
    const auto* clipForMenu = getClipInfo();
    bool isFrozen = false;
    if (clipForMenu) {
        auto* ti = TrackManager::getInstance().getTrack(clipForMenu->trackId);
        isFrozen = ti && ti->frozen;
    }
    bool canEdit = hasSelection && !isFrozen;

    // Chord progression clips get a trimmed menu: no audio slicing, automation
    // duplicates, render, bounce, transcribe, or MIDI-library save.
    const bool isChord = clipForMenu && isChordClip(*clipForMenu);

    // Eligible destinations for "Send Progression to Track" (chord clips only):
    // regular hybrid tracks, which can host the baked MIDI clip. Captured below
    // so the async handler can map menu IDs back to track IDs.
    std::vector<TrackId> progressionTargets;
    if (isChord && !isMultiSelection) {
        for (const auto& t : TrackManager::getInstance().getTracks())
            if (t.type == TrackType::Media)
                progressionTargets.push_back(t.id);
    }

    // "Duplicate Time Selection" is enabled when an active, visible time
    // selection exists — mirrors the gate Cmd+D uses in MainWindowCommands
    // and the empty-area menu in TrackContentPanel.
    bool hasTimeSelection = false;
    if (parentPanel_ && parentPanel_->getTimelineController()) {
        const auto& sel = parentPanel_->getTimelineController()->getState().selection;
        hasTimeSelection = sel.isVisuallyActive();
    }

    juce::PopupMenu menu;

    // Copy/Cut/Paste
    menu.addItem(1, "Copy", hasSelection);  // Copy is always allowed
    menu.addItem(2, "Cut", canEdit);
    menu.addItem(3, "Paste", !isFrozen);
    menu.addSeparator();

    // Bake the progression onto a regular track as a plain MIDI clip (#1503).
    if (isChord && !isMultiSelection) {
        juce::PopupMenu targetMenu;
        const auto& tracks = TrackManager::getInstance().getTracks();
        int idx = 0;
        for (const auto targetId : progressionTargets) {
            juce::String label = "Track " + juce::String(targetId);
            for (const auto& t : tracks)
                if (t.id == targetId) {
                    label = t.name.isNotEmpty() ? t.name : label;
                    break;
                }
            targetMenu.addItem(kProgressionTargetBaseId + idx, label);
            ++idx;
        }
        menu.addSubMenu("Send Progression to Track", targetMenu, !progressionTargets.empty());
        menu.addSeparator();
    }

    // Duplicate
    menu.addItem(4, "Duplicate", canEdit);
    if (!isChord) {
        menu.addItem(18, "Duplicate With Automation", canEdit);
        menu.addItem(19, "Duplicate Without Automation", canEdit);
        menu.addItem(17, "Duplicate Time Selection", !isFrozen && hasTimeSelection);
        // Ghost clips: the copy joins the source's link group and mirrors
        // its content; Make Unique detaches a member from its group.
        menu.addItem(25, "Duplicate as Ghost", canEdit);
        if (clipManager.isGhostClip(clipId_))
            menu.addItem(26, "Make Unique", canEdit);
    }
    menu.addSeparator();

    // Split / Trim
    menu.addItem(5, "Split / Trim", canEdit);

    // Slice operations. In-place slicing applies to the whole selection (each
    // selected audio clip is sliced); the "to Drum Grid" variants stay single
    // clip, since each would spawn its own drum-grid track.
    bool canSliceAtMarkers = false;       // single audio clip with warp markers
    bool canSliceAtGrid = false;          // single audio clip, grid snap active
    bool canSliceAtMarkersMulti = false;  // every selected clip is audio + warp
    bool canSliceAtGridMulti = false;     // every selected clip is audio, grid on
    if (!isChord && canEdit) {
        double gridInterval = 0.0;
        if (parentPanel_ && parentPanel_->getTimelineController())
            gridInterval = parentPanel_->getTimelineController()->getState().getSnapInterval();
        auto hasWarpMarkers = [](const ClipInfo* c, ClipId id) {
            return c && c->isAudio() && magda::audioEventRef(*c).warpEnabled &&
                   getClipWarpMarkers(id).size() > 2;
        };

        if (isMultiSelection) {
            bool allAudio = true;
            bool anyWarp = false;
            for (auto cid : selectionManager.getSelectedClips()) {
                const auto* c = clipManager.getClip(cid);
                if (!c || !c->isAudio()) {
                    allAudio = false;
                    break;
                }
                if (hasWarpMarkers(c, cid))
                    anyWarp = true;
            }
            canSliceAtMarkersMulti = allAudio && anyWarp;
            canSliceAtGridMulti = allAudio && gridInterval > 0.0;
        } else {
            const auto* singleClip = getClipInfo();
            if (singleClip && singleClip->isAudio()) {
                canSliceAtMarkers = hasWarpMarkers(singleClip, clipId_);
                canSliceAtGrid = gridInterval > 0.0;
            }
        }
    }
    if (!isChord) {
        menu.addItem(13, "Slice at Warp Markers In Place",
                     canSliceAtMarkers || canSliceAtMarkersMulti);
        menu.addItem(15, "Slice at Warp Markers to Drum Grid", canSliceAtMarkers);
        menu.addItem(14, "Slice at Grid In Place", canSliceAtGrid || canSliceAtGridMulti);
        menu.addItem(16, "Slice at Grid to Drum Grid", canSliceAtGrid);
    }
    menu.addSeparator();

    // Loop-record takes: pick which captured pass plays back. Single audio clip
    // with more than one take only. IDs 300+ (one per take).
    {
        const auto* takeClip = isMultiSelection ? nullptr : getClipInfo();
        if (takeClip && takeClip->isAudio() && takeClip->audio().takes.size() > 1) {
            juce::PopupMenu takesMenu;
            const auto& takes = takeClip->audio().takes;
            for (int i = 0; i < static_cast<int>(takes.size()); ++i)
                takesMenu.addItem(kTakeMenuBaseId + i, "Take " + juce::String(i + 1), canEdit,
                                  i == takeClip->audio().currentTakeIndex);
            menu.addSubMenu("Takes", takesMenu, canEdit);
            menu.addSeparator();
        }
    }

    if (!isChord) {
        bool canEditExternally = false;
        if (!isMultiSelection && canEdit) {
            const auto* singleClip = getClipInfo();
            canEditExternally =
                singleClip && singleClip->isAudio() &&
                juce::File(magda::audioEventRef(*singleClip).sourceFilePath()).existsAsFile();
        }
        menu.addItem(21, "Edit in External Editor", canEditExternally);

        // Transcribe to MIDI (audio clips only; needs the bundled model)
        bool canTranscribe = false;
        if (!isMultiSelection && canEdit) {
            const auto* singleClip = getClipInfo();
            canTranscribe =
                singleClip && singleClip->isAudio() &&
                juce::File(magda::audioEventRef(*singleClip).sourceFilePath()).existsAsFile() &&
                magda::transcription::TranscriptionService::getInstance().isAvailable();
        }
        // Plain MIDI stays on one channel; pitch glides make the clip MPE (#3771).
        {
            juce::PopupMenu transcribeMenu;
            transcribeMenu.addItem(29, "Plain MIDI");
            transcribeMenu.addItem(22, "With Pitch Glides (MPE)");
            menu.addSubMenu("Transcribe to MIDI", transcribeMenu, canTranscribe);
        }

        // Split into stems (#1288): audio clips only, one item per engine.
        {
            bool canSplit = false;
            if (!isMultiSelection && canEdit) {
                const auto* singleClip = getClipInfo();
                canSplit =
                    singleClip && singleClip->isAudio() &&
                    juce::File(magda::audioEventRef(*singleClip).sourceFilePath()).existsAsFile();
            }
            auto& stemService = magda::stems::StemSeparationService::getInstance();
            juce::PopupMenu stemMenu;
            stemMenu.addItem(50, "Harmonic / Percussive (HPSS)",
                             canSplit &&
                                 stemService.isEngineAvailable(
                                     magda::stems::StemSeparationService::Engine::Hpss) &&
                                 !stemService.isBusy());
            // Demucs needs the ONNX backend (not built on Intel macOS) and
            // its weights. Backend-but-no-weights stays clickable: the
            // action deep-links to the download page ("..." marks it).
            if (magda::stems::DemucsSeparator::backendAvailable()) {
                const bool demucsInstalled = stemService.isEngineAvailable(
                    magda::stems::StemSeparationService::Engine::Demucs);
                stemMenu.addItem(51,
                                 juce::String("Vocals / Drums / Bass / Other (Demucs)") +
                                     (demucsInstalled ? "" : "..."),
                                 canSplit && !stemService.isBusy());
                const bool spleeterInstalled = stemService.isEngineAvailable(
                    magda::stems::StemSeparationService::Engine::Spleeter);
                stemMenu.addItem(52,
                                 juce::String("Vocals / Accompaniment (Spleeter)") +
                                     (spleeterInstalled ? "" : "..."),
                                 canSplit && !stemService.isBusy());
            }
            menu.addSubMenu("Split into Stems", stemMenu, canSplit);
        }
        menu.addSeparator();
    }

    // A join that cannot run says why when chosen (#3652).
    menu.addItem(8, "Join Clips", selectionManager.getSelectedClipCount() >= 2 && !isFrozen);
    menu.addSeparator();

    // Crossfades (#1499): create at a butt joint / remove an existing one
    {
        bool hasXfadeIn = false;
        bool hasXfadeOut = false;
        bool canXfadePrev = false;
        bool canXfadeNext = false;
        if (!isMultiSelection && canEdit && clipForMenu && clipForMenu->isAudio()) {
            hasXfadeIn = clipManager.getCrossfadeAtStart(clipId_).has_value();
            hasXfadeOut = clipManager.getCrossfadeAtEnd(clipId_).has_value();
            canXfadePrev = !hasXfadeIn && findCrossfadeNeighbour(true) != INVALID_CLIP_ID;
            canXfadeNext = !hasXfadeOut && findCrossfadeNeighbour(false) != INVALID_CLIP_ID;
        }
        if (canXfadePrev || canXfadeNext || hasXfadeIn || hasXfadeOut) {
            if (canXfadePrev)
                menu.addItem(45, "Crossfade with Previous Clip");
            if (canXfadeNext)
                menu.addItem(46, "Crossfade with Next Clip");
            if (hasXfadeIn)
                menu.addItem(47, "Remove Start Crossfade");
            if (hasXfadeOut)
                menu.addItem(48, "Remove End Crossfade");
            menu.addSeparator();
        }
    }

    // Playing through an overlap (#2003). Shown only where there IS an overlap,
    // since that is the only place it means anything, and offered for MIDI as
    // well as audio — unlike a crossfade, which needs two waveforms.
    const bool overlapsAnotherClip = [&] {
        if (clipForMenu == nullptr || clipForMenu->view != ClipView::Arrangement)
            return false;
        const double start = clipForMenu->placement.startBeat;
        const double end = clipForMenu->placement.endBeat();
        for (ClipId other :
             clipManager.getClipsOnTrack(clipForMenu->trackId, ClipView::Arrangement)) {
            if (other == clipId_)
                continue;
            const auto* otherClip = clipManager.getClip(other);
            if (otherClip == nullptr)
                continue;
            if (otherClip->placement.startBeat < end && start < otherClip->placement.endBeat())
                return true;
        }
        return false;
    }();

    if (!isMultiSelection && canEdit && overlapsAnotherClip) {
        menu.addItem(53, "Play Through Overlap", true, clipForMenu->overlapPlaysBoth);
        menu.addSeparator();
    }

    if (!isMultiSelection && clipForMenu && clipForMenu->isAudio()) {
        menu.addItem(54, "Show Gain Envelope", !magda::araPluginForClip(clipForMenu->id),
                     clipForMenu->gainEnvelopeShown);
        menu.addSeparator();
    }

    // Enable/disable (#1736): disabled clips do not play.
    if (clipForMenu)
        menu.addItem(27, clipForMenu->enabled ? "Disable Clip" : "Enable Clip", canEdit);

    // Delete
    menu.addItem(6, "Delete", canEdit);
    menu.addSeparator();

    // Quantize (MIDI clips only)
    {
        bool hasMidi = false;
        bool canSaveMidi = false;
        bool canRenderMidiLoop = false;
        if (isMultiSelection) {
            for (auto cid : selectionManager.getSelectedClips()) {
                auto* c = clipManager.getClip(cid);
                if (c && c->isMidi() && !c->midiNotes.empty())
                    hasMidi = true;
                if (c && c->isMidi() && clipManager.canSaveClipToLibrary(cid))
                    canSaveMidi = true;
            }
        } else {
            const auto* ci = getClipInfo();
            hasMidi = ci && ci->isMidi() && !ci->midiNotes.empty();
            canSaveMidi = ci && ci->isMidi() && clipManager.canSaveClipToLibrary(ci->id);
            canRenderMidiLoop = ci && ci->isMidi() && ci->midiFold().loops();
        }

        if (hasMidi) {
            // Progressions (chord-track clips) save to the library too — their
            // chords round-trip as CHORD: markers — so the Save item is shown
            // for every MIDI clip. Extracting chords onto the chord track only
            // makes sense for clips that aren't already on it.
            menu.addItem(
                20, isMultiSelection ? "Save MIDI Clips to Library" : "Save MIDI Clip to Library",
                canSaveMidi);
            if (!isChord) {
                juce::PopupMenu extractMenu;
                extractMenu.addItem(23, "Append");
                extractMenu.addItem(24, "Replace Chord Track");
                menu.addSubMenu("Extract Chords to Chord Track", extractMenu);
            }
            menu.addSeparator();

            juce::PopupMenu quantizeMenu;

            // "Current Grid" option (IDs 97-99)
            bool hasGrid = false;
            if (parentPanel_ && parentPanel_->getTimelineController()) {
                const auto& state = parentPanel_->getTimelineController()->getState();
                double gridBeats = GridConstants::computeGridInterval(
                    state.display.gridQuantize, state.zoom.horizontalZoom,
                    state.tempo.beatsPerBar(), state.tempo.signatureBeatLength(), 50);
                hasGrid = gridBeats > 0.0;
            }
            {
                juce::PopupMenu modeMenu;
                modeMenu.addItem(97, "Start");
                modeMenu.addItem(98, "Length");
                modeMenu.addItem(99, "Start & Length");
                quantizeMenu.addSubMenu("Current Grid", modeMenu, canEdit && hasGrid);
            }
            quantizeMenu.addSeparator();

            // Grid values in beats
            // Straight: 1/1=4, 1/2=2, 1/4=1, 1/8=0.5, 1/16=0.25, 1/32=0.125
            // Dotted (1.5x): 1/2.=3, 1/4.=1.5, 1/8.=0.75, 1/16.=0.375
            // Triplet (2/3x): 1/2T=4/3, 1/4T=2/3, 1/8T=1/3, 1/16T=1/6
            struct GridOption {
                const char* name;
                double beats;
            };
            // clang-format off
            const GridOption grids[] = {
                {"1/1",   4.0},    {"1/2",   2.0},    {"1/4",   1.0},
                {"1/8",   0.5},    {"1/16",  0.25},   {"1/32",  0.125},
                {"1/2.",  3.0},    {"1/4.",  1.5},
                {"1/8.",  0.75},   {"1/16.", 0.375},
                {"1/2T",  4.0/3},  {"1/4T",  2.0/3},
                {"1/8T",  1.0/3},  {"1/16T", 1.0/6},
            };
            // clang-format on

            // IDs: 100+ (14 grids x 3 modes)
            int itemId = 100;
            for (const auto& grid : grids) {
                juce::PopupMenu modeMenu;
                modeMenu.addItem(itemId++, "Start");
                modeMenu.addItem(itemId++, "Length");
                modeMenu.addItem(itemId++, "Start & Length");
                quantizeMenu.addSubMenu(grid.name, modeMenu, canEdit);
            }
            menu.addSubMenu("Quantize", quantizeMenu, canEdit);
            menu.addSeparator();
        }

        const bool canFlattenStack = !FlattenClipStackCommand::collectStack(clipId_).empty();
        if (canRenderMidiLoop || canFlattenStack) {
            // One entry for both jobs: unroll this clip's loop, or fold the
            // clips stacked with it into one (#2003).
            menu.addItem(28, canFlattenStack ? "Flatten Clips" : "Flatten MIDI Loop", canEdit);
            menu.addSeparator();
        }
    }

    // Render Clip(s) - available for audio clips (single or multi-selection)
    {
        bool allAudio = true;
        if (isMultiSelection) {
            for (auto cid : selectionManager.getSelectedClips()) {
                auto* c = clipManager.getClip(cid);
                if (!c || !c->isAudio()) {
                    allAudio = false;
                    break;
                }
            }
        } else {
            const auto* clipInfo = getClipInfo();
            allAudio = clipInfo && clipInfo->isAudio();
        }
        if (allAudio) {
            menu.addSeparator();
            menu.addItem(9, isMultiSelection ? "Render Selected Clip(s)" : "Render Selected Clip");
        }
    }

    // Render Time Selection - always available (not for chord progressions)
    if (!isChord) {
        bool hasTimeSelection = false;
        bool hasLoop = false;
        bool hasCursor = false;
        if (parentPanel_ && parentPanel_->getTimelineController()) {
            const auto& state = parentPanel_->getTimelineController()->getState();
            hasTimeSelection = state.selection.isActive() && !state.selection.visuallyHidden;
            hasLoop = state.loop.isValid();
            hasCursor = state.editCursorPosition >= 0.0;
        }
        menu.addItem(10, "Render Time Selection", hasTimeSelection);
        menu.addSeparator();
        menu.addItem(30, "Insert Time", hasTimeSelection);
        menu.addItem(31, "Duplicate Time Range", hasTimeSelection);
        menu.addItem(32, "Duplicate Loop Range", hasLoop);
        menu.addItem(33, "Split All Tracks at Cursor", hasCursor);

        // Range Editing submenu mirrors the Edit menu's Copy/Cut/Delete/Paste-Ripple set.
        const bool hasClipboard = ClipManager::getInstance().hasClipsInClipboard();
        juce::PopupMenu rangeMenu;
        rangeMenu.addItem(34, "Copy Time Range", hasTimeSelection);
        rangeMenu.addItem(35, "Cut Time Range", hasTimeSelection);
        rangeMenu.addItem(36, "Delete Time Range", hasTimeSelection);
        rangeMenu.addSeparator();
        rangeMenu.addItem(37, "Copy Loop Range", hasLoop);
        rangeMenu.addItem(38, "Cut Loop Range", hasLoop);
        rangeMenu.addItem(39, "Delete Loop Range", hasLoop);
        rangeMenu.addSeparator();
        rangeMenu.addItem(40, "Paste (Ripple)", hasClipboard);
        menu.addSubMenu("Range Editing", rangeMenu);
    }

    // Bounce operations (not for chord progressions)
    if (!isChord) {
        menu.addSeparator();

        // Bounce In Place: only for MIDI clips on tracks with an instrument
        bool canBounceInPlace = false;
        if (!isMultiSelection) {
            const auto* clipInfo = getClipInfo();
            if (clipInfo && clipInfo->isMidi()) {
                auto* trackInfo = TrackManager::getInstance().getTrack(clipInfo->trackId);
                canBounceInPlace = trackInfo && trackInfo->hasInstrument();
            }
        }
        menu.addItem(11, "Bounce In Place", canBounceInPlace && !isFrozen);

        // Bounce To New Track: available for any clip
        menu.addItem(12, "Bounce To New Track", hasSelection && !isFrozen);
    }

    // Show menu
    menu.showMenuAsync(juce::PopupMenu::Options(), [this,
                                                    safeThis =
                                                        juce::Component::SafePointer<ClipComponent>(
                                                            this),
                                                    progressionTargets, &clipManager,
                                                    &selectionManager](int result) {
        // The menu is modal-async: the clip (and its parent panel) can be
        // destroyed while it is open, e.g. a project load/close or track delete
        // rebuilds every clip via ClipManager::clearAllClips(). Bail before
        // touching any member — parentPanel_ would otherwise be a dangling
        // non-null pointer (crash in parentPanel_->getTempo()).
        if (safeThis == nullptr)
            return;

        if (result == 0)
            return;  // Cancelled

        // Loop-record take selection (IDs 300+): front the chosen pass as the
        // clip source and re-sync. ClipSynchronizer detects the source change,
        // rebuilds the clip, and re-attaches the take alternates.
        if (result >= kTakeMenuBaseId && result < kTakeMenuBaseId + kTakeMenuMaxItems) {
            const int takeIndex = result - kTakeMenuBaseId;
            auto* c = clipManager.getClip(clipId_);
            if (c && c->isAudio() && takeIndex >= 0 &&
                takeIndex < static_cast<int>(c->audio().takes.size())) {
                clipManager.setAudioClipCurrentTake(clipId_, takeIndex);
            }
            return;
        }

        // Send Progression to Track (IDs 400+): bake the chord progression onto
        // the chosen regular track as a plain MIDI clip.
        if (result >= kProgressionTargetBaseId &&
            result < kProgressionTargetBaseId + static_cast<int>(progressionTargets.size())) {
            const auto targetId =
                progressionTargets[static_cast<size_t>(result - kProgressionTargetBaseId)];
            sendProgressionToTrack(clipId_, targetId);
            return;
        }

        switch (result) {
            case 1: {  // Copy
                auto selectedClips = selectionManager.getSelectedClips();
                if (!selectedClips.empty()) {
                    clipManager.copyToClipboard(selectedClips);
                }
                break;
            }

            case 2: {  // Cut
                auto selectedClips = selectionManager.getSelectedClips();
                if (!selectedClips.empty()) {
                    clipManager.copyToClipboard(selectedClips);
                    if (selectedClips.size() > 1)
                        UndoManager::getInstance().beginCompoundOperation("Cut Clips");
                    for (auto clipId : selectedClips) {
                        auto cmd = std::make_unique<DeleteClipCommand>(clipId);
                        UndoManager::getInstance().executeCommand(std::move(cmd));
                    }
                    if (selectedClips.size() > 1)
                        UndoManager::getInstance().endCompoundOperation();
                    selectionManager.clearSelection();
                }
                break;
            }

            case 3: {  // Paste
                if (clipManager.hasClipsInClipboard()) {
                    auto selectedClips = selectionManager.getSelectedClips();
                    double pasteBeat = 0.0;
                    for (auto clipId : selectedClips) {
                        if (const auto* clip = clipManager.getClip(clipId))
                            pasteBeat = std::max(pasteBeat, clip->placement.endBeat());
                    }
                    TrackId contextTrackId = INVALID_TRACK_ID;
                    if (const auto* contextClip = clipManager.getClip(clipId_))
                        contextTrackId = contextClip->trackId;
                    const auto target =
                        resolvePasteTarget(ViewModeController::getInstance().getViewMode(),
                                           PasteTrackMode::PinToResolvedTrack,
                                           PasteInvocation::fromContextTrack(contextTrackId));
                    if (!target.ok)
                        break;
                    auto cmd =
                        std::make_unique<PasteClipCommand>(BeatPosition{pasteBeat}, target.trackId);
                    auto* cmdPtr = cmd.get();
                    UndoManager::getInstance().executeCommand(std::move(cmd));
                    const auto& pastedIds = cmdPtr->getPastedClipIds();
                    if (!pastedIds.empty()) {
                        std::unordered_set<ClipId> newSelection(pastedIds.begin(), pastedIds.end());
                        selectionManager.selectClips(newSelection);
                    }
                }
                break;
            }

            case 4: {  // Duplicate
                if (parentPanel_)
                    parentPanel_->duplicateSelectedArrangementClips(false);
                break;
            }

            case 18: {  // Duplicate With Automation
                if (parentPanel_)
                    parentPanel_->duplicateSelectedArrangementClips(true);
                break;
            }

            case 19: {  // Duplicate Without Automation
                if (parentPanel_)
                    parentPanel_->duplicateSelectedArrangementClips(false);
                break;
            }

            case 25: {  // Duplicate as Ghost
                if (parentPanel_)
                    parentPanel_->duplicateSelectedArrangementClips(false, true);
                break;
            }

            case 26: {  // Make Unique (detach from link group)
                std::vector<ClipId> targets;
                if (selectionManager.getSelectedClipCount() > 1 &&
                    selectionManager.isClipSelected(clipId_)) {
                    for (auto cid : selectionManager.getSelectedClips())
                        if (clipManager.isGhostClip(cid))
                            targets.push_back(cid);
                } else if (clipManager.isGhostClip(clipId_)) {
                    targets.push_back(clipId_);
                }
                if (targets.empty())
                    break;
                auto& undoManager = UndoManager::getInstance();
                const bool compound = targets.size() > 1;
                if (compound)
                    undoManager.beginCompoundOperation("Make Clips Unique");
                for (auto cid : targets)
                    undoManager.executeCommand(std::make_unique<MakeClipUniqueCommand>(cid));
                if (compound)
                    undoManager.endCompoundOperation();
                break;
            }

            case 27: {  // Enable/Disable Clip(s) (#1736)
                // Uniform set: the clicked clip decides the target state (the
                // same clip whose state decides the menu label), so a mixed
                // selection ends up uniform instead of each clip inverting.
                const auto* clicked = clipManager.getClip(clipId_);
                if (!clicked)
                    break;
                const bool newState = !clicked->enabled;
                std::vector<ClipId> targets;
                if (selectionManager.getSelectedClipCount() > 1 &&
                    selectionManager.isClipSelected(clipId_)) {
                    for (auto cid : selectionManager.getSelectedClips()) {
                        const auto* c = clipManager.getClip(cid);
                        if (c && c->enabled != newState)
                            targets.push_back(cid);
                    }
                } else {
                    targets.push_back(clipId_);
                }
                if (targets.empty())
                    break;
                auto& undoManager = UndoManager::getInstance();
                const bool compound = targets.size() > 1;
                if (compound)
                    undoManager.beginCompoundOperation(newState ? "Enable Clips" : "Disable Clips");
                for (auto cid : targets) {
                    undoManager.executeCommand(std::make_unique<SetClipPropertyCommand>(
                        cid, newState ? "Enable Clip" : "Disable Clip",
                        [newState](auto& manager, ClipId id) {
                            manager.setClipEnabled(id, newState);
                        }));
                }
                if (compound)
                    undoManager.endCompoundOperation();
                break;
            }

            case 54: {  // Gain envelope (#3064)
                if (const auto* clip = clipManager.getClip(clipId_))
                    clipManager.setGainEnvelopeShown(clipId_, !clip->gainEnvelopeShown);
                break;
            }

            case 53: {  // Play through overlap (#2003)
                const auto* clip = clipManager.getClip(clipId_);
                if (clip != nullptr)
                    clipManager.setOverlapPlaysBoth(clipId_, !clip->overlapPlaysBoth);
                break;
            }

            case 28: {  // Flatten (#1737 loop unroll, #2003 stack merge)
                const auto* clip = clipManager.getClip(clipId_);
                if (clip == nullptr || !clip->isMidi())
                    break;

                // Overlapping clips fold into one; otherwise this is the
                // single-clip loop unroll.
                if (!FlattenClipStackCommand::collectStack(clipId_).empty()) {
                    UndoManager::getInstance().executeCommand(
                        std::make_unique<FlattenClipStackCommand>(clipId_));
                } else if (clip->midiFold().loops()) {
                    UndoManager::getInstance().executeCommand(
                        std::make_unique<FlattenMidiClipCommand>(clipId_));
                }
                break;
            }

            case 20: {  // Save MIDI Clip(s) to Library
                if (selectionManager.getSelectedClipCount() > 1) {
                    bool anyFailed = false;
                    for (auto cid : selectionManager.getSelectedClips()) {
                        const auto* c = clipManager.getClip(cid);
                        if (c && c->isMidi() && clipManager.canSaveClipToLibrary(cid)) {
                            if (!clipManager.saveClipToLibrary(cid))
                                anyFailed = true;
                        }
                    }
                    if (anyFailed)
                        showMidiClipLibrarySaveFailedAlert();
                } else if (!clipManager.saveClipToLibrary(clipId_)) {
                    showMidiClipLibrarySaveFailedAlert();
                }
                break;
            }

            case 21: {  // Edit in External Editor
                juce::String error;
                if (!clipManager.editAudioClipSourceInExternalEditor(clipId_, error)) {
                    showExternalEditorFailedAlert(error);
                }
                break;
            }

            case 22:    // Transcribe to MIDI, with pitch glides
            case 29: {  // Transcribe to MIDI, plain
                magda::daw::ui::Toast::showGlobal("Transcribing audio to MIDI...");
                magda::transcription::TranscriptionService::getInstance().transcribeAudioClip(
                    clipId_, result == 22, [](magda::ClipId newClipId, juce::String err) {
                        if (newClipId == magda::INVALID_CLIP_ID)
                            magda::daw::ui::Toast::showGlobal(
                                err.isNotEmpty() ? err : juce::String("Transcription failed"));
                        else
                            magda::daw::ui::Toast::showGlobal("Transcription complete");
                    });
                break;
            }

            case 50:    // Split into Stems: HPSS
            case 51:    // Split into Stems: Demucs
            case 52: {  // Split into Stems: Spleeter
                const auto engine = result == 50 ? magda::stems::StemSeparationService::Engine::Hpss
                                    : result == 51
                                        ? magda::stems::StemSeparationService::Engine::Demucs
                                        : magda::stems::StemSeparationService::Engine::Spleeter;
                auto& stemService = magda::stems::StemSeparationService::getInstance();
                if (!stemService.isEngineAvailable(engine)) {
                    // Weights not downloaded yet: deep-link to the page that
                    // installs them instead of failing.
                    openSettings(SettingsSectionId::AI, "Stems");
                    break;
                }
                stemService.splitClipIntoStems(
                    clipId_, engine, [](magda::TrackId groupTrackId, juce::String err) {
                        if (groupTrackId == magda::INVALID_TRACK_ID)
                            magda::daw::ui::Toast::showGlobal(
                                err.isNotEmpty() ? err : juce::String("Stem split failed"));
                        else
                            magda::daw::ui::Toast::showGlobal("Stem split complete");
                    });
                break;
            }

            case 23: {  // Extract Chords to Chord Track (Append)
                if (selectionManager.getSelectedClipCount() > 1) {
                    UndoManager::getInstance().beginCompoundOperation(
                        "Extract Chords to Chord Track");
                    for (auto cid : selectionManager.getSelectedClips()) {
                        const auto* c = clipManager.getClip(cid);
                        if (c && c->isMidi())
                            extractChordsToChordTrack(cid, false);
                    }
                    UndoManager::getInstance().endCompoundOperation();
                } else {
                    extractChordsToChordTrack(clipId_, false);
                }
                break;
            }

            case 24: {  // Extract Chords to Chord Track (Replace)
                if (selectionManager.getSelectedClipCount() > 1) {
                    UndoManager::getInstance().beginCompoundOperation(
                        "Extract Chords to Chord Track");
                    // Replace clears the chord track once (first clip), then the
                    // rest append so all selected clips' chords land on the track.
                    bool replace = true;
                    for (auto cid : selectionManager.getSelectedClips()) {
                        const auto* c = clipManager.getClip(cid);
                        if (c && c->isMidi()) {
                            extractChordsToChordTrack(cid, replace);
                            replace = false;
                        }
                    }
                    UndoManager::getInstance().endCompoundOperation();
                } else {
                    extractChordsToChordTrack(clipId_, true);
                }
                break;
            }

            case 17: {  // Duplicate Time Selection
                if (!parentPanel_ || !parentPanel_->getTimelineController())
                    break;
                auto& tc = *parentPanel_->getTimelineController();
                const auto& sel = tc.getState().selection;
                if (!sel.isVisuallyActive())
                    break;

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

                clipManager.copyBeatRangeToClipboard(sel.startBeats, sel.endBeats, trackIds,
                                                     tc.getState().tempo.bpm);
                if (!clipManager.hasClipsInClipboard())
                    break;

                auto cmd = std::make_unique<PasteClipCommand>(BeatPosition{sel.endBeats});
                UndoManager::getInstance().executeCommand(std::move(cmd));

                const double durationBeats = sel.endBeats - sel.startBeats;
                tc.dispatch(SetTimeSelectionBeatsEvent{sel.endBeats, sel.endBeats + durationBeats,
                                                       sel.trackIndices});
                break;
            }

            case 5: {  // Split / Trim
                // Split selected clips at edit cursor
                if (parentPanel_ && parentPanel_->getTimelineController()) {
                    const double splitBeat =
                        parentPanel_->getTimelineController()->getState().editCursorBeats;
                    if (splitBeat >= 0) {
                        auto selectedClips = selectionManager.getSelectedClips();
                        std::vector<ClipId> toSplit;
                        for (auto cid : selectedClips) {
                            const auto* c = clipManager.getClip(cid);
                            if (c && splitBeat > c->placement.startBeat &&
                                splitBeat < c->placement.endBeat()) {
                                toSplit.push_back(cid);
                            }
                        }
                        if (!toSplit.empty()) {
                            if (toSplit.size() > 1)
                                UndoManager::getInstance().beginCompoundOperation("Split Clips");
                            for (auto cid : toSplit) {
                                double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                                auto cmd = std::make_unique<SplitClipCommand>(
                                    cid, BeatPosition{splitBeat}, tempo);
                                UndoManager::getInstance().executeCommand(std::move(cmd));
                            }
                            if (toSplit.size() > 1)
                                UndoManager::getInstance().endCompoundOperation();
                        }
                    }
                }
                break;
            }

            case 6: {  // Delete
                auto selectedClips = selectionManager.getSelectedClips();
                if (!selectedClips.empty()) {
                    if (selectedClips.size() > 1)
                        UndoManager::getInstance().beginCompoundOperation("Delete Clips");
                    for (auto clipId : selectedClips) {
                        auto cmd = std::make_unique<DeleteClipCommand>(clipId);
                        UndoManager::getInstance().executeCommand(std::move(cmd));
                    }
                    if (selectedClips.size() > 1)
                        UndoManager::getInstance().endCompoundOperation();
                }
                selectionManager.clearSelection();
                break;
            }

            case 8: {  // Join Clips
                const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                const auto join =
                    joinClipsInApp(selectedClipsInTimelineOrder(),
                                   parentPanel_ ? parentPanel_->getAudioEngine() : nullptr, tempo);
                if (join.joined != INVALID_CLIP_ID)
                    selectionManager.selectClips({join.joined});
                else if (join.refusal.isNotEmpty())
                    daw::ui::Toast::showGlobal(join.refusal);
                break;
            }

            case 45:    // Crossfade with Previous Clip
            case 46: {  // Crossfade with Next Clip
                const bool atStart = result == 45;
                const ClipId neighbourId = findCrossfadeNeighbour(atStart);
                const auto* c = clipManager.getClip(clipId_);
                const auto* neighbour = clipManager.getClip(neighbourId);
                if (c && neighbour) {
                    const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                    const double centre =
                        atStart ? (c->placement.startBeat + neighbour->placement.endBeat()) * 0.5
                                : (neighbour->placement.startBeat + c->placement.endBeat()) * 0.5;
                    const double half = kDefaultCrossfadeBeats * 0.5;
                    const ClipId leftId = atStart ? neighbourId : clipId_;
                    const ClipId rightId = atStart ? clipId_ : neighbourId;
                    UndoManager::getInstance().executeCommand(std::make_unique<SetCrossfadeCommand>(
                        leftId, rightId, centre - half, centre + half, tempo));
                }
                break;
            }

            case 47:    // Remove Start Crossfade
            case 48: {  // Remove End Crossfade
                auto xf = result == 47 ? clipManager.getCrossfadeAtStart(clipId_)
                                       : clipManager.getCrossfadeAtEnd(clipId_);
                if (xf) {
                    const double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                    // Butt the joint at the overlap centre
                    const double centre = (xf->startBeat + xf->endBeat) * 0.5;
                    UndoManager::getInstance().executeCommand(std::make_unique<SetCrossfadeCommand>(
                        xf->leftClipId, xf->rightClipId, centre, centre, tempo));
                }
                break;
            }

            case 9: {  // Render Clip
                if (onClipRenderRequested) {
                    onClipRenderRequested(clipId_);
                }
                break;
            }

            case 10: {  // Render Time Selection
                if (onRenderTimeSelectionRequested) {
                    onRenderTimeSelectionRequested();
                }
                break;
            }

            case 30: {  // Insert Time (ripple)
                if (onInsertTimeRequested) {
                    onInsertTimeRequested();
                }
                break;
            }

            case 31: {  // Duplicate Time Range (ripple)
                if (onDuplicateTimeRangeRequested) {
                    onDuplicateTimeRangeRequested();
                }
                break;
            }

            case 32: {  // Duplicate Loop Range (ripple, all tracks)
                if (onDuplicateLoopRangeRequested) {
                    onDuplicateLoopRangeRequested();
                }
                break;
            }

            case 33: {  // Split All Tracks at Cursor
                if (onSplitAllTracksAtCursorRequested) {
                    onSplitAllTracksAtCursorRequested();
                }
                break;
            }

            case 34: {  // Copy Time Range
                if (onCopyTimeRangeRequested) {
                    onCopyTimeRangeRequested();
                }
                break;
            }

            case 35: {  // Cut Time Range
                if (onCutTimeRangeRequested) {
                    onCutTimeRangeRequested();
                }
                break;
            }

            case 36: {  // Delete Time Range
                if (onDeleteTimeRangeRequested) {
                    onDeleteTimeRangeRequested();
                }
                break;
            }

            case 37: {  // Copy Loop Range
                if (onCopyLoopRangeRequested) {
                    onCopyLoopRangeRequested();
                }
                break;
            }

            case 38: {  // Cut Loop Range
                if (onCutLoopRangeRequested) {
                    onCutLoopRangeRequested();
                }
                break;
            }

            case 39: {  // Delete Loop Range
                if (onDeleteLoopRangeRequested) {
                    onDeleteLoopRangeRequested();
                }
                break;
            }

            case 40: {  // Paste (Ripple)
                if (onPasteRippleRequested) {
                    onPasteRippleRequested();
                }
                break;
            }

            case 11: {  // Bounce In Place
                if (onBounceInPlaceRequested) {
                    onBounceInPlaceRequested(clipId_);
                }
                break;
            }

            case 12: {  // Bounce To New Track
                if (onBounceToNewTrackRequested) {
                    onBounceToNewTrackRequested(clipId_);
                }
                break;
            }

            case 13: {  // Slice at Warp Markers In Place
                double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                if (selectionManager.getSelectedClipCount() > 1) {
                    UndoManager::getInstance().beginCompoundOperation(
                        "Slice Clips at Warp Markers");
                    for (auto cid : selectionManager.getSelectedClips()) {
                        const auto* c = clipManager.getClip(cid);
                        if (c && c->isAudio())
                            sliceClipAtWarpMarkers(cid, tempo);
                    }
                    UndoManager::getInstance().endCompoundOperation();
                } else {
                    sliceClipAtWarpMarkers(clipId_, tempo);
                }
                break;
            }

            case 14: {  // Slice at Grid In Place
                double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                double gridBeats = 0.0;
                if (parentPanel_ && parentPanel_->getTimelineController()) {
                    const auto* clip = getClipInfo();
                    gridBeats = sliceGridBeats(parentPanel_->getTimelineController()->getState(),
                                               clip ? clip->placement.startBeat : 0.0);
                }
                if (selectionManager.getSelectedClipCount() > 1) {
                    UndoManager::getInstance().beginCompoundOperation("Slice Clips at Grid");
                    for (auto cid : selectionManager.getSelectedClips()) {
                        const auto* c = clipManager.getClip(cid);
                        if (c && c->isAudio())
                            sliceClipAtGrid(cid, gridBeats, tempo);
                    }
                    UndoManager::getInstance().endCompoundOperation();
                } else {
                    sliceClipAtGrid(clipId_, gridBeats, tempo);
                }
                break;
            }

            case 15: {  // Slice at Warp Markers to Drum Grid
                double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                sliceWarpMarkersToDrumGrid(clipId_, tempo);
                break;
            }

            case 16: {  // Slice at Grid to Drum Grid
                double tempo = parentPanel_ ? parentPanel_->getTempo() : 120.0;
                double gridBeats = 0.0;
                if (parentPanel_ && parentPanel_->getTimelineController()) {
                    const auto* clip = getClipInfo();
                    gridBeats = sliceGridBeats(parentPanel_->getTimelineController()->getState(),
                                               clip ? clip->placement.startBeat : 0.0);
                }
                sliceAtGridToDrumGrid(clipId_, gridBeats, tempo);
                break;
            }

            default: {
                // Quantize with current grid: IDs 97-99
                if (result >= 97 && result <= 99) {
                    const QuantizeMode modes[] = {QuantizeMode::StartOnly, QuantizeMode::LengthOnly,
                                                  QuantizeMode::StartAndLength};
                    QuantizeMode mode = modes[result - 97];
                    double grid = 1.0;
                    if (parentPanel_ && parentPanel_->getTimelineController()) {
                        const auto& state = parentPanel_->getTimelineController()->getState();
                        grid = GridConstants::computeGridInterval(
                            state.display.gridQuantize, state.zoom.horizontalZoom,
                            state.tempo.beatsPerBar(), state.tempo.signatureBeatLength(), 50);
                    }

                    auto selectedClips = selectionManager.getSelectedClips();
                    std::vector<ClipId> midiClips;
                    for (auto cid : selectedClips) {
                        auto* c = clipManager.getClip(cid);
                        if (c && c->isMidi() && !c->midiNotes.empty()) {
                            midiClips.push_back(cid);
                        }
                    }

                    if (!midiClips.empty()) {
                        if (midiClips.size() > 1)
                            UndoManager::getInstance().beginCompoundOperation("Quantize Clips");
                        for (auto cid : midiClips) {
                            auto* c = clipManager.getClip(cid);
                            if (!c)
                                continue;
                            std::vector<size_t> allIndices(c->midiNotes.size());
                            std::iota(allIndices.begin(), allIndices.end(), 0);
                            auto cmd = std::make_unique<QuantizeMidiNotesCommand>(
                                cid, std::move(allIndices), grid, mode);
                            UndoManager::getInstance().executeCommand(std::move(cmd));
                        }
                        if (midiClips.size() > 1)
                            UndoManager::getInstance().endCompoundOperation();
                    }
                }

                // Quantize items: IDs 100-141 (14 grids x 3 modes)
                if (result >= 100 && result <= 141) {
                    // clang-format off
                    const double gridBeats[] = {
                        4.0, 2.0, 1.0, 0.5, 0.25, 0.125,
                        3.0, 1.5, 0.75, 0.375,
                        4.0/3, 2.0/3, 1.0/3, 1.0/6,
                    };
                    // clang-format on
                    const QuantizeMode modes[] = {QuantizeMode::StartOnly, QuantizeMode::LengthOnly,
                                                  QuantizeMode::StartAndLength};
                    int offset = result - 100;
                    int gridIdx = offset / 3;
                    int modeIdx = offset % 3;
                    double grid = gridBeats[gridIdx];
                    QuantizeMode mode = modes[modeIdx];

                    auto selectedClips = selectionManager.getSelectedClips();
                    std::vector<ClipId> midiClips;
                    for (auto cid : selectedClips) {
                        auto* c = clipManager.getClip(cid);
                        if (c && c->isMidi() && !c->midiNotes.empty()) {
                            midiClips.push_back(cid);
                        }
                    }

                    if (!midiClips.empty()) {
                        if (midiClips.size() > 1)
                            UndoManager::getInstance().beginCompoundOperation("Quantize Clips");
                        for (auto cid : midiClips) {
                            auto* c = clipManager.getClip(cid);
                            if (!c)
                                continue;
                            std::vector<size_t> allIndices(c->midiNotes.size());
                            std::iota(allIndices.begin(), allIndices.end(), 0);
                            auto cmd = std::make_unique<QuantizeMidiNotesCommand>(
                                cid, std::move(allIndices), grid, mode);
                            UndoManager::getInstance().executeCommand(std::move(cmd));
                        }
                        if (midiClips.size() > 1)
                            UndoManager::getInstance().endCompoundOperation();
                    }
                }
                break;
            }
        }
    });
}

bool ClipComponent::keyPressed(const juce::KeyPress& key) {
    // ClipComponent doesn't handle any keys itself
    // Forward all keys to parent panel which will handle them or forward up the chain
    if (parentPanel_) {
        return parentPanel_->keyPressed(key);
    }

    return false;
}

}  // namespace magda
