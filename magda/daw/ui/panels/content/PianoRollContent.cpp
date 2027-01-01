// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PianoRollContent.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>

#include "../../core/SelectionManager.hpp"
#include "../../state/TimelineController.hpp"
#include "../../state/TimelineEvents.hpp"
#include "../../themes/ActiveTheme.hpp"
#include "../../themes/FontManager.hpp"
#include "BinaryData.h"
#include "audio/MidiBridge.hpp"
#include "audio/plugins/MidiChordEnginePlugin.hpp"
#include "core/ChordAnnotationCommands.hpp"
#include "core/ChordProgressionContext.hpp"
#include "core/ChordProgressionConverter.hpp"
#include "core/GestureRouter.hpp"
#include "core/MidiNoteCommands.hpp"
#include "core/RackChannels.hpp"
#include "core/SelectionManager.hpp"
#include "core/TempoUtils.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "engine/AudioEngine.hpp"
#include "music/ChordEngine.hpp"
#include "music/NotationSettings.hpp"
#include "ui/components/chord/ChordFunction.hpp"
#include "ui/components/common/SvgButton.hpp"
#include "ui/components/pianoroll/CCLaneComponent.hpp"
#include "ui/components/pianoroll/MidiDrawerComponent.hpp"
#include "ui/components/pianoroll/MidiEditorKey.hpp"
#include "ui/components/pianoroll/MidiTakeLanesComponent.hpp"
#include "ui/components/pianoroll/OctaveLabelStrip.hpp"
#include "ui/components/pianoroll/PianoRollGridComponent.hpp"
#include "ui/components/pianoroll/PianoRollKeyboard.hpp"
#include "ui/components/pianoroll/VelocityLaneComponent.hpp"
#include "ui/components/timeline/PlayheadStyle.hpp"
#include "ui/components/timeline/TimeRuler.hpp"

namespace magda::daw::ui {

namespace {

struct SelectionSpan {
    double startBeat;
    double endBeat;
};

/** @brief The beat span of a multi-clip selection, empty when no clip resolves. */
std::optional<SelectionSpan> selectionSpanBeats(const std::vector<magda::ClipId>& clipIds) {
    auto& clipManager = magda::ClipManager::getInstance();
    const auto clipFor = [&clipManager](magda::ClipId id) { return clipManager.getClip(id); };
    const auto stillExists = [](const magda::ClipInfo* clip) { return clip != nullptr; };
    const auto startBeat = [](const magda::ClipInfo* clip) { return clip->placement.startBeat; };
    const auto endBeat = [](const magda::ClipInfo* clip) { return clip->placement.endBeat(); };

    auto clips = clipIds | std::views::transform(clipFor) | std::views::filter(stillExists);
    if (std::ranges::empty(clips))
        return std::nullopt;

    return SelectionSpan{std::ranges::min(clips | std::views::transform(startBeat)),
                         std::ranges::max(clips | std::views::transform(endBeat))};
}

double noteEndBeat(const magda::MidiNote& note) {
    return note.startBeat + note.lengthBeats;
}

}  // namespace

bool PianoRollContent::showProgressionOverlay_ = false;

PianoRollContent::PianoRollContent() {
    setName("PianoRoll");
    if (timeRuler_)
        timeRuler_->setGestureContext(magda::GestureContext::PianoRoll);

    // Repaint the chord lane when the C / Do notation changes anywhere.
    magda::music::NotationSettings::getInstance().addChangeListener(this);

    foldToggle_ = std::make_unique<magda::SvgButton>("FoldToggle", BinaryData::mefold_svg,
                                                     BinaryData::mefold_svgSize);
    foldToggle_->setTooltip("Fold to used notes (and the key's notes while the key is lit)");
    magda::EditorRail::styleButton(*foldToggle_);
    foldToggle_->setActive(foldEnabled_);
    foldToggle_->onClick = [this]() {
        foldEnabled_ = !foldEnabled_;
        foldToggle_->setActive(foldEnabled_);
        applyFold();
    };
    foldToggle_->setVisible(true);

    // Monitor: clicking or drawing a note auditions it through the track (#1705).
    previewToggle_ = std::make_unique<magda::SvgButton>("NotePreview", BinaryData::memonitor_svg,
                                                        BinaryData::memonitor_svgSize);
    previewToggle_->setTooltip("Monitor: hear notes as you click them");
    magda::EditorRail::styleButton(*previewToggle_);
    magda::EditorRail::syncMonitorToggle(*previewToggle_, isNotePreviewEnabled());
    previewToggle_->onClick = [this]() {
        setNotePreviewEnabled(!isNotePreviewEnabled());
        magda::EditorRail::syncMonitorToggle(*previewToggle_, isNotePreviewEnabled());
    };
    previewToggle_->setVisible(true);

    // Create take-lanes toggle button (show/hide the comp take-lanes strip).
    // Only relevant for a MIDI clip with takes; shown contextually.
    takeLanesToggle_ = std::make_unique<magda::SvgButton>("TakeLanesToggle", BinaryData::lanes_svg,
                                                          BinaryData::lanes_svgSize);
    takeLanesToggle_->setTooltip("Show take lanes");
    magda::EditorRail::styleButton(*takeLanesToggle_);
    takeLanesToggle_->onClick = [this]() {
        auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (clip == nullptr)
            return;
        clip->takesExpanded = !clip->takesExpanded;
        magda::ClipManager::getInstance().forceNotifyClipPropertyChanged(editingClipId_);
    };

    // Create chord toggle button
    chordToggle_ = std::make_unique<magda::SvgButton>("ChordToggle", BinaryData::mechordtrack_svg,
                                                      BinaryData::mechordtrack_svgSize);
    chordToggle_->setTooltip("Chord track");
    magda::EditorRail::styleButton(*chordToggle_);
    chordToggle_->setTintedChip(ActiveTheme::MIDI_KEY_ON);
    chordToggle_->setActive(showChordRow_);
    chordToggle_->onClick = [this]() {
        setChordRowVisible(!showChordRow_);
        chordToggle_->setActive(showChordRow_);
        if (editingClipId_ != magda::INVALID_CLIP_ID)
            magda::ClipManager::getInstance().setClipChordLaneVisible(editingClipId_,
                                                                      showChordRow_);
    };
    chordToggle_->setVisible(true);

    rail_.setButtons(
        {{chordToggle_.get(), previewToggle_.get(), foldToggle_.get()}, {takeLanesToggle_.get()}});
    addAndMakeVisible(rail_);

    // Create chord detect button (appears in chord row's keyboard column)
    chordDetectBtn_ = std::make_unique<magda::SvgButton>("ChordDetect", BinaryData::refresh_svg,
                                                         BinaryData::refresh_svgSize);
    chordDetectBtn_->setTooltip("Recalculate chords from notes");
    chordDetectBtn_->setOriginalColor(juce::Colour(0xFFE3E3E3));
    chordDetectBtn_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    chordDetectBtn_->onClick = [this]() { detectChordsFromNotes(); };
    chordDetectBtn_->setVisible(showChordRow_);
    addAndMakeVisible(chordDetectBtn_.get());

    // Progression overlay toggle: ghost the chord-track progression behind this
    // track's chord lane (#1504). Only meaningful on non-chord tracks.
    progressionOverlayToggle_ = std::make_unique<magda::SvgButton>(
        "ProgressionOverlay", BinaryData::stacks_svg, BinaryData::stacks_svgSize);
    progressionOverlayToggle_->setTooltip("Compare against the chord-track progression");
    progressionOverlayToggle_->setOriginalColor(juce::Colour(0xFFB3B3B3));
    progressionOverlayToggle_->setActive(showProgressionOverlay_);
    progressionOverlayToggle_->onClick = [this]() {
        showProgressionOverlay_ = !showProgressionOverlay_;
        progressionOverlayToggle_->setActive(showProgressionOverlay_);
        repaint();
    };
    progressionOverlayToggle_->setVisible(false);
    addAndMakeVisible(progressionOverlayToggle_.get());

    // Chord-focus mode shows this in place of the rescan button: a toggle that
    // shows/hides the note grid below the chord lane. A light chevron keeps the
    // gutter unobtrusive; it accents when the grid is shown.
    gridToggleBtn_ = std::make_unique<magda::SvgButton>("GridToggle", BinaryData::chevron_down_svg,
                                                        BinaryData::chevron_down_svgSize);
    gridToggleBtn_->setTooltip("Show / hide the piano roll");
    gridToggleBtn_->setOriginalColor(juce::Colour(0xFFE3E3E3));
    gridToggleBtn_->setNormalColor(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    gridToggleBtn_->onClick = [this]() { onGridToggleClicked(); };
    addChildComponent(gridToggleBtn_.get());

    verticalZoomStrip_ = std::make_unique<VerticalZoomStrip>(MIN_NOTE_HEIGHT, MAX_NOTE_HEIGHT);
    verticalZoomStrip_->setGestureContext(magda::GestureContext::PianoRoll);
    verticalZoomStrip_->getValue = [this]() { return noteHeight_; };
    verticalZoomStrip_->onZoomChanged = [this](int newHeight, int anchorScreenY) {
        const int anchorContentY = anchorScreenY + viewport_->getViewPositionY();
        const int anchorNote =
            gridComponent_
                ? gridComponent_->yToNoteNumber(anchorContentY)
                : juce::jlimit(MIN_NOTE, MAX_NOTE, MAX_NOTE - (anchorContentY / noteHeight_));
        setNoteHeightAnchored(newHeight, anchorNote, anchorScreenY, true);
    };
    addAndMakeVisible(verticalZoomStrip_.get());

    // Octave label strip — fixed narrow column between the zoom strip and
    // the keyboard, always shows C-x labels regardless of zoom level.
    octaveLabelStrip_ = std::make_unique<magda::OctaveLabelStrip>();
    octaveLabelStrip_->setNoteRange(MIN_NOTE, MAX_NOTE);
    octaveLabelStrip_->setNoteHeight(noteHeight_);
    addAndMakeVisible(octaveLabelStrip_.get());

    // Create keyboard component
    keyboard_ = std::make_unique<magda::PianoRollKeyboard>();
    keyboard_->setNoteHeight(noteHeight_);
    keyboard_->setNoteRange(MIN_NOTE, MAX_NOTE);

    // Set up vertical zoom callback from keyboard (drag up/down to zoom)
    keyboard_->onZoomChanged = [this](int newHeight, int anchorNote, int anchorScreenY) {
        setNoteHeightAnchored(newHeight, anchorNote, anchorScreenY, true);
    };

    // Set up vertical scroll callback from keyboard (drag left/right to scroll)
    keyboard_->onScrollRequested = [this](int deltaY) {
        int newScrollY = viewport_->getViewPositionY() + deltaY;
        newScrollY = juce::jmax(0, newScrollY);
        viewport_->setViewPosition(viewport_->getViewPositionX(), newScrollY);
    };

    // Set up note preview callback for keyboard click-to-play
    keyboard_->onNotePreview = [this](int noteNumber, int velocity, bool isNoteOn) {
        DBG("PianoRollContent: Note preview callback - Note="
            << noteNumber << ", Velocity=" << velocity << ", On=" << (isNoteOn ? "YES" : "NO"));

        // Get track ID from currently edited clip
        if (editingClipId_ != magda::INVALID_CLIP_ID) {
            const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
            if (clip && clip->trackId != magda::INVALID_TRACK_ID) {
                DBG("PianoRollContent: Calling TrackManager::previewNote for track "
                    << clip->trackId);
                // Preview note through track's instruments
                magda::TrackManager::getInstance().previewNote(clip->trackId, noteNumber, velocity,
                                                               isNoteOn, channels_.forNewNotes());
            } else {
                DBG("PianoRollContent: No valid clip or track ID");
            }
        } else {
            DBG("PianoRollContent: No clip being edited");
        }
    };

    addAndMakeVisible(keyboard_.get());

    // Add PianoRoll-specific components to viewport repaint list
    viewport_->componentsToRepaint.push_back(keyboard_.get());
    viewport_->componentsToRepaint.push_back(this);  // For chord row repaint

    // Create the grid component
    gridComponent_ = std::make_unique<magda::PianoRollGridComponent>();
    gridComponent_->setPixelsPerBeat(horizontalZoom_);
    gridComponent_->setNoteHeight(noteHeight_);
    gridComponent_->setLeftPadding(GRID_LEFT_PADDING);
    gridComponent_->setGridResolutionBeats(gridResolutionBeats_);
    gridComponent_->setSnapEnabled(snapEnabled_);
    gridComponent_->setChannels(&channels_);
    gridComponent_->onSelectedPitchRowsChanged = [this](const std::set<int>& notes) {
        if (keyboard_)
            keyboard_->setHighlightedNotes(notes);
    };
    // Audition a note through its own clip's track when clicked, but only while
    // the preview toggle is on (#1705). The clip id comes from the grid so a
    // secondary clip's note plays its own instrument in multi-clip editing.
    gridComponent_->onNotePreview = [](magda::ClipId clipId, int noteNumber, int velocity,
                                       bool isNoteOn, int rackChannel) {
        if (!isNotePreviewEnabled() || clipId == magda::INVALID_CLIP_ID)
            return;
        const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
        if (clip && clip->trackId != magda::INVALID_TRACK_ID) {
            magda::TrackManager::getInstance().previewNote(clip->trackId, noteNumber, velocity,
                                                           isNoteOn, rackChannel);
        }
    };
    // One-shot audition for double-click note creation, which has no hold gesture
    // to end the note (#1705).
    gridComponent_->onNoteAuditionOnce = [this](magda::ClipId clipId, int noteNumber, int velocity,
                                                double lengthBeats) {
        auditionNoteOnce(clipId, noteNumber, velocity, lengthBeats, channels_.forNewNotes());
    };
    gridComponent_->onVerticalZoomRequested = [this](int gridY, float magnitude) {
        const int anchorScreenY = gridY - viewport_->getViewPositionY();
        const int anchorNote =
            gridComponent_
                ? gridComponent_->yToNoteNumber(gridY)
                : juce::jlimit(MIN_NOTE, MAX_NOTE, MAX_NOTE - (gridY / juce::jmax(1, noteHeight_)));
        const int heightDelta = magda::quantizedGestureStep(magnitude);
        if (heightDelta == 0)
            return;
        setNoteHeightAnchored(noteHeight_ + heightDelta, anchorNote, anchorScreenY, true);
    };
    if (auto* controller = magda::TimelineController::getCurrent()) {
        const auto& tempo = controller->getState().tempo;
        gridComponent_->setTimeSignature(tempo.timeSignatureNumerator,
                                         tempo.timeSignatureDenominator);
    }
    viewport_->setViewedComponent(gridComponent_.get(), false);

    // Share one folded-axis map across grid, keyboard, and octave strip so their
    // vertical axes stay aligned. foldMap_ outlives all three (we own them).
    foldMap_.setEnabled(foldEnabled_);
    gridComponent_->setFoldMap(&foldMap_);
    keyboard_->setFoldMap(&foldMap_);
    octaveLabelStrip_->setFoldMap(&foldMap_);

    setupGridCallbacks();

    // Folded take-lanes strip below the grid (MIDI comping, #1466).
    takeLanes_ = std::make_unique<MidiTakeLanesComponent>();
    takeLanes_->setLeftPadding(GRID_LEFT_PADDING);
    takeLanes_->onTakeSelected = [this](int takeIndex) {
        magda::ClipManager::getInstance().setMidiClipCurrentTake(editingClipId_, takeIndex);
    };
    takeLanes_->onCompSectionSet = [this](double startBeat, double endBeat, int takeIndex) {
        magda::ClipManager::getInstance().setMidiCompSection(editingClipId_, startBeat, endBeat,
                                                             takeIndex);
    };
    takeLanes_->onCompClear = [this]() {
        magda::ClipManager::getInstance().clearMidiComp(editingClipId_);
    };
    takeLanes_->onDeleteTake = [this](int takeIndex) {
        magda::ClipManager::getInstance().deleteClipTake(editingClipId_, takeIndex);
    };
    takeLanes_->onTakeHovered = [this](int takeIndex) {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        if (!gridComponent_ || clip == nullptr || !clip->isMidi()) {
            if (gridComponent_)
                gridComponent_->clearOverlayNotes();
            return;
        }
        const auto& takes = clip->midi().takes;
        if (takeIndex >= 0 && takeIndex < static_cast<int>(takes.size()))
            gridComponent_->setOverlayNotes(takes[static_cast<size_t>(takeIndex)].notes,
                                            clip->colour);
        else
            gridComponent_->clearOverlayNotes();
    };
    addChildComponent(takeLanes_.get());
    viewport_->componentsToRepaint.push_back(takeLanes_.get());

    // Apply any overlay tracks chosen in another editor session
    applyOverlayTracks();

    setupMidiDrawer();
    if (auto* velocity = midiDrawer_->getVelocityLane())
        velocity->setScaleAware(true);
    setupChannels();

    // Register as SelectionManager listener (PianoRoll-specific)
    magda::SelectionManager::getInstance().addListener(this);

    // If base found a selected clip, set it up on our grid
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        loadNoteHeightFromClip(editingClipId_);
        gridComponent_->setClip(editingClipId_);
        updateTimeRuler();
    }

    // Deferred from the base constructor: needs gridComponent_ to exist (#2391).
    applyClipGridSettings();
}

void PianoRollContent::applyOverlayTracks() {
    if (gridComponent_)
        gridComponent_->setOverlayTracks(overlayTrackIds_);
}

bool PianoRollContent::takeLanesVisible() const {
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    return clip != nullptr && clip->isMidi() && clip->midi().takes.size() >= 2 &&
           clip->takesExpanded;
}

void PianoRollContent::refreshTakeLanes() {
    if (!takeLanes_)
        return;
    takeLanes_->setClip(editingClipId_);
    takeLanes_->setPixelsPerBeat(horizontalZoom_);
    takeLanes_->setRelativeMode(relativeTimeMode_);
    takeLanes_->setGridResolutionBeats(gridResolutionBeats_);
    takeLanes_->setSnapEnabled(snapEnabled_);
    takeLanes_->setScrollOffset(viewport_ ? viewport_->getViewPositionX() : 0);
}

std::vector<int> PianoRollContent::collectUsedPitches() const {
    // Union of used pitches across the editing clip, or all selected clips in
    // multi-clip mode. Folding only reflects the editable clip(s)' own notes
    // (not ghost-overlay tracks).
    std::set<int> usedPitches;
    auto& clipManager = magda::ClipManager::getInstance();
    const auto& selectedClipIds =
        gridComponent_ ? gridComponent_->getSelectedClipIds() : std::vector<magda::ClipId>{};
    auto collect = [&](magda::ClipId id) {
        if (const auto* clip = clipManager.getClip(id))
            for (const auto& note : clip->midiNotes)
                if (channels_.shown(note) != magda::PianoRollChannels::Shown::Hidden)
                    usedPitches.insert(note.noteNumber);
    };
    if (selectedClipIds.size() > 1) {
        for (magda::ClipId id : selectedClipIds)
            collect(id);
    } else if (editingClipId_ != magda::INVALID_CLIP_ID) {
        collect(editingClipId_);
    }
    // Fold-to-key: a lit key keeps its scale rows around the used notes.
    if (const auto key = magda::MidiEditorKeyState::getInstance().activeScale(); key.valid()) {
        const int low = usedPitches.empty() ? 48 : std::max(MIN_NOTE, *usedPitches.begin() - 12);
        const int high = usedPitches.empty() ? 84 : std::min(MAX_NOTE, *usedPitches.rbegin() + 12);
        for (int note = low; note <= high; ++note)
            if (key.contains(note))
                usedPitches.insert(note);
    }
    return {usedPitches.begin(), usedPitches.end()};
}

void PianoRollContent::onFoldMapChanged() {
    // Keyboard / octave strip / grid follow the new row set.
    if (gridComponent_)
        gridComponent_->repaint();
    if (keyboard_)
        keyboard_->repaint();
    if (octaveLabelStrip_)
        octaveLabelStrip_->repaint();
}

void PianoRollContent::recenterOnNotes() {
    // After a fold toggle the content height jumps and the previous scroll maps
    // to a wildly different pitch (folded rows expand back across the full
    // 0..127 axis, so a folded view sitting on octave 4 lands on octave 7/8 when
    // unfolded). Recenter on the notes whichever way we toggled.
    centerOnNotes();
}

void PianoRollContent::onLaneModeChanged(magda::MidiDrawerComponent::LaneMode mode) {
    if (gridComponent_)
        gridComponent_->setPitchExpressionMode(mode == magda::MidiDrawerComponent::LaneMode::MPE);
}

void PianoRollContent::syncChordLaneFromClip() {
    // The chord editor is its lane: always shown, whatever the clip remembers.
    if (chordFocusMode()) {
        setChordRowVisible(true);
        return;
    }
    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    if (clip == nullptr || !clip->isMidi())
        return;
    bool visible = false;
    if (clip->chordLaneVisible) {
        visible = *clip->chordLaneVisible;
    } else if (const auto* track = magda::TrackManager::getInstance().getTrack(clip->trackId)) {
        visible = std::ranges::any_of(track->chain.fxChainElements, [](const auto& element) {
            return magda::isDevice(element) &&
                   magda::getDevice(element).pluginId.containsIgnoreCase(
                       magda::daw::audio::MidiChordEnginePlugin::xmlTypeName);
        });
    }
    setChordRowVisible(visible);
    chordToggle_->setActive(visible);
}

PianoRollContent::~PianoRollContent() {
    uninstallMidiNoteMonitor();
    magda::SelectionManager::getInstance().removeListener(this);
    magda::music::NotationSettings::getInstance().removeChangeListener(this);
}

void PianoRollContent::setNoteHeight(int height, bool persist) {
    // Don't allow zooming below the level where the octave label strip's
    // labels would no longer fit. Each octave block must be at least
    // LABEL_HEIGHT pixels tall.
    constexpr int kLabelFloor =
        (magda::OctaveLabelStrip::LABEL_HEIGHT + 11) / 12;  // ceil(14/12) = 2
    const int effectiveMin = juce::jmax(MIN_NOTE_HEIGHT, kLabelFloor);
    const int clampedHeight = juce::jlimit(effectiveMin, MAX_NOTE_HEIGHT, height);
    if (clampedHeight == noteHeight_) {
        return;
    }

    noteHeight_ = clampedHeight;
    if (gridComponent_)
        gridComponent_->setNoteHeight(noteHeight_);
    if (keyboard_)
        keyboard_->setNoteHeight(noteHeight_);
    if (octaveLabelStrip_)
        octaveLabelStrip_->setNoteHeight(noteHeight_);

    updateGridSize();

    if (persist && editingClipId_ != magda::INVALID_CLIP_ID) {
        magda::ClipManager::getInstance().setClipMidiEditorRowHeight(editingClipId_, noteHeight_);
    }
}

void PianoRollContent::setNoteHeightAnchored(int height, int anchorNote, int anchorScreenY,
                                             bool persist) {
    const int previousHeight = noteHeight_;
    setNoteHeight(height, persist);
    if (noteHeight_ == previousHeight || !viewport_)
        return;

    const int newAnchorY = gridComponent_ ? gridComponent_->noteNumberToY(anchorNote)
                                          : (MAX_NOTE - anchorNote) * noteHeight_;
    const int newScrollY = juce::jmax(0, newAnchorY - anchorScreenY);
    viewport_->setViewPosition(viewport_->getViewPositionX(), newScrollY);
}

void PianoRollContent::loadNoteHeightFromClip(magda::ClipId clipId) {
    const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
    if (clip && clip->isMidi()) {
        setNoteHeight(
            clip->midiEditorRowHeight > 0 ? clip->midiEditorRowHeight : DEFAULT_NOTE_HEIGHT, false);
    }
}

void PianoRollContent::highlightMonitoredNote(int noteNumber, bool noteOn) {
    if (keyboard_)
        keyboard_->setNotePressed(noteNumber, noteOn);
}

void PianoRollContent::ensureMonitoredNoteVisible(int noteNumber) {
    ensureNoteVisible(noteNumber);
}

void PianoRollContent::setupGridCallbacks() {
    // Handle note addition
    gridComponent_->onNoteAdded = [this](magda::ClipId clipId, double beat, int noteNumber,
                                         double lengthBeats, int velocity) {
        magda::MidiNote note;
        note.startBeat = beat;
        note.noteNumber = noteNumber;
        note.lengthBeats = lengthBeats;
        note.velocity = velocity;
        note.rackChannel = channels_.forNewNotes();
        auto cmd = std::make_unique<magda::AddMidiNoteCommand>(clipId, std::move(note));
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        // Note: UI refresh handled via ClipManagerListener::clipPropertyChanged()
    };

    // Handle pitch glide edits (MPE pitch expression overlay)
    gridComponent_->onPitchExpressionChanged =
        [](magda::ClipId clipId, size_t noteIndex,
           std::vector<magda::MidiPitchExpressionPoint> points) {
            auto cmd = std::make_unique<magda::SetNotePitchExpressionCommand>(clipId, noteIndex,
                                                                              std::move(points));
            magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        };

    // Handle note movement
    gridComponent_->onNoteMoved = [](magda::ClipId clipId, size_t noteIndex, double newBeat,
                                     int newNoteNumber) {
        // Get source clip and note
        auto* sourceClip = magda::ClipManager::getInstance().getClip(clipId);
        if (!sourceClip || noteIndex >= sourceClip->midiNotes.size())
            return;

        // A note stays in its clip wherever it moves; the clip's span decides only what plays.
        auto cmd =
            std::make_unique<magda::MoveMidiNoteCommand>(clipId, noteIndex, newBeat, newNoteNumber);
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        // Note: UI refresh handled via ClipManagerListener::clipPropertyChanged()
    };

    // Handle note copy (shift+drag)
    gridComponent_->onNoteCopied = [this](magda::ClipId clipId, size_t noteIndex, double destBeat,
                                          int destNoteNumber) {
        const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
        if (!clip || noteIndex >= clip->midiNotes.size())
            return;

        const auto& sourceNote = clip->midiNotes[noteIndex];
        magda::MidiNote copy;
        copy.startBeat = destBeat;
        copy.noteNumber = destNoteNumber;
        copy.lengthBeats = sourceNote.lengthBeats;
        copy.velocity = sourceNote.velocity;
        copy.muted = sourceNote.muted;
        copy.rackChannel = sourceNote.rackChannel;
        auto cmd = std::make_unique<magda::AddMidiNoteCommand>(clipId, std::move(copy));
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));

        // Select the newly copied note (appended at end) after the async refresh
        const auto* updatedClip = magda::ClipManager::getInstance().getClip(clipId);
        if (updatedClip && !updatedClip->midiNotes.empty()) {
            int newNoteIndex = static_cast<int>(updatedClip->midiNotes.size()) - 1;
            gridComponent_->selectNoteAfterRefresh(clipId, newNoteIndex);
        }
    };

    // Handle note resizing (single undo step)
    gridComponent_->onNotesResized = [](magda::ClipId clipId,
                                        const std::vector<size_t>& noteIndices, double lengthDelta,
                                        bool fromStart) {
        magda::resizeMidiNotesWithUndo(clipId, noteIndices, lengthDelta, fromStart);
    };

    // Handle note deletion
    gridComponent_->onNoteDeleted = [](magda::ClipId clipId, size_t noteIndex) {
        auto cmd = std::make_unique<magda::DeleteMidiNoteCommand>(clipId, noteIndex);
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        // Note: UI refresh handled via ClipManagerListener::clipPropertyChanged()
    };

    // Handle batch note movement (single undo step)
    gridComponent_->onMultipleNotesMoved =
        [](magda::ClipId clipId, std::vector<magda::MoveMultipleMidiNotesCommand::NoteMove> moves) {
            auto cmd =
                std::make_unique<magda::MoveMultipleMidiNotesCommand>(clipId, std::move(moves));
            magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        };

    // Handle note selection - update SelectionManager
    gridComponent_->onNoteSelected = [](magda::ClipId clipId, size_t noteIndex, bool isAdditive) {
        if (isAdditive) {
            magda::SelectionManager::getInstance().addNoteToSelection(clipId, noteIndex);
        } else {
            magda::SelectionManager::getInstance().selectNote(clipId, noteIndex);
        }
    };

    gridComponent_->onNoteRangeSelected = [](magda::ClipId clipId, size_t noteIndex) {
        magda::SelectionManager::getInstance().extendNoteSelectionTo(clipId, noteIndex);
    };

    // Handle batch note selection changes (lasso, deselect-all, Cmd+click toggle)
    gridComponent_->onNoteSelectionChanged = [this](magda::ClipId clipId,
                                                    const std::vector<size_t>& noteIndices) {
        if (noteIndices.empty()) {
            // Clear note selection — preserve clip selection
            magda::SelectionManager::getInstance().clearNoteSelection();
            if (midiDrawer_ && midiDrawer_->getVelocityLane()) {
                midiDrawer_->getVelocityLane()->setSelectedNoteIndices({});
                midiDrawer_->setSelectedNoteIndices({});
            } else if (velocityLane_) {
                velocityLane_->setSelectedNoteIndices({});
            }
        } else {
            magda::SelectionManager::getInstance().selectNotes(clipId, noteIndices);
        }
    };

    // Forward note drag preview to velocity lane for position sync
    gridComponent_->onNoteDragging = [this](magda::ClipId /*clipId*/, size_t noteIndex,
                                            double previewBeat, bool isDragging) {
        if (midiDrawer_ && midiDrawer_->getVelocityLane()) {
            midiDrawer_->getVelocityLane()->setNotePreviewPosition(noteIndex, previewBeat,
                                                                   isDragging);
        } else if (velocityLane_) {
            velocityLane_->setNotePreviewPosition(noteIndex, previewBeat, isDragging);
        }
    };

    // Handle quantize from right-click context menu
    gridComponent_->onQuantizeNotes = [this](magda::ClipId clipId, std::vector<size_t> noteIndices,
                                             magda::QuantizeMode mode, double gridBeats) {
        auto cmd = std::make_unique<magda::QuantizeMidiNotesCommand>(
            clipId, std::move(noteIndices), gridBeats, mode, gridOriginBeats(clipId));
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
    };

    // Handle legato from right-click context menu: stretch each selected note to
    // the next selected onset (one undo step via the batch resize command).
    gridComponent_->onLegatoNotes = [](magda::ClipId clipId,
                                       const std::vector<size_t>& noteIndices) {
        const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
        if (!clip || !clip->isMidi())
            return;
        auto newLengths = magda::computeLegatoNoteLengths(*clip, noteIndices);
        if (newLengths.empty())
            return;
        auto cmd =
            std::make_unique<magda::ResizeMultipleMidiNotesCommand>(clipId, std::move(newLengths));
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
    };

    gridComponent_->onSetBeatOne = [](magda::ClipId clipId, double contentBeat) {
        setBeatOne(clipId, contentBeat);
    };

    // Handle copy from context menu
    gridComponent_->onCopyNotes = [](magda::ClipId clipId, const std::vector<size_t>& noteIndices) {
        magda::ClipManager::getInstance().copyNotesToClipboard(clipId, noteIndices);
    };

    // Handle paste from context menu
    gridComponent_->onPasteNotes = [](magda::ClipId clipId) {
        auto& clipManager = magda::ClipManager::getInstance();
        if (!clipManager.hasNotesInClipboard())
            return;

        const auto* clip = clipManager.getClip(clipId);
        if (!clip || !clip->isMidi())
            return;

        double pasteOffset = clipManager.getNoteClipboardMinBeat();
        const auto& clipboard = clipManager.getNoteClipboard();
        std::vector<magda::MidiNote> notesToPaste;
        notesToPaste.reserve(clipboard.size());
        for (const auto& note : clipboard) {
            magda::MidiNote n = note;
            n.startBeat += pasteOffset;
            notesToPaste.push_back(n);
        }
        if (const auto* track = magda::TrackManager::getInstance().getTrack(clip->trackId))
            magda::pasteIntoLiveChannel(*track, notesToPaste);

        auto cmd = std::make_unique<magda::AddMultipleMidiNotesCommand>(
            clipId, std::move(notesToPaste), "Paste MIDI Notes");
        auto* cmdPtr = cmd.get();
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));

        const auto& inserted = cmdPtr->getInsertedIndices();
        if (!inserted.empty()) {
            magda::SelectionManager::getInstance().selectNotes(
                clipId, std::vector<size_t>(inserted.begin(), inserted.end()));
        }
    };

    // Handle duplicate from context menu
    gridComponent_->onDuplicateNotes = [this](magda::ClipId clipId,
                                              const std::vector<size_t>& noteIndices) {
        auto& clipManager = magda::ClipManager::getInstance();
        const auto* clip = clipManager.getClip(clipId);
        if (!clip || !clip->isMidi())
            return;

        const auto isInClip = [&clip](size_t idx) { return idx < clip->midiNotes.size(); };
        const auto noteAt = [&clip](size_t idx) { return clip->midiNotes[idx]; };

        std::vector<magda::MidiNote> notesToDuplicate;
        std::ranges::copy(noteIndices | std::views::filter(isInClip) |
                              std::views::transform(noteAt),
                          std::back_inserter(notesToDuplicate));

        if (!notesToDuplicate.empty()) {
            const auto starts =
                notesToDuplicate | std::views::transform(&magda::MidiNote::startBeat);
            const double offset =
                std::ranges::max(notesToDuplicate | std::views::transform(noteEndBeat)) -
                std::ranges::min(starts);
            for (auto& note : notesToDuplicate) {
                note.startBeat += offset;
            }
            auto cmd = std::make_unique<magda::AddMultipleMidiNotesCommand>(
                clipId, std::move(notesToDuplicate), "Duplicate MIDI Notes");
            auto* cmdPtr = cmd.get();
            magda::UndoManager::getInstance().executeCommand(std::move(cmd));

            const auto& inserted = cmdPtr->getInsertedIndices();
            if (!inserted.empty()) {
                magda::SelectionManager::getInstance().selectNotes(
                    clipId, std::vector<size_t>(inserted.begin(), inserted.end()));
                gridComponent_->syncSelectionFromManager();
            }
        }
    };

    // Handle delete from context menu
    gridComponent_->onDeleteNotes = [](magda::ClipId clipId, std::vector<size_t> noteIndices) {
        auto cmd =
            std::make_unique<magda::DeleteMultipleMidiNotesCommand>(clipId, std::move(noteIndices));
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));
        magda::SelectionManager::getInstance().clearNoteSelection();
    };

    // Edit cursor set from grid (Alt+click on grid line) — local to MIDI editor
    gridComponent_->onEditCursorSet = [this](double beat) { setLocalEditCursor(beat); };

    // Playhead set from grid — global arrangement transport, matching the timeline
    // ruler. The grid sends the raw beat; snap it to the transport grid here unless
    // the click held Alt (free position).
    gridComponent_->onPlayheadPositionBeatsChanged = [this](double positionBeats, bool snapToGrid) {
        // Snap to the piano-roll grid (what the user sees), not the arrangement
        // grid, which is far coarser and rounded the click down to the start.
        const double beats = snapToGrid ? snapBeatToGrid(positionBeats) : positionBeats;
        if (auto* controller = magda::TimelineController::getCurrent())
            controller->dispatch(magda::SetPlayheadPositionBeatsEvent{beats});
    };

    // Handle chord block drops from the chord panel
    gridComponent_->onChordDropped = [this](magda::ClipId clipId, double beat, double noteLength,
                                            const std::vector<std::pair<int, int>>& notes,
                                            juce::String chordName) {
        if (notes.empty())
            return;

        // Allocate chord group ID for linking notes to annotation
        auto* clipData = magda::ClipManager::getInstance().getClip(clipId);
        int groupId = clipData ? clipData->nextChordGroupId++ : 0;

        // Compound: MIDI notes + chord annotation undo as one step
        magda::CompoundOperationScope scope("Add Chord");

        std::vector<magda::MidiNote> midiNotes;
        midiNotes.reserve(notes.size());
        for (const auto& [noteNumber, velocity] : notes) {
            magda::MidiNote mn;
            mn.noteNumber = noteNumber;
            mn.velocity = velocity;
            mn.startBeat = beat;
            mn.lengthBeats = noteLength;
            mn.chordGroup = groupId;
            mn.rackChannel = channels_.forNewNotes();
            midiNotes.push_back(mn);
        }

        auto noteCmd = std::make_unique<magda::AddMultipleMidiNotesCommand>(
            clipId, std::move(midiNotes), "Add chord notes");
        magda::UndoManager::getInstance().executeCommand(std::move(noteCmd));

        if (chordName.isNotEmpty()) {
            magda::ClipInfo::ChordAnnotation annotation;
            annotation.beatPosition = beat;
            annotation.lengthBeats = noteLength;
            annotation.chordName = std::move(chordName);
            annotation.chordGroup = groupId;
            auto chordCmd = std::make_unique<magda::AddChordAnnotationCommand>(clipId, annotation);
            magda::UndoManager::getInstance().executeCommand(std::move(chordCmd));
        }
    };
}

// ============================================================================
// MidiEditorContent virtual implementations
// ============================================================================

void PianoRollContent::setGridPixelsPerBeat(double ppb) {
    if (gridComponent_)
        gridComponent_->setPixelsPerBeat(ppb);
    if (takeLanes_)
        takeLanes_->setPixelsPerBeat(ppb);
    if (showChordRow_)
        repaint();
    onChordLaneMoved();
}

void PianoRollContent::setGridPlayheadBeat(double timelineBeat) {
    playheadTimelineBeat_ = timelineBeat;
    if (gridComponent_)
        gridComponent_->setPlayheadBeat(timelineBeat);
    // The chord-band playhead is painted by this component (over the chord row),
    // so repaint that strip to keep it in step with the grid's playhead.
    if (showChordRow_)
        repaint(chordLaneLeftX(), chordRowTop(), getWidth() - chordLaneLeftX(), chordRowHeight());
}

void PianoRollContent::setGridEditCursorPosition(double pos, bool visible) {
    if (gridComponent_)
        gridComponent_->setEditCursorPosition(pos, visible);
}

void PianoRollContent::onScrollPositionChanged(int scrollX, int scrollY) {
    keyboard_->setScrollOffset(scrollY);
    if (octaveLabelStrip_)
        octaveLabelStrip_->setScrollOffset(scrollY);
    if (midiDrawer_) {
        midiDrawer_->setScrollOffset(scrollX);
    } else if (velocityLane_) {
        velocityLane_->setScrollOffset(scrollX);
    }
    if (takeLanes_)
        takeLanes_->setScrollOffset(scrollX);
    onChordLaneMoved();
}

void PianoRollContent::onGridResolutionChanged() {
    if (midiDrawer_)
        midiDrawer_->setGridBeats(gridResolutionBeats_);
    if (gridComponent_) {
        gridComponent_->setGridResolutionBeats(gridResolutionBeats_);
        gridComponent_->setSnapEnabled(snapEnabled_);

        // Sync time signature
        if (auto* controller = magda::TimelineController::getCurrent()) {
            const auto& tempo = controller->getState().tempo;
            gridComponent_->setTimeSignature(tempo.timeSignatureNumerator,
                                             tempo.timeSignatureDenominator);
        }
    }
    if (timeRuler_)
        timeRuler_->setGridResolution(gridResolutionBeats_);
}

// ============================================================================
// Paint / Layout
// ============================================================================

void PianoRollContent::paint(juce::Graphics& g) {
    g.fillAll(ActiveTheme::getPanelBackgroundColour());

    if (getWidth() <= 0 || getHeight() <= 0)
        return;

    // Left columns beside the ruler and chord lane
    const int leftColumns = ZOOM_STRIP_WIDTH + OCTAVE_LABEL_WIDTH + KEYBOARD_WIDTH;
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_LANE));
    g.fillRect(columnsLeftX(), 0, leftColumns, getHeaderHeight());

    if (showChordRow_) {
        auto chordArea = getLocalBounds();
        chordArea.removeFromLeft(columnsLeftX());
        chordArea.removeFromTop(chordRowTop());
        chordArea = chordArea.removeFromTop(chordRowHeight());
        auto header = chordArea.removeFromLeft(leftColumns);
        if (!chordFocusMode()) {
            g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
            g.setFont(FontManager::getInstance().getUIFontBold(9.0f).withExtraKerningFactor(0.15f));
            g.drawText("CHORDS", header.withTrimmedLeft(10), juce::Justification::centredLeft);
        }
        drawChordRow(g, chordArea);

        g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
        g.drawHorizontalLine(chordRowTop() + chordRowHeight() - 1,
                             static_cast<float>(columnsLeftX()), static_cast<float>(getWidth()));
    }

    // Draw velocity drawer header (if open) — only for legacy path without MidiDrawer
    if (velocityDrawerOpen_ && !midiDrawer_) {
        auto drawerHeaderArea = getLocalBounds();
        drawerHeaderArea.removeFromLeft(columnsLeftX());
        drawerHeaderArea = drawerHeaderArea.removeFromBottom(drawerHeight_);
        drawerHeaderArea = drawerHeaderArea.removeFromTop(VELOCITY_HEADER_HEIGHT);
        drawVelocityHeader(g, drawerHeaderArea);
    }
}

void PianoRollContent::paintOverChildren(juce::Graphics& g) {
    // Close the header band under the ruler through the keyboard corner.
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.fillRect(columnsLeftX(), rulerTop() + RULER_HEIGHT - 1,
               ZOOM_STRIP_WIDTH + OCTAVE_LABEL_WIDTH + KEYBOARD_WIDTH, 1);

    // Playhead over the chord blocks. The grid only draws the playhead across
    // the note grid, so mirror it in the chord-row band using the exact x the
    // grid drew (incl. loop wrap) so the two stay locked while scrolling.
    if (showChordRow_ && gridComponent_ && viewport_) {
        int gridX = 0;
        if (gridComponent_->getPlayheadDisplayX(gridX)) {
            const int contentX = viewport_->getX() + gridX - viewport_->getViewPositionX();
            if (contentX >= chordLaneLeftX() && contentX <= getWidth()) {
                paintPlayheadLine(g, static_cast<float>(contentX),
                                  static_cast<float>(chordRowTop()),
                                  static_cast<float>(chordRowTop() + chordRowHeight()));
            }
        }
    }
}

void PianoRollContent::resized() {
    auto bounds = getLocalBounds();

    // Rail, top to bottom: chord track, monitor, fold, then take lanes when the clip has takes.
    // Chord-focus mode drops the rail.
    const bool hasSidebar = sidebarWidth() > 0;
    rail_.setVisible(hasSidebar);
    rail_.setBounds(bounds.removeFromLeft(sidebarWidth()));
    channelList_->setVisible(channelListWidth() > 0);
    channelList_->setBounds(bounds.removeFromLeft(channelListWidth()));
    {
        const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
        const bool hasTakes =
            hasSidebar && clip != nullptr && clip->isMidi() && clip->midi().takes.size() >= 2;
        takeLanesToggle_->setVisible(hasTakes);
        if (hasTakes)
            takeLanesToggle_->setActive(clip->takesExpanded);
        rail_.resized();
    }

    const int leftColumns = ZOOM_STRIP_WIDTH + OCTAVE_LABEL_WIDTH + KEYBOARD_WIDTH;
    const auto layoutRuler = [&] {
        auto rulerArea = bounds.removeFromTop(RULER_HEIGHT);
        rulerArea.removeFromLeft(leftColumns);
        timeRuler_->setBounds(rulerArea);
    };

    // Chord lane above the ruler (drawn in paint); chord-focus editors keep the ruler on top.
    if (chordFocusMode() || !showChordRow_)
        layoutRuler();
    if (showChordRow_) {
        bounds.removeFromTop(chordRowHeight());
        const int detectSize = 18;
        const bool chordMode = chordFocusMode();

        chordDetectBtn_->setVisible(!chordMode);
        gridToggleBtn_->setVisible(chordMode);

        // The overlay toggle is only useful on a non-chord track when a chord
        // track exists to overlay from.
        bool onChordTrack = false;
        if (const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_)) {
            const auto* tr = magda::TrackManager::getInstance().getTrack(clip->trackId);
            onChordTrack = tr != nullptr && tr->type == magda::TrackType::Chord;
        }
        const bool overlayApplies =
            !chordMode && !onChordTrack && magda::TrackManager::getInstance().hasChordTrack();
        progressionOverlayToggle_->setVisible(overlayApplies);
        progressionOverlayToggle_->setActive(showProgressionOverlay_);

        if (chordMode) {
            // Grid show/hide toggle: right side of the ruler row at the top (the
            // ruler stays visible when the grid is hidden).
            const int gridSize = 14;
            const int rightMargin = 6;
            const int gx = chordLaneLeftX() - gridSize - rightMargin;
            const int gy = (RULER_HEIGHT - gridSize) / 2;
            gridToggleBtn_->setBounds(gx, gy, gridSize, gridSize);
            gridToggleBtn_->setActive(gridShown());  // accent when the grid is visible
        } else {
            // Rescan and overlay buttons sit at the right of the CHORDS header.
            const int detectY = chordRowTop() + (chordRowHeight() - detectSize) / 2;
            int detectX = chordLaneLeftX() - detectSize - 6;
            if (overlayApplies) {
                progressionOverlayToggle_->setBounds(detectX, detectY, detectSize, detectSize);
                detectX -= detectSize + 2;
            }
            chordDetectBtn_->setBounds(detectX, detectY, detectSize, detectSize);
        }
        if (!chordMode)
            layoutRuler();
    } else {
        chordDetectBtn_->setVisible(false);
        gridToggleBtn_->setVisible(false);
        progressionOverlayToggle_->setVisible(false);
    }

    // MIDI drawer at bottom (if open). Suppressed in chord-focus mode.
    if (velocityDrawerOpen_ && !chordFocusMode()) {
        auto drawerArea = bounds.removeFromBottom(drawerHeight_);
        if (midiDrawer_) {
            // MidiDrawerComponent gets the full width including the left column,
            // so it can place controls (e.g. PB range) in the left margin area.
            midiDrawer_->setLeftMargin(ZOOM_STRIP_WIDTH + OCTAVE_LABEL_WIDTH + KEYBOARD_WIDTH);
            midiDrawer_->setBounds(drawerArea);
            midiDrawer_->setVisible(true);
        } else if (velocityLane_) {
            // Legacy path: separate header drawn in paint(), lane below
            drawerArea.removeFromTop(VELOCITY_HEADER_HEIGHT);
            drawerArea.removeFromLeft(ZOOM_STRIP_WIDTH + OCTAVE_LABEL_WIDTH + KEYBOARD_WIDTH);
            velocityLane_->setBounds(drawerArea);
            velocityLane_->setVisible(true);
        }
    } else {
        if (midiDrawer_)
            midiDrawer_->setVisible(false);
        if (velocityLane_)
            velocityLane_->setVisible(false);
    }

    // Folded take-lanes strip (MIDI comping) — directly above the drawer, below
    // the grid, aligned to the grid's time axis.
    if (takeLanesVisible() && takeLanes_) {
        int stripH =
            juce::jmin(takeLanes_->preferredHeight(), juce::jmax(0, bounds.getHeight() / 2));
        auto stripArea = bounds.removeFromBottom(stripH);
        // Span the octave-label + keyboard columns too, used as a fixed left
        // gutter for the take name (aligned with the keyboard).
        stripArea.removeFromLeft(ZOOM_STRIP_WIDTH);
        takeLanes_->setLabelGutter(OCTAVE_LABEL_WIDTH + KEYBOARD_WIDTH);
        takeLanes_->setBounds(stripArea);
        takeLanes_->setVisible(true);
        refreshTakeLanes();
    } else if (takeLanes_) {
        takeLanes_->setVisible(false);
    }

    auto zoomStripArea = bounds.removeFromLeft(ZOOM_STRIP_WIDTH);
    verticalZoomStrip_->setBounds(zoomStripArea);

    // Octave label strip between the zoom strip and the keyboard.
    auto octaveStripArea = bounds.removeFromLeft(OCTAVE_LABEL_WIDTH);
    if (octaveLabelStrip_)
        octaveLabelStrip_->setBounds(octaveStripArea);

    // Keyboard on the left
    auto keyboardArea = bounds.removeFromLeft(KEYBOARD_WIDTH);
    keyboard_->setBounds(keyboardArea);

    // Viewport fills the remaining space
    viewport_->setBounds(bounds);

    // Update the grid size
    updateGridSize();
    updateTimeRuler();
    updateVelocityLane();

    // Center on notes (or C4) on first layout
    if (needsInitialCentering_ && viewport_->getHeight() > 0) {
        centerOnNotes();
        needsInitialCentering_ = false;
    }
}

// ============================================================================
// Mouse
// ============================================================================

void PianoRollContent::mouseDown(const juce::MouseEvent& e) {
    // Chord lane click: offer it to the subclass hook (chord-clip add). The
    // standard piano roll's hook returns false, so the event falls through.
    if (showChordRow_ && e.y >= chordRowTop() && e.y < chordRowTop() + chordRowHeight()) {
        const int leftPanelWidth = chordLaneLeftX();
        if (e.x >= leftPanelWidth && horizontalZoom_ > 0.0) {
            if (onChordRowClicked(chordRowBeatForX(e.x)))
                return;
        }
    }

    MidiEditorContent::mouseDown(e);
}

double PianoRollContent::chordRowBeatForX(int x) const {
    if (horizontalZoom_ <= 0.0)
        return 0.0;
    const int leftPanelWidth = chordLaneLeftX();
    const int scrollX = viewport_ ? viewport_->getViewPositionX() : 0;
    const double absBeat = (x - leftPanelWidth + scrollX - GRID_LEFT_PADDING) / horizontalZoom_;
    double clipStartBeats = 0.0;
    if (const auto* clip = (editingClipId_ != magda::INVALID_CLIP_ID)
                               ? magda::ClipManager::getInstance().getClip(editingClipId_)
                               : nullptr) {
        if (!relativeTimeMode_ && clip->view != magda::ClipView::Session)
            clipStartBeats = clip->placement.startBeat;
    }
    return juce::jmax(0.0, absBeat - clipStartBeats);
}

std::optional<chord_function::Key> PianoRollContent::progressionKey(const magda::ClipInfo& clip) {
    std::vector<std::pair<magda::music::ChordRoot, magda::music::ChordQuality>> spelled;
    for (const auto& annotation : clip.chordAnnotations) {
        const auto spec = magda::music::ChordEngine::parseChordName(annotation.chordName);
        spelled.emplace_back(spec.root, spec.quality);
    }
    return chord_function::estimateKey(spelled);
}

int PianoRollContent::chordRowXForBeat(double clipRelativeBeat) const {
    const int leftPanelWidth = chordLaneLeftX();
    const int scrollX = viewport_ ? viewport_->getViewPositionX() : 0;
    double clipStartBeats = 0.0;
    if (const auto* clip = (editingClipId_ != magda::INVALID_CLIP_ID)
                               ? magda::ClipManager::getInstance().getClip(editingClipId_)
                               : nullptr) {
        if (!relativeTimeMode_ && clip->view != magda::ClipView::Session)
            clipStartBeats = clip->placement.startBeat;
    }
    const double absBeat = clipRelativeBeat + clipStartBeats;
    return leftPanelWidth + static_cast<int>(absBeat * horizontalZoom_) + GRID_LEFT_PADDING -
           scrollX;
}

void PianoRollContent::redetectChords() {
    detectChordsFromNotes();
}

void PianoRollContent::showNoteAt(size_t noteIndex, double beat, double length) {
    if (gridComponent_)
        gridComponent_->showNoteAt(getEditingClipId(), noteIndex, beat, length);
}

void PianoRollContent::setGridToggleActive(bool on) {
    if (gridToggleBtn_)
        gridToggleBtn_->setActive(on);
}

void PianoRollContent::mouseWheelMove(const juce::MouseEvent& e,
                                      const juce::MouseWheelDetails& wheel) {
    int headerHeight = getHeaderHeight();
    const int leftPanelWidth = chordLaneLeftX();
    const bool overRuler =
        e.y >= rulerTop() && e.y < rulerTop() + RULER_HEIGHT && e.x >= leftPanelWidth;
    const auto gesture = magda::GestureRouter::getInstance().resolve(
        magda::GestureContext::PianoRoll,
        overRuler ? magda::GestureArea::Ruler : magda::GestureArea::Main, wheel, e.mods,
        e.getPosition());

    // Check if mouse is over the chord row band (below the ruler, when visible)
    if (showChordRow_ && e.y >= chordRowTop() && e.y < chordRowTop() + chordRowHeight() &&
        e.x >= leftPanelWidth) {
        if (gesture.type == magda::GestureActionType::ScrollHorizontal &&
            timeRuler_->onScrollRequested) {
            int scrollAmount = static_cast<int>(-gesture.magnitude);
            if (scrollAmount != 0)
                timeRuler_->onScrollRequested(scrollAmount);
            return;
        }
    }

    // Check if mouse is over the time ruler area (very top)
    if (overRuler) {
        if (gesture.type == magda::GestureActionType::ScrollHorizontal &&
            timeRuler_->onScrollRequested) {
            int scrollAmount = static_cast<int>(-gesture.magnitude);
            if (scrollAmount != 0)
                timeRuler_->onScrollRequested(scrollAmount);
            return;
        }
    }

    // Check if mouse is over the keyboard area (left side, below header)
    if (e.x >= columnsLeftX() + ZOOM_STRIP_WIDTH && e.x < leftPanelWidth && e.y >= headerHeight) {
        if (gesture.type == magda::GestureActionType::ScrollVertical &&
            keyboard_->onScrollRequested) {
            int scrollAmount = static_cast<int>(-gesture.magnitude);
            if (scrollAmount != 0)
                keyboard_->onScrollRequested(scrollAmount);
            return;
        }
    }

    if (gesture.type == magda::GestureActionType::ScrollHorizontal && viewport_) {
        viewport_->setViewPosition(viewport_->getViewPositionX() -
                                       static_cast<int>(gesture.magnitude),
                                   viewport_->getViewPositionY());
        return;
    }

    if (gesture.type == magda::GestureActionType::ScrollVertical && viewport_) {
        viewport_->setViewPosition(viewport_->getViewPositionX(),
                                   viewport_->getViewPositionY() -
                                       static_cast<int>(gesture.magnitude));
        return;
    }

    if (gesture.type == magda::GestureActionType::ZoomHorizontal) {
        double zoomFactor = std::pow(2.0, static_cast<double>(gesture.magnitude));
        int mouseXInViewport = e.x - leftPanelWidth;
        performWheelZoom(zoomFactor, mouseXInViewport);
        return;
    }

    if (gesture.type == magda::GestureActionType::ZoomVertical) {
        int mouseYInContent = e.y - headerHeight + viewport_->getViewPositionY();
        int anchorNote = MAX_NOTE - (mouseYInContent / noteHeight_);

        const int heightDelta = magda::quantizedGestureStep(gesture.magnitude);
        if (heightDelta == 0)
            return;
        setNoteHeightAnchored(noteHeight_ + heightDelta, anchorNote, e.y - headerHeight, true);
        return;
    }

    // Regular scroll - don't handle, let default JUCE event propagation work
    // (The viewport will receive the event through normal component hierarchy)
}

// ============================================================================
// Grid sizing (PianoRoll-specific)
// ============================================================================

void PianoRollContent::updateGridSize() {
    auto& clipManager = magda::ClipManager::getInstance();
    const auto* clip =
        editingClipId_ != magda::INVALID_CLIP_ID ? clipManager.getClip(editingClipId_) : nullptr;

    // Always use the full arrangement length for the grid
    double displayLengthBeats = magda::TimelineState{}.timelineLengthBeats;
    if (auto* controller = magda::TimelineController::getCurrent())
        displayLengthBeats = controller->getState().timelineLengthBeats;

    // Calculate clip position and length in beats
    double clipStartBeats = 0.0;
    double clipLengthBeats = 0.0;

    // When multiple clips are selected, compute the combined range
    const auto& selectedClipIds = gridComponent_->getSelectedClipIds();
    if (selectedClipIds.size() > 1) {
        if (const auto span = selectionSpanBeats(selectedClipIds)) {
            clipStartBeats = span->startBeat;
            clipLengthBeats = span->endBeat - span->startBeat;
        }
    } else if (clip) {
        if (clip->loopEnabled || clip->view == magda::ClipView::Session) {
            // Looped clips and session clips: show content from bar 1
            clipStartBeats = 0.0;
            clipLengthBeats = clip->placement.lengthBeats;
        } else {
            clipStartBeats = clip->placement.startBeat;
            clipLengthBeats = clip->placement.lengthBeats;
        }
    }

    // Refresh the folded-pitch axis before sizing — the row count drives height.
    rebuildFoldMap();

    int gridWidth = juce::jmax(viewport_->getWidth(),
                               static_cast<int>(displayLengthBeats * horizontalZoom_) + 100);
    int gridHeight = foldMap_.rowCount() * noteHeight_;

    gridComponent_->setSize(gridWidth, gridHeight);

    gridComponent_->setRelativeMode(relativeTimeMode_);
    gridComponent_->setClipStartBeats(clipStartBeats);
    gridComponent_->setClipLengthBeats(clipLengthBeats);
    gridComponent_->setTimelineLengthBeats(displayLengthBeats);

    // Pass loop region data to grid
    if (clip && selectedClipIds.size() <= 1) {
        double tempo = 120.0;
        if (auto* controller = magda::TimelineController::getCurrent()) {
            tempo = controller->getState().tempo.bpm;
        }
        // Both values are timeline beats, which is what the grid draws in. A
        // MIDI clip keeps them on the container; an audio clip's loop is a
        // source region that has to come back through the project tempo.
        const double loopOffsetBeats = clip->loopStartInBeats(tempo);
        const double sourceLengthBeats = clip->loopLengthInBeats(tempo);
        gridComponent_->setLoopRegion(loopOffsetBeats, sourceLengthBeats, clip->loopEnabled);
    } else {
        gridComponent_->setLoopRegion(0.0, 0.0, false);
    }

    if (takeLanes_)
        refreshTakeLanes();
}

// Loop region is now handled by MidiEditorContent::updateTimeRuler()

void PianoRollContent::updateGridLoopRegion() {
    if (draggingLoopRegion_) {
        gridComponent_->setLoopRegion(previewLoopStartBeats_, previewLoopLengthBeats_, true);
    }
}

void PianoRollContent::setGridPhasePreview(double beats, bool active) {
    gridComponent_->setPhasePreview(beats, active);
}

// ============================================================================
// Relative time mode (PianoRoll-specific multi-clip handling)
// ============================================================================

void PianoRollContent::setRelativeTimeMode(bool relative) {
    if (relativeTimeMode_ != relative) {
        relativeTimeMode_ = relative;

        // Reload clips based on new mode
        if (editingClipId_ != magda::INVALID_CLIP_ID) {
            auto& clipManager = magda::ClipManager::getInstance();
            auto& selectionManager = magda::SelectionManager::getInstance();
            const auto* clip = clipManager.getClip(editingClipId_);
            if (clip && clip->isMidi()) {
                magda::TrackId trackId = clip->trackId;

                // Get all selected clips
                const auto& selectedClipsSet = selectionManager.getSelectedClips();
                std::vector<magda::ClipId> selectedMidiClips;

                // Filter selected clips to only MIDI clips on this track
                for (magda::ClipId id : selectedClipsSet) {
                    auto* c = clipManager.getClip(id);
                    if (c && c->isMidi() && c->trackId == trackId) {
                        selectedMidiClips.push_back(id);
                    }
                }

                // If no selected clips or selected clips are on different track, use just the
                // primary
                if (selectedMidiClips.empty()) {
                    selectedMidiClips.push_back(editingClipId_);
                }

                if (relative) {
                    // Relative mode: show only selected clips
                    gridComponent_->setClips(trackId, selectedMidiClips, selectedMidiClips);
                } else {
                    // Absolute mode: show MIDI clips on this track matching the editing clip's view
                    auto allClipsOnTrack = clipManager.getClipsOnTrack(trackId, clip->view);

                    // Filter to MIDI clips only
                    std::vector<magda::ClipId> allMidiClips;
                    for (magda::ClipId id : allClipsOnTrack) {
                        auto* c = clipManager.getClip(id);
                        if (c && c->isMidi()) {
                            allMidiClips.push_back(id);
                        }
                    }

                    gridComponent_->setClips(trackId, selectedMidiClips, allMidiClips);
                }
            }
        }

        updateGridSize();  // Grid size changes between modes
        updateTimeRuler();
        updateVelocityLane();

        scrollToClipStartForTimeMode();
    }
}

void PianoRollContent::setChordRowVisible(bool visible) {
    if (showChordRow_ != visible) {
        showChordRow_ = visible;
        resized();
        repaint();
    }
}

// setVelocityDrawerVisible is now in the base class MidiEditorContent

// ============================================================================
// Activation
// ============================================================================

void PianoRollContent::onActivated() {
    installMidiNoteMonitor();

    magda::ClipId selectedClip = magda::ClipManager::getInstance().getSelectedClip();
    if (selectedClip != magda::INVALID_CLIP_ID) {
        const auto* clip = magda::ClipManager::getInstance().getClip(selectedClip);
        if (clip && clip->isMidi()) {
            editingClipId_ = selectedClip;
            gridComponent_->setClip(selectedClip);

            // Session clips and looping arrangement clips are locked to relative mode
            bool forceRelative = (clip->view == magda::ClipView::Session) || clip->loopEnabled;
            if (forceRelative) {
                setRelativeTimeMode(true);
            }

            syncChordLaneFromClip();

            updateGridSize();
            updateTimeRuler();
            updateVelocityLane();
            fitViewToNewContent(clip->trackId, clip->view, {selectedClip});
        }
    }
    repaint();
}

void PianoRollContent::onDeactivated() {
    uninstallMidiNoteMonitor();
    if (keyboard_)
        keyboard_->clearPressedNotes();
}

// ============================================================================
// ClipManagerListener
// ============================================================================

void PianoRollContent::clipsChanged() {
    if (editingClipId_ != magda::INVALID_CLIP_ID) {
        auto& clipManager = magda::ClipManager::getInstance();
        const auto* clip = clipManager.getClip(editingClipId_);
        if (!clip) {
            gridComponent_->setClip(magda::INVALID_CLIP_ID);
            if (midiDrawer_)
                midiDrawer_->setClip(magda::INVALID_CLIP_ID);
            else if (velocityLane_)
                velocityLane_->setClip(magda::INVALID_CLIP_ID);
        } else {
            // Re-fetch all clips on this track (a split/delete may have changed the list)
            magda::TrackId trackId = clip->trackId;
            auto& selectionManager = magda::SelectionManager::getInstance();
            const auto& selectedClipsSet = selectionManager.getSelectedClips();

            std::vector<magda::ClipId> selectedMidiClips;
            for (magda::ClipId id : selectedClipsSet) {
                auto* c = clipManager.getClip(id);
                if (c && c->isMidi() && c->trackId == trackId) {
                    selectedMidiClips.push_back(id);
                }
            }
            if (selectedMidiClips.empty()) {
                selectedMidiClips.push_back(editingClipId_);
            }

            if (relativeTimeMode_) {
                gridComponent_->setClips(trackId, selectedMidiClips, selectedMidiClips);
            } else {
                // Only show clips matching the editing clip's view (arrangement or session)
                auto allClipsOnTrack = clipManager.getClipsOnTrack(trackId, clip->view);
                std::vector<magda::ClipId> allMidiClips;
                for (magda::ClipId id : allClipsOnTrack) {
                    auto* c = clipManager.getClip(id);
                    if (c && c->isMidi()) {
                        allMidiClips.push_back(id);
                    }
                }
                gridComponent_->setClips(trackId, selectedMidiClips, allMidiClips);
            }
        }
    }
    MidiEditorContent::clipsChanged();
    updateVelocityLane();

    // The comparison overlay reads the chord track's progression, which lives on
    // a different track than this editor — repaint so it refreshes when chords
    // are added, moved off the chord track, or cleared.
    if (showProgressionOverlay_)
        repaint();
}

std::vector<magda::ClipId> PianoRollContent::shownClipIds() const {
    return gridComponent_ ? gridComponent_->getClipIds() : MidiEditorContent::shownClipIds();
}

void PianoRollContent::clipPropertyChanged(magda::ClipId clipId) {
    // A chord-track clip change won't be "displayed" here, but the comparison
    // overlay still needs to reflect it.
    if (showProgressionOverlay_)
        repaint();

    // Check if this clip is one of the displayed clips
    const auto& displayedClips = gridComponent_->getClipIds();
    bool isDisplayed = false;
    for (magda::ClipId id : displayedClips) {
        if (id == clipId) {
            isDisplayed = true;
            break;
        }
    }

    if (isDisplayed) {
        // Defer UI refresh asynchronously to prevent deleting components during event handling
        juce::Component::SafePointer<PianoRollContent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, clipId]() {
            if (auto* self = safeThis.getComponent()) {
                // Re-evaluate force-relative mode (loop may have been toggled)
                const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
                if (clip && clip->isMidi()) {
                    bool forceRelative =
                        (clip->view == magda::ClipView::Session) || clip->loopEnabled;
                    if (forceRelative) {
                        self->setRelativeTimeMode(true);
                    }
                }
                const bool placementMoved =
                    clip && !self->relativeTimeMode_ &&
                    (std::isnan(self->lastScrolledPlacementStartBeat_) ||
                     std::abs(clip->placement.startBeat - self->lastScrolledPlacementStartBeat_) >
                         0.0001);

                // Sync chord annotations with their linked notes
                self->syncChordAnnotations(clipId);
                self->keepSelectionEditable();

                // Auto-clear chord annotations if notes were all deleted
                if (clip && clip->midiNotes.empty() && !clip->chordAnnotations.empty()) {
                    magda::ClipManager::getInstance().clearChordAnnotations(clipId);
                }

                self->applyClipGridSettings();
                self->loadNoteHeightFromClip(self->editingClipId_);
                self->updateGridSize();
                // Relayout so the take-lanes strip appears/resizes when takes or
                // the takesExpanded toggle change.
                self->resized();
                self->updateTimeRuler();
                self->updateVelocityLane();
                if (placementMoved)
                    self->scrollToClipStartForTimeMode();
                self->repaint();
            }
        });
    }
}

void PianoRollContent::clipSelectionChanged(magda::ClipId clipId) {
    if (clipId == magda::INVALID_CLIP_ID) {
        // Selection cleared - clear the piano roll
        editingClipId_ = magda::INVALID_CLIP_ID;
        gridComponent_->setClip(magda::INVALID_CLIP_ID);
        if (keyboard_)
            keyboard_->clearPressedNotes();
        updateGridSize();
        updateTimeRuler();
        updateVelocityLane();
        repaint();
        return;
    }

    if (clipId != magda::INVALID_CLIP_ID) {
        auto& clipManager = magda::ClipManager::getInstance();
        auto& selectionManager = magda::SelectionManager::getInstance();
        const auto* clip = clipManager.getClip(clipId);
        if (clip && clip->isMidi()) {
            editingClipId_ = clipId;
            if (keyboard_)
                keyboard_->clearPressedNotes();
            loadNoteHeightFromClip(editingClipId_);
            syncChordLaneFromClip();

            magda::TrackId trackId = clip->trackId;

            // Get all selected clips
            const auto& selectedClipsSet = selectionManager.getSelectedClips();

            std::vector<magda::ClipId> selectedMidiClips;

            // Filter selected clips to only MIDI clips on this track
            for (magda::ClipId id : selectedClipsSet) {
                auto* c = clipManager.getClip(id);
                if (c && c->isMidi() && c->trackId == trackId) {
                    selectedMidiClips.push_back(id);
                }
            }

            // If no selected clips or selected clips are on different track, use just the primary
            if (selectedMidiClips.empty()) {
                selectedMidiClips.push_back(clipId);
            }

            if (relativeTimeMode_) {
                // Relative mode: show only selected clips
                gridComponent_->setClips(trackId, selectedMidiClips, selectedMidiClips);
            } else {
                // Absolute mode: show MIDI clips on this track matching the editing clip's view
                auto allClipsOnTrack = clipManager.getClipsOnTrack(trackId, clip->view);

                // Filter to MIDI clips only
                std::vector<magda::ClipId> allMidiClips;
                for (magda::ClipId id : allClipsOnTrack) {
                    auto* c = clipManager.getClip(id);
                    if (c && c->isMidi()) {
                        allMidiClips.push_back(id);
                    }
                }

                gridComponent_->setClips(trackId, selectedMidiClips, allMidiClips);
            }

            // Session clips are locked to relative mode
            bool forceRelative = (clip->view == magda::ClipView::Session);
            if (forceRelative) {
                setRelativeTimeMode(true);
            }

            updateGridSize();
            updateTimeRuler();
            updateVelocityLane();
            fitViewToNewContent(trackId, clip->view, selectedMidiClips);

            repaint();
        }
    }
}

void PianoRollContent::clipDragPreview(magda::ClipId clipId, double startBeat, double lengthBeats) {
    if (clipId != editingClipId_)
        return;

    gridComponent_->setClipStartBeats(startBeat);
    gridComponent_->setClipLengthBeats(lengthBeats);
    timeRuler_->setTimeOffset(startBeat);
    timeRuler_->setClipLength(lengthBeats);
}

// ============================================================================
// SelectionManagerListener
// ============================================================================

void PianoRollContent::selectionTypeChanged(magda::SelectionType /*newType*/) {
    // Selection type changed - refresh the view
    repaint();
}

void PianoRollContent::multiClipSelectionChanged(const std::unordered_set<magda::ClipId>& clipIds) {
    // Multi-clip selection changed - update piano roll to show selected clips
    if (clipIds.empty()) {
        return;
    }

    auto& clipManager = magda::ClipManager::getInstance();

    // Get the first clip to determine the track
    magda::ClipId firstClipId = *clipIds.begin();
    const auto* firstClip = clipManager.getClip(firstClipId);
    if (!firstClip || !firstClip->isMidi()) {
        return;
    }

    magda::TrackId trackId = firstClip->trackId;

    // Filter selected clips to only MIDI clips on this track
    std::vector<magda::ClipId> selectedMidiClips;
    for (magda::ClipId id : clipIds) {
        auto* c = clipManager.getClip(id);
        if (c && c->isMidi() && c->trackId == trackId) {
            selectedMidiClips.push_back(id);
        }
    }

    if (selectedMidiClips.empty()) {
        return;
    }

    // Update editing clip ID to the first selected clip
    editingClipId_ = selectedMidiClips[0];
    if (keyboard_)
        keyboard_->clearPressedNotes();

    // Session clips are locked to relative mode
    bool forceRelative = (firstClip->view == magda::ClipView::Session);
    if (forceRelative) {
        setRelativeTimeMode(true);
    }

    gridComponent_->setClips(trackId, selectedMidiClips, selectedMidiClips);

    updateGridSize();
    updateTimeRuler();
    updateVelocityLane();
    fitViewToNewContent(trackId, firstClip->view, selectedMidiClips);
    repaint();
}

void PianoRollContent::noteSelectionChanged(const magda::NoteSelection& selection) {
    const auto* clip = magda::ClipManager::getInstance().getClip(selection.clipId);
    if (clip == nullptr || !channels_.any()) {
        setVelocityLaneSelectedNotes(selection.noteIndices);
        return;
    }
    const auto isNoteWhere = [clip](auto&& test) {
        return [clip, test](size_t index) {
            return index < clip->midiNotes.size() && test(clip->midiNotes[index]);
        };
    };
    std::vector<size_t> inLanes;
    std::ranges::copy_if(selection.noteIndices, std::back_inserter(inLanes),
                         isNoteWhere([this](const magda::MidiNote& note) {
                             return channels_.rowOf(note) == channels_.active();
                         }));
    setVelocityLaneSelectedNotes(inLanes);

    // Select All and a range take every channel's notes. Not from here: the other listeners are
    // still being told of this selection.
    if (!std::ranges::all_of(selection.noteIndices, isNoteWhere([this](const magda::MidiNote& n) {
                                 return channels_.isEditable(n);
                             })))
        juce::MessageManager::callAsync([safe = juce::Component::SafePointer(this)] {
            if (safe != nullptr)
                safe->keepSelectionEditable();
        });
}

// ============================================================================
// Channels of a multichannel rack (#3938)
// ============================================================================

void PianoRollContent::setupChannels() {
    channelList_ = std::make_unique<magda::PianoRollChannelList>(channels_);
    addChildComponent(*channelList_);

    // A click on a note can change the channels, and a refresh deletes the note's component.
    const auto later = [this](void (PianoRollContent::*handle)()) {
        return [safe = juce::Component::SafePointer(this), handle] {
            juce::MessageManager::callAsync([safe, handle] {
                if (safe != nullptr)
                    (safe.getComponent()->*handle)();
            });
        };
    };
    channels_.onChanged = later(&PianoRollContent::channelsChanged);
    channels_.onActiveChanged = later(&PianoRollContent::activeChannelChanged);

    if (auto* velocity = midiDrawer_ ? midiDrawer_->getVelocityLane() : nullptr)
        velocity->setShownNotes([this](const magda::MidiNote& note) {
            return !channels_.any() || channels_.rowOf(note) == channels_.active();
        });
    if (midiDrawer_)
        midiDrawer_->setExpressionNotes([this](const magda::MidiNote& note) {
            return !channels_.any() || channels_.rowOf(note) == channels_.active();
        });
}

void PianoRollContent::channelsChanged() {
    keepSelectionEditable();
    if (foldEnabled_)
        rebuildFoldMap();
    gridComponent_->refreshNotes();
    activeChannelChanged();
    resized();
    repaint();
}

void PianoRollContent::activeChannelChanged() {
    noteSelectionChanged(magda::SelectionManager::getInstance().getNoteSelection());
    updateVelocityLane();
    if (midiDrawer_)
        midiDrawer_->repaint();
}

void PianoRollContent::refreshChannelList() {
    if (channelList_ == nullptr)
        return;
    const auto isOrphan = [this](const magda::MidiNote& note) {
        return channels_.rowOf(note) == magda::PianoRollChannels::kNoChannel;
    };
    const auto hasOrphans = [&isOrphan](magda::ClipId id) {
        const auto* clip = magda::ClipManager::getInstance().getClip(id);
        return clip != nullptr && std::ranges::any_of(clip->midiNotes, isOrphan);
    };
    channelList_->refresh(channels_.any() &&
                          std::ranges::any_of(gridComponent_->getClipIds(), hasOrphans));
}

void PianoRollContent::keepSelectionEditable() {
    auto& selectionManager = magda::SelectionManager::getInstance();
    const auto selection = selectionManager.getNoteSelection();
    const auto* clip = magda::ClipManager::getInstance().getClip(selection.clipId);
    if (!channels_.any() || clip == nullptr ||
        !std::ranges::contains(gridComponent_->getClipIds(), selection.clipId))
        return;

    std::vector<size_t> editable;
    std::ranges::copy_if(selection.noteIndices, std::back_inserter(editable), [&](size_t index) {
        return index < clip->midiNotes.size() && channels_.isEditable(clip->midiNotes[index]);
    });
    if (editable.size() == selection.noteIndices.size())
        return;
    if (editable.empty())
        selectionManager.clearNoteSelection();
    else
        selectionManager.selectNotes(selection.clipId, editable);
    gridComponent_->syncSelectionFromManager();
}

// ============================================================================
// Public Methods
// ============================================================================

void PianoRollContent::setClip(magda::ClipId clipId) {
    // Chord-focus editors always show the chord lane, independent of the
    // per-track chord-engine auto-show used by the standard piano roll.
    if (chordFocusMode())
        setChordRowVisible(true);

    if (editingClipId_ != clipId) {
        editingClipId_ = clipId;
        loadNoteHeightFromClip(editingClipId_);
        syncChordLaneFromClip();
        gridComponent_->setClip(clipId);
        if (keyboard_)
            keyboard_->clearPressedNotes();
        updateGridSize();
        updateTimeRuler();
        updateVelocityLane();

        if (const auto* clip = magda::ClipManager::getInstance().getClip(clipId))
            fitViewToNewContent(clip->trackId, clip->view, {clipId});

        repaint();
    }
}

// ============================================================================
// Drawing helpers
// ============================================================================

void PianoRollContent::drawSpineChordBlock(juce::Graphics& g, juce::Rectangle<int> block,
                                           const magda::ClipInfo::ChordAnnotation& annotation,
                                           const magda::ClipInfo& clip,
                                           std::optional<chord_function::Key> key,
                                           juce::Colour spine, bool lit, bool previewing) const {
    const auto bounds = block.toFloat();
    g.setColour(previewing ? spine.withAlpha(0.25f)
                           : ActiveTheme::getColour(lit ? ActiveTheme::MIDI_CHORD_BLOCK_CURRENT
                                                        : ActiveTheme::MIDI_CHORD_BLOCK));
    g.fillRoundedRectangle(bounds, 4.0f);
    g.setColour(spine);
    g.fillRoundedRectangle(bounds.withWidth(juce::jmin(4.0f, bounds.getWidth())), 2.0f);
    if (block.getWidth() < 28)
        return;

    auto& fonts = FontManager::getInstance();
    const auto spec = magda::music::ChordEngine::parseChordName(annotation.chordName);
    const auto degree = key.has_value()
                            ? chord_function::romanNumeral(spec.root, spec.quality, *key)
                            : juce::String();
    const auto notes = annotation.chordGroup > 0
                           ? std::ranges::count(clip.midiNotes, annotation.chordGroup,
                                                &magda::MidiNote::chordGroup)
                           : 0;

    const float nameSize = juce::jlimit(13.0f, 24.0f, bounds.getHeight() * 0.2f);
    const int nameHeight = juce::roundToInt(nameSize * 1.3f);
    const bool detail = (degree.isNotEmpty() || notes > 0) && block.getHeight() >= nameHeight + 30;
    auto text = block.reduced(18, 8);
    auto stack = text.withSizeKeepingCentre(text.getWidth(), nameHeight + (detail ? 20 : 0));

    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
    g.setFont(fonts.getUIFontMedium(nameSize));
    g.drawText(magda::music::NotationSettings::getInstance().format(annotation.chordName),
               stack.removeFromTop(nameHeight), juce::Justification::centredLeft, true);
    if (!detail)
        return;

    auto row = stack.withHeight(16);
    if (degree.isNotEmpty()) {
        const auto font = fonts.getMonoFont(12.0f);
        g.setFont(font);
        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
        const int width =
            juce::roundToInt(std::ceil(juce::GlyphArrangement::getStringWidth(font, degree))) + 2;
        g.drawText(degree, row.removeFromLeft(width), juce::Justification::centredLeft, false);
        row.removeFromLeft(8);
    }
    g.setColour(spine.withAlpha(0.9f));
    for (int i = 0; i < notes && row.getWidth() >= 8; ++i)
        g.fillEllipse(row.removeFromLeft(8).toFloat().withSizeKeepingCentre(5.0f, 5.0f));
}

void PianoRollContent::drawChordRow(juce::Graphics& g, juce::Rectangle<int> area) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::MIDI_LANE));
    g.fillRect(area);

    // Draw bottom border
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawLine(static_cast<float>(area.getX()), static_cast<float>(area.getBottom() - 1),
               static_cast<float>(area.getRight()), static_cast<float>(area.getBottom() - 1), 1.0f);

    // Get chord annotations from the editing clip
    const auto* clip = (editingClipId_ != magda::INVALID_CLIP_ID)
                           ? magda::ClipManager::getInstance().getClip(editingClipId_)
                           : nullptr;

    // Chord-block layout (#1504):
    //   chord-track chord -> LEFT, with the accent spine
    //   MIDI-track chord  -> RIGHT, no decoration (always the same spot)
    // On the chord track's own editor the blocks ARE chord-track chords (left +
    // spine). On a normal track the MIDI chord sits right/bare, and when the
    // overlay is on the intended chord-track chord is added left + spine. The
    // overlay's chord-track progression is drawn even where this track has no
    // chord of its own (the master-blocks pass after the own-chord loop).
    const bool isChordTrackLane =
        clip != nullptr && clip->trackId == magda::TrackManager::getInstance().getChordTrackId();
    const bool overlay = showProgressionOverlay_ && !isChordTrackLane;
    const auto master = overlay ? magda::ChordProgressionContext::current()
                                : std::vector<magda::ProgressionChord>{};

    const bool haveOwnChords = clip != nullptr && !clip->chordAnnotations.empty();
    if (!clip || (!haveOwnChords && master.empty())) {
        // Empty-state hint. The chord lane is populated by chord detection, so
        // say how to get chords here: the chord-track editor adds them on click;
        // a normal track detects them from its own notes via the scan button.
        g.setColour(ActiveTheme::getSecondaryTextColour().withAlpha(0.4f));
        g.setFont(FontManager::getInstance().getUIFont(10.0f));
        const juce::String hint = chordFocusMode()
                                      ? "Click the lane to add a chord"
                                      : "No chords - press the scan button to detect from notes";
        g.drawText(hint, area.reduced(8, 0), juce::Justification::centredLeft, true);
        return;
    }

    int scrollX = viewport_ ? viewport_->getViewPositionX() : 0;
    g.setFont(FontManager::getInstance().getUIFont(11.0f));

    // Chord annotations use clip-relative beat positions (0, 4, 8...).
    // In absolute mode the viewport is scrolled to the clip's start, so we
    // must offset annotation positions by the clip's start beat.
    double clipStartBeats = 0.0;
    if (!relativeTimeMode_ && clip->view != magda::ClipView::Session) {
        clipStartBeats = clip->placement.startBeat;
    }

    // The accent spine takes its colour from the chord track (the chord that
    // owns the spine always belongs to the chord track, whether shown on its
    // own lane or as an overlay on a MIDI track).
    juce::Colour chordTrackColour = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);
    if (auto* chordTrackInfo = magda::TrackManager::getInstance().getTrack(
            magda::TrackManager::getInstance().getChordTrackId()))
        chordTrackColour = chordTrackInfo->colour;
    auto intendedAt = [&](double absBeat) -> juce::String {
        for (const auto& mc : master)
            if (absBeat >= mc.startBeat - 0.01 && absBeat < mc.startBeat + mc.lengthBeats - 0.01)
                return mc.name;
        return {};
    };

    double playheadClipBeat = -1.0;
    if (playheadTimelineBeat_ >= 0.0) {
        playheadClipBeat = playheadTimelineBeat_ - clip->placement.startBeat;
        const double span = clip->placement.lengthBeats;
        if (clip->view == magda::ClipView::Session && span > 0.0)
            playheadClipBeat = std::fmod(std::max(0.0, playheadClipBeat), span);
    }

    // The chord editor draws its own chords large, with a spine, their degree and a dot per note;
    // the degree reads against the key the progression itself suggests.
    const bool spineBlocks = chordFocusMode() && isChordTrackLane;
    const auto laneKey = spineBlocks ? progressionKey(*clip) : std::nullopt;

    for (const auto& annotation : clip->chordAnnotations) {
        double absBeat = annotation.beatPosition + clipStartBeats;
        int startX = static_cast<int>(absBeat * horizontalZoom_) + GRID_LEFT_PADDING - scrollX;
        int endX = static_cast<int>((absBeat + annotation.lengthBeats) * horizontalZoom_) +
                   GRID_LEFT_PADDING - scrollX;

        // Skip if out of view
        if (endX < 0 || startX > area.getWidth())
            continue;

        // Clip to visible area
        int drawStartX = juce::jmax(0, startX) + area.getX();
        int drawEndX = juce::jmin(area.getWidth(), endX) + area.getX();

        // The chord editor's blocks fill its lane; elsewhere an 18px block centred in it.
        const int blockHeight = chordFocusMode() ? juce::jmax(18, area.getHeight() - 8) : 18;
        auto blockBounds = juce::Rectangle<int>(drawStartX + 1, area.getCentreY() - blockHeight / 2,
                                                drawEndX - drawStartX - 2, blockHeight);
        const bool selected =
            selectedChordGroup() != 0 && annotation.chordGroup == selectedChordGroup();
        const bool previewing =
            previewChordGroup() != 0 && annotation.chordGroup == previewChordGroup();
        const auto accent = ActiveTheme::getColour(ActiveTheme::ACCENT_PRIMARY);

        // The intended chord-track chord shown alongside this track's chord.
        // (Agreement/disagreement signalling is deferred — see follow-up issue.)
        const juce::String intendedName = overlay ? intendedAt(absBeat) : juce::String();
        const bool comparing = intendedName.isNotEmpty();

        // Blue-tinted block with a 2px left edge; the chord under the playhead fills stronger.
        const bool current = playheadClipBeat >= annotation.beatPosition &&
                             playheadClipBeat < annotation.beatPosition + annotation.lengthBeats;
        if (spineBlocks) {
            drawSpineChordBlock(g, blockBounds, annotation, *clip, laneKey,
                                previewing ? ActiveTheme::getColour(ActiveTheme::STATUS_SUCCESS)
                                           : chordTrackColour,
                                current || selected, previewing);
        } else {
            if (previewing) {
                g.setColour(ActiveTheme::getColour(ActiveTheme::STATUS_SUCCESS).withAlpha(0.4f));
            } else {
                g.setColour(ActiveTheme::getColour(current || selected
                                                       ? ActiveTheme::MIDI_CHORD_BLOCK_CURRENT
                                                       : ActiveTheme::MIDI_CHORD_BLOCK));
            }
            g.fillRoundedRectangle(blockBounds.toFloat(), 3.0f);
            g.setColour(
                ActiveTheme::getColour(ActiveTheme::MIDI_NOTE).withAlpha(current ? 1.0f : 0.7f));
            g.fillRect(blockBounds.withWidth(2));
            const auto fillColour = accent;

            // The accent spine belongs to the chord-track chord (left). The MIDI
            // track's own chord is bare (no spine).
            const bool hasChordTrackChord = isChordTrackLane || comparing;
            if (hasChordTrackChord && blockBounds.getWidth() > 8) {
                juce::Rectangle<float> spine(static_cast<float>(blockBounds.getX() + 3),
                                             static_cast<float>(blockBounds.getY() + 3), 3.0f,
                                             static_cast<float>(blockBounds.getHeight() - 6));
                const auto spineColour = previewing ? fillColour : chordTrackColour;
                g.setColour(spineColour.withAlpha(previewing || selected ? 1.0f : 0.85f));
                g.fillRoundedRectangle(spine, 1.5f);
            }

            // Chord name(s) in the active notation (C / solfège / both).
            if (blockBounds.getWidth() > 14) {
                const auto& notation = magda::music::NotationSettings::getInstance();
                g.setFont(FontManager::getInstance().getUIFontMedium(13.0f));
                if (isChordTrackLane) {
                    // Chord track's own chord: left, with spine.
                    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
                    g.drawText(notation.format(annotation.chordName),
                               blockBounds.withTrimmedLeft(12).withTrimmedRight(4),
                               juce::Justification::centredLeft, true);
                } else {
                    // MIDI track chord: always right, no decoration.
                    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY));
                    g.drawText(notation.format(annotation.chordName),
                               blockBounds.withTrimmedLeft(8).withTrimmedRight(8),
                               juce::Justification::centredRight, true);
                    // Intended chord-track chord (overlay only): left, with spine.
                    if (comparing) {
                        g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                        g.drawText(notation.format(intendedName),
                                   blockBounds.withTrimmedLeft(12).withTrimmedRight(4),
                                   juce::Justification::centredLeft, true);
                    }
                }
                g.setFont(FontManager::getInstance().getUIFont(11.0f));
            }
        }

        // Selection ring + edge resize handles
        if (selected) {
            g.setColour(accent.withAlpha(0.9f));
            g.drawRoundedRectangle(blockBounds.toFloat().reduced(0.5f), 3.0f, 1.5f);

            constexpr int handleW = 3;
            auto lh = blockBounds.withWidth(handleW).reduced(0, 3);
            auto rh = lh.withX(blockBounds.getRight() - handleW);
            g.fillRoundedRectangle(lh.toFloat(), 1.5f);
            g.fillRoundedRectangle(rh.toFloat(), 1.5f);
        }
    }

    // Overlay: draw the chord-track progression as reference blocks (left +
    // spine, chord-track colour) so the chord track is visible even where this
    // track has no chord of its own. Master chords already shown alongside an
    // own chord (via intendedAt) are skipped to avoid drawing them twice.
    if (overlay) {
        const auto& notation = magda::music::NotationSettings::getInstance();
        for (const auto& mc : master) {
            bool covered = false;
            for (const auto& ann : clip->chordAnnotations) {
                const double annAbs = ann.beatPosition + clipStartBeats;
                if (mc.startBeat >= annAbs - 0.01 &&
                    mc.startBeat < annAbs + ann.lengthBeats - 0.01) {
                    covered = true;
                    break;
                }
            }
            if (covered)
                continue;

            int startX =
                static_cast<int>(mc.startBeat * horizontalZoom_) + GRID_LEFT_PADDING - scrollX;
            int endX = static_cast<int>((mc.startBeat + mc.lengthBeats) * horizontalZoom_) +
                       GRID_LEFT_PADDING - scrollX;
            if (endX < 0 || startX > area.getWidth())
                continue;

            int drawStartX = juce::jmax(0, startX) + area.getX();
            int drawEndX = juce::jmin(area.getWidth(), endX) + area.getX();
            auto blockBounds = juce::Rectangle<int>(
                drawStartX + 1, area.getY() + 2, drawEndX - drawStartX - 2, area.getHeight() - 4);
            if (blockBounds.getWidth() <= 0)
                continue;

            // Faint reference card + chord-track spine.
            g.setColour(chordTrackColour.withAlpha(0.10f));
            g.fillRoundedRectangle(blockBounds.toFloat(), 4.0f);
            if (blockBounds.getWidth() > 8) {
                juce::Rectangle<float> spine(static_cast<float>(blockBounds.getX() + 3),
                                             static_cast<float>(blockBounds.getY() + 3), 3.0f,
                                             static_cast<float>(blockBounds.getHeight() - 6));
                g.setColour(chordTrackColour.withAlpha(0.85f));
                g.fillRoundedRectangle(spine, 1.5f);
            }
            if (blockBounds.getWidth() > 14) {
                g.setFont(FontManager::getInstance().getUIFontMedium(13.0f));
                g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
                g.drawText(notation.format(mc.name),
                           blockBounds.withTrimmedLeft(12).withTrimmedRight(4),
                           juce::Justification::centredLeft, true);
                g.setFont(FontManager::getInstance().getUIFont(11.0f));
            }
        }
    }
}

void PianoRollContent::syncChordAnnotations(magda::ClipId clipId) {
    if (isSyncingChords_)
        return;
    isSyncingChords_ = true;

    auto* clip = magda::ClipManager::getInstance().getClip(clipId);
    if (!clip || clip->chordAnnotations.empty()) {
        isSyncingChords_ = false;
        return;
    }

    auto& engine = magda::music::ChordEngine::getInstance();

    for (auto it = clip->chordAnnotations.begin(); it != clip->chordAnnotations.end();) {
        if (it->chordGroup == 0) {
            ++it;
            continue;  // Skip unlinked annotations
        }

        const auto isInThisGroup = [group = it->chordGroup](const magda::MidiNote& note) {
            return note.chordGroup == group;
        };
        const auto asChordNote = [](const magda::MidiNote& note) {
            return magda::music::ChordNote(note.noteNumber, note.velocity);
        };
        auto groupNotes = clip->midiNotes | std::views::filter(isInThisGroup);

        if (std::ranges::empty(groupNotes)) {
            // All notes in group deleted — remove annotation
            it = clip->chordAnnotations.erase(it);
            continue;
        }

        std::vector<magda::music::ChordNote> chordNotes;
        std::ranges::copy(groupNotes | std::views::transform(asChordNote),
                          std::back_inserter(chordNotes));

        const double minBeat =
            std::ranges::min(groupNotes | std::views::transform(&magda::MidiNote::startBeat));
        it->beatPosition = minBeat;
        it->lengthBeats =
            std::ranges::max(groupNotes | std::views::transform(noteEndBeat)) - minBeat;

        // Re-detect chord name if pitches changed
        if (chordNotes.size() >= 2) {
            auto chord = engine.detect(chordNotes);
            if (chord.name != "none" && !chord.name.isEmpty())
                it->chordName = chord.getDisplayName();
        }
        ++it;
    }

    isSyncingChords_ = false;
}

void PianoRollContent::auditionNoteOnce(magda::ClipId clipId, int noteNumber, int velocity,
                                        double lengthBeats, int rackChannel) {
    if (!isNotePreviewEnabled() || clipId == magda::INVALID_CLIP_ID)
        return;
    const auto* clip = magda::ClipManager::getInstance().getClip(clipId);
    if (!clip || clip->trackId == magda::INVALID_TRACK_ID)
        return;

    const auto trackId = clip->trackId;
    magda::TrackManager::getInstance().previewNote(trackId, noteNumber, velocity, true,
                                                   rackChannel);

    double bpm = 120.0;
    if (auto* controller = magda::TimelineController::getCurrent())
        bpm = controller->getState().tempo.bpm;
    const int durationMs = juce::jlimit(
        200, 1500, static_cast<int>(std::round(lengthBeats * 60000.0 / juce::jmax(1.0, bpm))));

    // Capture only PODs + the engine singleton so the note-off is safe (and never
    // sticks) even if this panel is destroyed before the timer fires.
    juce::Timer::callAfterDelay(durationMs, [trackId, noteNumber, rackChannel]() {
        magda::TrackManager::getInstance().previewNote(trackId, noteNumber, 0, false, rackChannel);
    });
}

void PianoRollContent::detectChordsFromNotes() {
    if (editingClipId_ == magda::INVALID_CLIP_ID)
        return;

    auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    if (!clip || clip->midiNotes.empty())
        return;

    // Detection lives in the shared converter so this and "extract to chord track" agree.
    const auto detected = magda::extractChordsFromNotes(clip->midiNotes);
    if (detected.empty())
        return;

    // Clear existing + add new, all as one undo step
    magda::CompoundOperationScope scope("Detect Chords");

    auto clearCmd = std::make_unique<magda::ClearChordAnnotationsCommand>(editingClipId_);
    magda::UndoManager::getInstance().executeCommand(std::move(clearCmd));

    // Assign chordGroup IDs to annotations and their notes
    std::vector<std::pair<size_t, int>> noteGroupAssignments;

    for (const auto& ex : detected) {
        int groupId = clip->nextChordGroupId++;

        magda::ClipInfo::ChordAnnotation annotation;
        annotation.beatPosition = ex.startBeat;
        annotation.lengthBeats = ex.lengthBeats;
        annotation.chordName = ex.name;
        annotation.chordGroup = groupId;

        auto cmd = std::make_unique<magda::AddChordAnnotationCommand>(editingClipId_, annotation);
        magda::UndoManager::getInstance().executeCommand(std::move(cmd));

        // Collect note-to-group assignments
        for (size_t noteIdx : ex.noteIndices)
            noteGroupAssignments.emplace_back(noteIdx, groupId);
    }

    // Tag notes with their chord group IDs (undoable)
    if (!noteGroupAssignments.empty()) {
        auto groupCmd = std::make_unique<magda::SetNoteChordGroupsCommand>(
            editingClipId_, std::move(noteGroupAssignments));
        magda::UndoManager::getInstance().executeCommand(std::move(groupCmd));
    }

    repaint();
}

void PianoRollContent::drawVelocityHeader(juce::Graphics& g, juce::Rectangle<int> area) {
    // Draw header background
    g.setColour(ActiveTheme::getColour(ActiveTheme::BACKGROUND_ALT));
    g.fillRect(area);

    // Draw top border
    g.setColour(ActiveTheme::getColour(ActiveTheme::BORDER));
    g.drawHorizontalLine(area.getY(), static_cast<float>(area.getX()),
                         static_cast<float>(area.getRight()));

    // Draw lane label in keyboard area (legacy path only, without MidiDrawer)
    auto labelArea = area.removeFromLeft(KEYBOARD_WIDTH);
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_SECONDARY));
    g.setFont(magda::FontManager::getInstance().getUIFont(11.0f));
    g.drawText("Velocity", labelArea.reduced(4, 0), juce::Justification::centredLeft, true);
}

void PianoRollContent::updateVelocityLane() {
    refreshChannelList();

    // Update the MIDI drawer if available
    if (midiDrawer_) {
        MidiEditorContent::updateMidiDrawer();

        // Pass multi-clip IDs for multi-clip velocity display
        if (gridComponent_) {
            midiDrawer_->setClipIds(gridComponent_->getSelectedClipIds());
        }

        // Override clip start beats for multi-clip mode
        const auto& selectedClipIds =
            gridComponent_ ? gridComponent_->getSelectedClipIds() : std::vector<magda::ClipId>{};
        if (selectedClipIds.size() > 1) {
            if (const auto span = selectionSpanBeats(selectedClipIds))
                midiDrawer_->setClipStartBeats(span->startBeat);
        }

        // Sync loop region and clip length
        if (gridComponent_) {
            midiDrawer_->setClipLengthBeats(gridComponent_->getClipLengthBeats());
            midiDrawer_->setLoopRegion(gridComponent_->getLoopOffsetBeats(),
                                       gridComponent_->getLoopLengthBeats(),
                                       gridComponent_->isLoopEnabled());
        }

        midiDrawer_->refreshAll();
        return;
    }

    // Fallback: legacy velocity-only path
    if (!velocityLane_)
        return;

    MidiEditorContent::updateVelocityLane();

    if (gridComponent_) {
        velocityLane_->setClipIds(gridComponent_->getSelectedClipIds());
    }

    const auto& selectedClipIds =
        gridComponent_ ? gridComponent_->getSelectedClipIds() : std::vector<magda::ClipId>{};
    if (selectedClipIds.size() > 1) {
        if (const auto span = selectionSpanBeats(selectedClipIds))
            velocityLane_->setClipStartBeats(span->startBeat);
    }

    if (gridComponent_) {
        velocityLane_->setClipLengthBeats(gridComponent_->getClipLengthBeats());
        velocityLane_->setLoopRegion(gridComponent_->getLoopOffsetBeats(),
                                     gridComponent_->getLoopLengthBeats(),
                                     gridComponent_->isLoopEnabled());
    }

    velocityLane_->refreshNotes();
}

void PianoRollContent::onVelocityEdited() {
    // Refresh velocity lane (via base or drawer)
    MidiEditorContent::onVelocityEdited();
    if (midiDrawer_)
        midiDrawer_->refreshAll();
    // Also refresh grid component (PianoRoll-specific)
    if (gridComponent_) {
        gridComponent_->refreshNotes();
    }
}

void PianoRollContent::centerOnNote(int noteNumber) {
    if (!viewport_)
        return;

    int noteY = gridComponent_ ? gridComponent_->noteNumberToY(noteNumber)
                               : (MAX_NOTE - noteNumber) * noteHeight_;
    int viewportHeight = viewport_->getHeight();
    int scrollY = juce::jmax(0, noteY - (viewportHeight / 2) + (noteHeight_ / 2));

    viewport_->setViewPosition(viewport_->getViewPositionX(), scrollY);
    keyboard_->setScrollOffset(scrollY);
    if (octaveLabelStrip_)
        octaveLabelStrip_->setScrollOffset(scrollY);
}

void PianoRollContent::ensureNoteVisible(int noteNumber) {
    if (!viewport_ || noteHeight_ <= 0)
        return;

    const int noteTop = gridComponent_ ? gridComponent_->noteNumberToY(noteNumber)
                                       : (MAX_NOTE - noteNumber) * noteHeight_;
    const int noteBottom = noteTop + noteHeight_;
    const int viewTop = viewport_->getViewPositionY();
    const int viewHeight = viewport_->getHeight();
    const int viewBottom = viewTop + viewHeight;

    // Already fully visible — leave the view untouched.
    if (noteTop >= viewTop && noteBottom <= viewBottom)
        return;

    int newScrollY = viewTop;
    if (noteTop < viewTop)
        newScrollY = noteTop;  // off the top — bring flush to the top edge
    else
        newScrollY = noteBottom - viewHeight;  // off the bottom — flush to bottom edge

    newScrollY = juce::jmax(0, newScrollY);
    if (newScrollY == viewTop)
        return;

    viewport_->setViewPosition(viewport_->getViewPositionX(), newScrollY);
    keyboard_->setScrollOffset(newScrollY);
    if (octaveLabelStrip_)
        octaveLabelStrip_->setScrollOffset(newScrollY);
}

void PianoRollContent::fitViewToNewContent(magda::TrackId track, magda::ClipView view,
                                           std::vector<magda::ClipId> clips) {
    if (!magda::takeNewContent(
            shownContent_,
            magda::PianoRollShownContent::of(track, view, relativeTimeMode_, std::move(clips))))
        return;
    scrollToClipStartForTimeMode();
    centerOnNotes();
}

void PianoRollContent::centerOnNotes() {
    if (!viewport_)
        return;

    const auto* clip = magda::ClipManager::getInstance().getClip(editingClipId_);
    if (!clip || clip->midiNotes.empty()) {
        // No notes — default to C4 (MIDI note 72 in C-2 convention)
        centerOnNote(72);
        return;
    }

    const auto [lowest, highest] =
        std::ranges::minmax(clip->midiNotes, {}, &magda::MidiNote::noteNumber);
    centerOnNote((lowest.noteNumber + highest.noteNumber) / 2);
}

}  // namespace magda::daw::ui
