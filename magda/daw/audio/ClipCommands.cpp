// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/ClipCommands.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <ranges>
#include <utility>

#include "../core/RangesHelpers.hpp"
#include "../engine/AudioEngine.hpp"
#include "../engine/RenderProgressWindow.hpp"
#include "../engine/host/StemRender.hpp"
#include "../project/ProjectManager.hpp"
#include "../ui/state/TimelineController.hpp"
#include "audio/insert_capture/InsertRenderCapture.hpp"
#include "audio/plugins/MagdaSamplerPlugin.hpp"
#include "core/ChainWalk.hpp"
#include "core/ClipOcclusion.hpp"
#include "core/ClipOperations.hpp"
#include "core/ClipPlacementPolicy.hpp"
#include "core/ClipSourceMap.hpp"
#include "core/Config.hpp"
#include "core/ControlTarget.hpp"
#include "core/DrumGridPads.hpp"
#include "core/MidiClipEdit.hpp"
#include "core/SourceRestore.hpp"
#include "core/TrackManager.hpp"
#include "core/WarpMarkerCommands.hpp"

namespace magda {

namespace {

/// How far apart two clip edges may sit and still count as touching.
constexpr double kAdjacentBeats = 0.001;

/// Expand a file naming pattern with token substitution.
/// Tokens: <clip-name>, <track-name>, <project-name>, <date-time>
juce::String expandPattern(juce::String pattern, const juce::String& clipName,
                           const juce::String& trackName) {
    juce::String safeClip =
        clipName.isNotEmpty() ? clipName.replaceCharacters(" /\\:", "____") : "clip";
    juce::String safeTrack =
        trackName.isNotEmpty() ? trackName.replaceCharacters(" /\\:", "____") : "track";

    juce::String projName = ProjectManager::getInstance().getProjectName();
    if (projName.isEmpty())
        projName = "untitled";
    projName = projName.replaceCharacters(" /\\:", "____");

    juce::String timestamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");

    pattern = pattern.replace("<clip-name>", safeClip);
    pattern = pattern.replace("<track-name>", safeTrack);
    pattern = pattern.replace("<project-name>", projName);
    pattern = pattern.replace("<date-time>", timestamp);

    return pattern.replaceCharacters("/\\:", "___");
}

/// Expand the render/export file naming pattern (default: <project-name>_<date-time>).
juce::String expandRenderPattern(const juce::String& clipName, const juce::String& trackName) {
    juce::String pattern(Config::getInstance().getRenderFilePattern());
    if (pattern.isEmpty())
        pattern = "<project-name>_<date-time>";
    return expandPattern(pattern, clipName, trackName);
}

/// Expand the bounce file naming pattern (default: <clip-name>_<date-time>).
juce::String expandBouncePattern(const juce::String& clipName, const juce::String& trackName) {
    juce::String pattern(Config::getInstance().getBounceFilePattern());
    if (pattern.isEmpty())
        pattern = "<clip-name>_<date-time>";
    return expandPattern(pattern, clipName, trackName);
}

double currentProjectBpm() {
    double bpm = ProjectManager::getInstance().getCurrentProjectInfo().tempo;
    return isValidBpm(bpm) ? bpm : DEFAULT_BPM;
}

double resolveTimelineBpm(double tempo) {
    if (isValidBpm(tempo))
        return tempo;
    if (auto* controller = magda::TimelineController::getCurrent()) {
        const double bpm = controller->getState().tempo.bpm;
        if (isValidBpm(bpm))
            return bpm;
    }
    return currentProjectBpm();
}

double timelineSecondsForBeat(double beat, const TempoMap* tempoMap) {
    if (tempoMap != nullptr)
        return tempoMap->beatToTime(beat);
    return beat * 60.0 / currentProjectBpm();
}

/// The tempo a render of @p beats over @p seconds ran at, averaged over any tempo change in it.
double renderedBpm(double beats, double seconds) {
    return seconds > 0.0 ? beats * 60.0 / seconds : 0.0;
}

double renderedBpm(double startBeats, double endBeats, const TempoMap* tempoMap) {
    return renderedBpm(endBeats - startBeats, timelineSecondsForBeat(endBeats, tempoMap) -
                                                  timelineSecondsForBeat(startBeats, tempoMap));
}

/**
 * @brief Whether @p trackId hosts an enabled external insert with a send and a return.
 *
 * Its hardware return only exists live, so an offline bounce needs the
 * real-time capture pass first (#1623).
 */
bool trackNeedsInsertCapture(TrackId trackId) {
    auto& trackManager = TrackManager::getInstance();
    const auto* track = trackManager.getTrack(trackId);
    if (track == nullptr)
        return false;

    const auto* routed = chain_walk::findDevice(
        track->chain.fxChainElements, ChainNodePath::trackLevel(trackId), chain_walk::Pads::Skip,
        [&trackManager](const DeviceInfo& device, const ChainNodePath& path) {
            return device.insert.sendDevice.isNotEmpty() &&
                   device.insert.returnDevice.isNotEmpty() &&
                   trackManager.isDeviceEffectivelyEnabled(path, device);
        });
    return routed != nullptr;
}

// Runs the external-insert capture pass modally over [startSec, endSec]
// (progress + Cancel), mirroring what export does: the range plays once in
// real time while hidden taps record each routed insert's return, then the
// taps flip to playback mode so the offline render (at renderSampleRate)
// substitutes the captures. Returns false when the user cancelled or the
// capture failed; on success (true with a service), call
// cleanupAfterRender() once the render is done - InsertCaptureScope below
// does it on scope exit.
bool runInsertCapturePass(AudioEngine& engine, double startSec, double endSec,
                          double renderSampleRate) {
    auto* service = engine.getInsertRenderCapture();
    if (service == nullptr)
        return true;

    // Built by the look-and-feel so it takes the app's alert style without linking UI code.
    auto alert = juce::LookAndFeel::getDefaultLookAndFeel().createAlertWindowForOptions(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::InfoIcon)
            .withTitle("Capturing External Hardware")
            .withMessage("Playing the bounce range in real time to record the external "
                         "instrument/FX returns."));
    auto& window = *alert;
    double progress = 0.0;
    window.addProgressBarComponent(progress);
    window.addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    struct ProgressTimer : juce::Timer {
        InsertRenderCapture& service;
        double& value;
        ProgressTimer(InsertRenderCapture& s, double& v) : service(s), value(v) {
            startTimerHz(10);
        }
        void timerCallback() override {
            value = service.getProgress();
        }
    } progressTimer{*service, progress};

    bool finished = false;
    bool ok = false;
    const bool started =
        service->startCapturePass(startSec, endSec, renderSampleRate, [&](bool success) {
            finished = true;
            ok = success;
            window.exitModalState(success ? 1 : 0);
        });
    if (!started) {
        // Arming failure must abort the bounce; "no insert qualifies" (no
        // error recorded) just means there is nothing to capture after all.
        return service->getLastPassError() == InsertRenderCapture::PassError::None;
    }

    window.setVisible(true);
    window.toFront(true);
    window.runModalLoop();

    // Cancel button exits the loop before the pass ends — abort it (fires the
    // onFinished callback synchronously, which sets `ok`).
    if (!finished)
        service->cancelCapturePass();
    return ok;
}

// Removes the hidden capture taps + temp files when the bounce is done, on
// every exit path.
struct InsertCaptureScope {
    InsertRenderCapture* service = nullptr;
    ~InsertCaptureScope() {
        if (service != nullptr)
            service->cleanupAfterRender();
    }
};

struct PlaybackResumeScope {
    explicit PlaybackResumeScope(AudioEngine& engine)
        : engine(engine), resumeWhenDone(engine.isPlaying()) {
        if (resumeWhenDone)
            engine.stop();
    }

    ~PlaybackResumeScope() {
        if (resumeWhenDone)
            engine.play();
    }

    AudioEngine& engine;
    bool resumeWhenDone = false;
};

}  // namespace

BounceRange resolveBounceSelectionRange(const BounceRange& timeSelection,
                                        bool hasActiveTimeSelection,
                                        const std::vector<ClipInfo>& selectedClips) {
    if (hasActiveTimeSelection && timeSelection.isValid())
        return timeSelection;

    BounceRange range;
    for (const auto& clip : selectedClips) {
        if (clip.view != ClipView::Arrangement)
            continue;

        if (!range.isValid()) {
            range = {clip.placement.startBeat, clip.placement.endBeat()};
        } else {
            range.startBeats = std::min(range.startBeats, clip.placement.startBeat);
            range.endBeats = std::max(range.endBeats, clip.placement.endBeat());
        }
    }
    return range;
}

BounceRenderRange resolveBounceRenderRange(const ClipInfo& clip, const BounceRange& requestedRange,
                                           const TempoMap* tempoMap, bool constrainToClip) {
    double startBeats = clip.placement.startBeat;
    double endBeats = clip.placement.endBeat();

    if (requestedRange.isValid()) {
        startBeats = requestedRange.startBeats;
        endBeats = requestedRange.endBeats;

        if (constrainToClip) {
            startBeats = std::max(startBeats, clip.placement.startBeat);
            endBeats = std::min(endBeats, clip.placement.endBeat());
        }
    }

    // A requested range that does not overlap the source clip must not turn an
    // in-place bounce into an invalid render. Retain the clip-range behaviour.
    if (endBeats <= startBeats) {
        startBeats = clip.placement.startBeat;
        endBeats = clip.placement.endBeat();
    }

    return {startBeats, endBeats, timelineSecondsForBeat(startBeats, tempoMap),
            timelineSecondsForBeat(endBeats, tempoMap)};
}

OfflineRenderRequest bounceRenderRequest(const BounceRenderRange& range, TrackId trackId,
                                         ClipId clipId, const juce::File& destination, int bitDepth,
                                         double sampleRate, bool trackEffects) {
    OfflineRenderRequest request;
    request.destination = destination;
    request.bitDepth = bitDepth;
    request.sampleRate = sampleRate;
    request.usePlugins = true;
    request.useMasterPlugins = false;
    request.useTrackEffects = trackEffects;
    request.range = {{range.startBeats}, {range.endBeats}};
    // A tail is kept by selecting past the clip's end.
    request.tailSeconds = 0.0;
    request.trackIds = {trackId};
    request.clipIds = {clipId};
    return request;
}

void BounceInPlaceReplacement::setOriginalClip(const ClipInfo& originalClip) {
    originalClip_ = originalClip;
    sourceFragmentIds_.clear();
    newClipId_ = INVALID_CLIP_ID;
}

bool BounceInPlaceReplacement::replace(ClipManager& clipManager, ClipId sourceClipId,
                                       const BounceRenderRange& range,
                                       const juce::String& renderedFilePath, double projectBPM) {
    if (!range.isValid() || sourceClipId == INVALID_CLIP_ID)
        return false;

    sourceFragmentIds_.clear();
    newClipId_ = INVALID_CLIP_ID;
    sourceFragmentIds_.push_back(sourceClipId);

    ClipId replacementSourceId = sourceClipId;
    constexpr double beatEpsilon = 1.0e-9;
    if (range.startBeats > originalClip_.placement.startBeat + beatEpsilon) {
        replacementSourceId =
            clipManager.splitClipAtBeat(replacementSourceId, range.startBeats, projectBPM);
        if (replacementSourceId == INVALID_CLIP_ID) {
            restoreOriginalClip(clipManager);
            return false;
        }
        sourceFragmentIds_.push_back(replacementSourceId);
    }

    if (range.endBeats < originalClip_.placement.endBeat() - beatEpsilon) {
        const auto tailId =
            clipManager.splitClipAtBeat(replacementSourceId, range.endBeats, projectBPM);
        if (tailId == INVALID_CLIP_ID) {
            restoreOriginalClip(clipManager);
            return false;
        }
        sourceFragmentIds_.push_back(tailId);
    }

    clipManager.deleteClip(replacementSourceId);
    newClipId_ = clipManager.createRenderedAudioClip(
        originalClip_.trackId, range.startBeats, range.lengthBeats(), renderedFilePath,
        renderedBpm(range.lengthBeats(), range.endSeconds - range.startSeconds),
        ClipView::Arrangement);
    if (newClipId_ == INVALID_CLIP_ID) {
        restoreOriginalClip(clipManager);
        return false;
    }

    return true;
}

void BounceInPlaceReplacement::undo(ClipManager& clipManager) {
    if (newClipId_ != INVALID_CLIP_ID) {
        clipManager.deleteClip(newClipId_);
        newClipId_ = INVALID_CLIP_ID;
    }
    restoreOriginalClip(clipManager);
}

void BounceInPlaceReplacement::restoreOriginalClip(ClipManager& clipManager) {
    for (const auto sourceId : sourceFragmentIds_) {
        if (clipManager.getClip(sourceId))
            clipManager.deleteClip(sourceId);
    }
    clipManager.restoreClip(originalClip_);
    clipManager.forceNotifyClipsChanged();
    sourceFragmentIds_.clear();
}

// ============================================================================
// SplitClipCommand
// ============================================================================

SplitClipCommand::SplitClipCommand(ClipId clipId, BeatPosition splitBeat, double tempo)
    : clipId_(clipId), splitBeat_(splitBeat.value), tempo_(tempo) {}

bool SplitClipCommand::canExecute() const {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    const double bpm = resolveTimelineBpm(tempo_);
    return clip && splitBeat_ > clip->getStartBeats(bpm) && splitBeat_ < clip->getEndBeats(bpm);
}

ClipInfo SplitClipCommand::captureState() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    return clip ? *clip : ClipInfo{};
}

void SplitClipCommand::restoreState(const ClipInfo& state) {
    auto& clipManager = ClipManager::getInstance();

    // Delete the right clip if it exists
    if (rightClipId_ != INVALID_CLIP_ID) {
        clipManager.deleteClip(rightClipId_);
        rightClipId_ = INVALID_CLIP_ID;
    }

    // Restore original clip completely
    if (auto* clip = clipManager.getClip(clipId_)) {
        *clip = state;  // Full restoration - no missing fields!
        // Deleting the right clip only drives structural synchronization. The
        // restored left clip also changed length/offset/loop state and must be
        // pushed back into the engine or it retains the split state.
        clipManager.forceNotifyClipPropertyChanged(clipId_);
        clipManager.forceNotifyClipsChanged();
    }
}

void SplitClipCommand::performAction() {
    states_.watchClip(clipId_);
    states_.captureBefore();
    rightClipId_ = ClipManager::getInstance().splitClipAtBeat(clipId_, splitBeat_, tempo_);
    states_.watchClip(rightClipId_);
    states_.captureAfter();
}

std::optional<EditForm> SplitClipCommand::editForm() const {
    return wasExecuted() ? states_.form() : EditForm{};
}

bool SplitClipCommand::validateState() const {
    auto& clipManager = ClipManager::getInstance();

    // Validate left clip exists and has correct track
    auto* leftClip = clipManager.getClip(clipId_);
    if (!leftClip) {
        return false;
    }

    // Validate clip has a valid track
    if (leftClip->trackId == INVALID_TRACK_ID) {
        DBG("ERROR: Clip " << clipId_ << " has invalid track!");
        return false;
    }

    // If executed, validate right clip exists
    if (executed_ && rightClipId_ != INVALID_CLIP_ID) {
        auto* rightClip = clipManager.getClip(rightClipId_);
        if (!rightClip) {
            return false;
        }

        // Validate right clip has valid track
        if (rightClip->trackId == INVALID_TRACK_ID) {
            DBG("ERROR: Right clip " << rightClipId_ << " has invalid track!");
            return false;
        }

        // Validate clips are adjacent and continuous
        if (std::abs(leftClip->placement.endBeat() - rightClip->placement.startBeat) >
            kAdjacentBeats) {
            return false;
        }
    }

    return true;
}

namespace {

/// The arrangement clips of @p track, for an edit whose trims stay on that lane.
std::vector<ClipInfo> laneOf(const ClipManager& clipManager, TrackId track) {
    auto lane = clipManager.getArrangementClips();
    std::erase_if(lane, [track](const ClipInfo& clip) { return clip.trackId != track; });
    return lane;
}

/// Put @p track's arrangement lane back as @p lane held it: trims, splits and deletes undone.
void restoreLane(ClipManager& clipManager, TrackId track, const std::vector<ClipInfo>& lane) {
    const ClipManager::BatchScope batch;
    for (const auto& clip : laneOf(clipManager, track))
        clipManager.deleteClip(clip.id);
    for (const auto& clip : lane)
        clipManager.restoreClip(clip);
}

}  // namespace

// ============================================================================
// MoveClipCommand
// ============================================================================

MoveClipCommand::MoveClipCommand(ClipId clipId, BeatPosition newStartBeat, double tempo,
                                 TrackId targetTrackId, std::unordered_set<ClipId> together)
    : clipId_(clipId),
      newStartBeat_(newStartBeat.value),
      tempo_(tempo),
      targetTrackId_(targetTrackId),
      together_(std::move(together)) {}

void MoveClipCommand::execute() {
    auto& clipManager = ClipManager::getInstance();

    // Snapshot all arrangement clips before the move
    if (!executed_) {
        arrangementSnapshot_ = clipManager.getArrangementClips();
    }

    // The track, since resolving overlaps trims or deletes its other clips.
    states_.watchClip(clipId_);
    const auto* clip = clipManager.getClip(clipId_);
    const bool changesTrack =
        clip != nullptr && targetTrackId_ != INVALID_TRACK_ID && clip->trackId != targetTrackId_;
    if (clip != nullptr)
        states_.watchTrack(clip->trackId);
    if (changesTrack)
        states_.watchTrack(targetTrackId_);
    states_.captureBefore();
    const auto trimsBefore = clipManager.overlapEdits();
    {
        const ClipManager::PlacingTogether moving(together_);
        std::optional<ClipManager::KeepingOverlaps> keeping;
        if (keepsOverlap_)
            keeping.emplace();
        if (changesTrack)
            clipManager.placeArrangementClip(clipId_, targetTrackId_, newStartBeat_, tempo_);
        else
            clipManager.moveClipBeats(clipId_, newStartBeat_, tempo_);
    }
    trimmed_ = clipManager.overlapEdits() != trimsBefore;
    states_.captureAfter();
    executed_ = true;
}

void MoveClipCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    // Delete all current arrangement clips
    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }

    // Restore from snapshot
    for (const auto& clip : arrangementSnapshot_) {
        clipManager.restoreClip(clip);
    }

    clipManager.forceNotifyClipsChanged();
}

bool MoveClipCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* otherMove = dynamic_cast<const MoveClipCommand*>(other);
    return otherMove != nullptr && !trimmed_ && otherMove->clipId_ == clipId_ &&
           otherMove->targetTrackId_ == targetTrackId_ && otherMove->together_ == together_ &&
           otherMove->keepsOverlap_ == keepsOverlap_;
}

void MoveClipCommand::mergeWith(const UndoableCommand* other) {
    const auto* otherMove = dynamic_cast<const MoveClipCommand*>(other);
    if (otherMove) {
        // Keep our original snapshot, just update the target position
        newStartBeat_ = otherMove->newStartBeat_;
        trimmed_ = otherMove->trimmed_;
        states_.adoptAfter(otherMove->states_);
    }
}

std::optional<EditForm> MoveClipCommand::editForm() const {
    return executed_ ? states_.form() : EditForm{};
}

// ============================================================================
// TrimUnderClipsCommand
// ============================================================================

TrimUnderClipsCommand::TrimUnderClipsCommand(std::vector<const DuplicateClipCommand*> copies)
    : copies_(std::move(copies)) {}

void TrimUnderClipsCommand::execute() {
    auto& clipManager = ClipManager::getInstance();
    std::vector<ClipId> placed;
    for (const auto* copy : copies_)
        if (copy->getDuplicatedClipId() != INVALID_CLIP_ID)
            placed.push_back(copy->getDuplicatedClipId());

    lanes_.clear();
    for (const auto id : placed) {
        const auto* clip = clipManager.getClip(id);
        if (clip == nullptr || clip->view != ClipView::Arrangement ||
            std::ranges::any_of(lanes_,
                                [clip](const auto& lane) { return lane.first == clip->trackId; }))
            continue;
        lanes_.emplace_back(clip->trackId, laneOf(clipManager, clip->trackId));
        states_.watchTrack(clip->trackId);
    }

    states_.captureBefore();
    {
        const ClipManager::PlacingTogether placing({placed.begin(), placed.end()});
        std::optional<ClipManager::KeepingOverlaps> keeping;
        if (keepsOverlap_)
            keeping.emplace();
        for (const auto id : placed)
            clipManager.resolveOverlaps(id);
    }
    states_.captureAfter();
    clipManager.forceNotifyClipsChanged();
    executed_ = true;
}

void TrimUnderClipsCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    for (const auto& [track, lane] : lanes_)
        restoreLane(clipManager, track, lane);
    clipManager.forceNotifyClipsChanged();
}

std::optional<EditForm> TrimUnderClipsCommand::editForm() const {
    return executed_ ? states_.form() : EditForm{};
}

// ============================================================================
// MoveSessionClipCommand
// ============================================================================

MoveSessionClipCommand::MoveSessionClipCommand(ClipId clipId, TrackId targetTrackId,
                                               int targetSceneIndex)
    : clipId_(clipId), targetTrackId_(targetTrackId), targetSceneIndex_(targetSceneIndex) {}

bool MoveSessionClipCommand::canExecute() const {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip == nullptr || targetTrackId_ == INVALID_TRACK_ID || targetSceneIndex_ < 0)
        return false;

    const auto* track = TrackManager::getInstance().getTrack(targetTrackId_);
    return track != nullptr && trackAcceptsClip(*track, *clip);
}

void MoveSessionClipCommand::execute() {
    if (!canExecute())
        return;

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip)
        return;

    if (!executed_) {
        originalTrackId_ = clip->trackId;
        originalSceneIndex_ = clip->sceneIndex;
    }

    states_.watchClip(clipId_);
    states_.watchTrack(targetTrackId_);
    states_.captureBefore();
    if (clip->trackId != targetTrackId_)
        clipManager.moveClipToTrack(clipId_, targetTrackId_);

    clipManager.setClipSceneIndex(clipId_, targetSceneIndex_);
    states_.captureAfter();
    executed_ = true;
}

std::optional<EditForm> MoveSessionClipCommand::editForm() const {
    return executed_ ? states_.form() : EditForm{};
}

void MoveSessionClipCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    if (originalTrackId_ != targetTrackId_)
        clipManager.moveClipToTrack(clipId_, originalTrackId_);

    clipManager.setClipSceneIndex(clipId_, originalSceneIndex_);
}

// ============================================================================
// MoveClipToTrackCommand
// ============================================================================

MoveClipToTrackCommand::MoveClipToTrackCommand(ClipId clipId, TrackId newTrackId,
                                               std::unordered_set<ClipId> together)
    : clipId_(clipId), newTrackId_(newTrackId), together_(std::move(together)) {}

bool MoveClipToTrackCommand::canExecute() const {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip == nullptr || newTrackId_ == INVALID_TRACK_ID)
        return false;

    // Where a clip may go is decided here rather than only at the gestures that
    // move one. A drag and a nudge can each decline to offer a bad target, and
    // both did so separately, which is how they came to disagree; the command
    // is the one place the API, the scripting layer and the next caller all go
    // through.
    const auto* track = TrackManager::getInstance().getTrack(newTrackId_);
    return track != nullptr && trackAcceptsClip(*track, *clip);
}

void MoveClipToTrackCommand::execute() {
    if (!canExecute())
        return;

    auto& clipManager = ClipManager::getInstance();

    if (!executed_) {
        arrangementSnapshot_ = clipManager.getArrangementClips();
    }

    states_.watchClip(clipId_);
    if (const auto* clip = clipManager.getClip(clipId_))
        states_.watchTrack(clip->trackId);
    states_.watchTrack(newTrackId_);
    states_.captureBefore();
    {
        const ClipManager::PlacingTogether moving(together_);
        clipManager.moveClipToTrack(clipId_, newTrackId_);
    }
    states_.captureAfter();
    executed_ = true;
}

std::optional<EditForm> MoveClipToTrackCommand::editForm() const {
    return executed_ ? states_.form() : EditForm{};
}

void MoveClipToTrackCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }

    for (const auto& clip : arrangementSnapshot_) {
        clipManager.restoreClip(clip);
    }

    clipManager.forceNotifyClipsChanged();
}

// ============================================================================
// ResizeClipCommand
// ============================================================================

ResizeClipCommand::ResizeClipCommand(ClipId clipId, BeatDuration newLength, bool fromStart,
                                     double tempo)
    : clipId_(clipId), newLengthBeats_(newLength.value), fromStart_(fromStart), tempo_(tempo) {}

ClipInfo ResizeClipCommand::captureState() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    return clip ? *clip : ClipInfo{};
}

void ResizeClipCommand::restoreState(const ClipInfo& state) {
    auto& clipManager = ClipManager::getInstance();
    if (state.view == ClipView::Arrangement && !laneBefore_.empty()) {
        restoreLane(clipManager, state.trackId, laneBefore_);
        clipManager.forceNotifyClipsChanged();
    } else if (auto* clip = clipManager.getClip(clipId_)) {
        *clip = state;
        clipManager.forceNotifyClipsChanged();
    }
}

void ResizeClipCommand::performAction() {
    auto& clipManager = ClipManager::getInstance();
    states_.watchClip(clipId_);
    if (const auto* clip = clipManager.getClip(clipId_)) {
        states_.watchTrack(clip->trackId);
        if (clip->view == ClipView::Arrangement)
            laneBefore_ = laneOf(clipManager, clip->trackId);
    }
    states_.captureBefore();
    const auto trimsBefore = clipManager.overlapEdits();
    {
        const ClipManager::PlacingTogether resizing(together_);
        std::optional<ClipManager::KeepingOverlaps> keeping;
        if (keepsOverlap_)
            keeping.emplace();
        std::optional<ClipManager::OverlapsHeld> held;
        if (!trimsUnder_)
            held.emplace();
        clipManager.resizeClipBeats(clipId_, newLengthBeats_, fromStart_, tempo_);
    }
    trimmed_ = clipManager.overlapEdits() != trimsBefore;
    states_.captureAfter();
}

std::optional<EditForm> ResizeClipCommand::editForm() const {
    return wasExecuted() ? states_.form() : EditForm{};
}

bool ResizeClipCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* otherResize = dynamic_cast<const ResizeClipCommand*>(other);
    return otherResize != nullptr && !trimmed_ && otherResize->clipId_ == clipId_ &&
           otherResize->fromStart_ == fromStart_ && otherResize->trimsUnder_ == trimsUnder_ &&
           otherResize->together_ == together_ && otherResize->keepsOverlap_ == keepsOverlap_;
}

void ResizeClipCommand::mergeWith(const UndoableCommand* other) {
    const auto* otherResize = dynamic_cast<const ResizeClipCommand*>(other);
    if (otherResize) {
        // Update to their new length
        newLengthBeats_ = otherResize->newLengthBeats_;
        trimmed_ = otherResize->trimmed_;
        states_.adoptAfter(otherResize->states_);
    }
}

// ============================================================================
// DeleteClipCommand
// ============================================================================

DeleteClipCommand::DeleteClipCommand(ClipId clipId) : clipId_(clipId) {}

ClipInfo DeleteClipCommand::captureState() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    return clip ? *clip : ClipInfo{};
}

void DeleteClipCommand::restoreState(const ClipInfo& state) {
    ClipManager::getInstance().restoreClip(state);
}

void DeleteClipCommand::performAction() {
    states_.watchClip(clipId_);
    states_.captureBefore();
    ClipManager::getInstance().deleteClip(clipId_);
    states_.captureAfter();
}

std::optional<EditForm> DeleteClipCommand::editForm() const {
    return wasExecuted() ? states_.form() : EditForm{};
}

bool DeleteClipCommand::validateState() const {
    // Deletion is always valid - the clip state is stored in the snapshot
    // No need to validate since restoreState() handles both cases (clip exists/doesn't exist)
    return true;
}

// ============================================================================
// CreateClipCommand
// ============================================================================

CreateClipCommand::CreateClipCommand(ClipType type, TrackId trackId, BeatPosition startBeat,
                                     BeatDuration lengthBeats, juce::String audioFilePath,
                                     ClipView view, ClipOverlapPolicy overlapPolicy, int sceneIndex)
    : type_(type),
      trackId_(trackId),
      startBeat_(startBeat.value),
      lengthBeats_(lengthBeats.value),
      audioFilePath_(std::move(audioFilePath)),
      view_(view),
      overlapPolicy_(overlapPolicy),
      sceneIndex_(sceneIndex) {}

bool CreateClipCommand::canExecute() const {
    if (trackId_ == INVALID_TRACK_ID || lengthBeats_ <= 0.0)
        return false;
    if (const auto* track = TrackManager::getInstance().getTrack(trackId_);
        track != nullptr && !track->acceptsUserClip(type_))
        return false;
    if (view_ != ClipView::Session)
        return true;
    return sceneIndex_ >= 0 &&
           ClipManager::getInstance().getClipInSlot(trackId_, sceneIndex_) == INVALID_CLIP_ID;
}

void CreateClipCommand::execute() {
    if (!canExecute())
        return;

    auto& clipManager = ClipManager::getInstance();

    if (!executed_) {
        arrangementSnapshot_ = clipManager.getArrangementClips();
    }

    states_.watchTrack(trackId_);
    states_.captureBefore();
    if (type_ == ClipType::Audio) {
        createdClipId_ = clipManager.createAudioClipBeats(trackId_, startBeat_, lengthBeats_,
                                                          audioFilePath_, view_, overlapPolicy_);
    } else {
        createdClipId_ = clipManager.createMidiClipBeats(trackId_, startBeat_, lengthBeats_, view_,
                                                         overlapPolicy_);
    }
    if (view_ == ClipView::Session && createdClipId_ != INVALID_CLIP_ID)
        clipManager.setClipSceneIndex(createdClipId_, sceneIndex_);

    states_.captureAfter();
    executed_ = true;
}

std::optional<EditForm> CreateClipCommand::editForm() const {
    return executed_ ? states_.form() : EditForm{};
}

void CreateClipCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    // The arrangement snapshot does not hold Session clips.
    if (view_ == ClipView::Session && createdClipId_ != INVALID_CLIP_ID)
        clipManager.deleteClip(createdClipId_);

    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }

    for (const auto& clip : arrangementSnapshot_) {
        clipManager.restoreClip(clip);
    }

    createdClipId_ = INVALID_CLIP_ID;
    clipManager.forceNotifyClipsChanged();
}

// ============================================================================
// DuplicateClipCommand
// ============================================================================

DuplicateClipCommand::DuplicateClipCommand(ClipId sourceClipId, bool asGhost)
    : sourceClipId_(sourceClipId),
      targetTrackId_(INVALID_TRACK_ID),
      tempo_(0.0),
      targetSceneIndex_(-1),
      asGhost_(asGhost) {}

DuplicateClipCommand::DuplicateClipCommand(ClipId sourceClipId, BeatPosition startBeat,
                                           TrackId targetTrackId, double tempo,
                                           int targetSceneIndex, bool asGhost)
    : sourceClipId_(sourceClipId),
      hasExplicitStartBeat_(true),
      startBeat_(startBeat.value),
      targetTrackId_(targetTrackId),
      tempo_(tempo),
      targetSceneIndex_(targetSceneIndex),
      asGhost_(asGhost) {}

std::unique_ptr<DuplicateClipCommand> DuplicateClipCommand::forSessionSlot(ClipId sourceClipId,
                                                                           TrackId targetTrackId,
                                                                           int targetSceneIndex) {
    auto command = std::make_unique<DuplicateClipCommand>(sourceClipId);
    command->targetTrackId_ = targetTrackId;
    command->targetSceneIndex_ = targetSceneIndex;
    return command;
}

bool DuplicateClipCommand::canExecute() const {
    const auto* source = ClipManager::getInstance().getClip(sourceClipId_);
    if (source == nullptr)
        return false;
    if (targetTrackId_ == INVALID_TRACK_ID)
        return true;

    const auto* track = TrackManager::getInstance().getTrack(targetTrackId_);
    return track != nullptr && trackAcceptsClip(*track, *source);
}

void DuplicateClipCommand::execute() {
    auto& clipManager = ClipManager::getInstance();
    // A redo puts back what the first run made, so later steps find the copy by its id.
    if (madeClipId_ != INVALID_CLIP_ID) {
        states_.restoreAfter();
        duplicatedClipId_ = madeClipId_;
        executed_ = true;
        clipManager.forceNotifyClipsChanged();
        return;
    }
    if (!canExecute())
        return;

    states_.watchClip(sourceClipId_);
    if (const auto* source = clipManager.getClip(sourceClipId_))
        states_.watchTrack(source->trackId);
    states_.watchTrack(targetTrackId_);
    if (const auto* source = clipManager.getClip(sourceClipId_);
        source != nullptr && source->view == ClipView::Arrangement) {
        laneTrack_ = targetTrackId_ != INVALID_TRACK_ID ? targetTrackId_ : source->trackId;
        laneBefore_ = laneOf(clipManager, laneTrack_);
    }
    states_.captureBefore();
    std::optional<ClipManager::KeepingOverlaps> keeping;
    if (keepsOverlap_)
        keeping.emplace();
    std::optional<ClipManager::OverlapsHeld> held;
    if (!trimsUnder_)
        held.emplace();
    if (asGhost_) {
        const auto* source = clipManager.getClip(sourceClipId_);
        sourceWasUnlinked_ = source != nullptr && source->linkGroupId == 0;
        if (!hasExplicitStartBeat_) {
            duplicatedClipId_ = clipManager.duplicateClipAsGhost(sourceClipId_);
        } else {
            duplicatedClipId_ = clipManager.duplicateClipAsGhostAtBeats(sourceClipId_, startBeat_,
                                                                        targetTrackId_, tempo_);
        }
    } else if (!hasExplicitStartBeat_) {
        duplicatedClipId_ = clipManager.duplicateClip(sourceClipId_);
    } else {
        duplicatedClipId_ =
            clipManager.duplicateClipAtBeats(sourceClipId_, startBeat_, targetTrackId_, tempo_);
    }
    if (duplicatedClipId_ != INVALID_CLIP_ID) {
        if (targetTrackId_ != INVALID_TRACK_ID)
            clipManager.moveClipToTrack(duplicatedClipId_, targetTrackId_);
        const auto* duplicatedClip = clipManager.getClip(duplicatedClipId_);
        if (targetSceneIndex_ >= 0 && duplicatedClip && duplicatedClip->view == ClipView::Session)
            clipManager.setClipSceneIndex(duplicatedClipId_, targetSceneIndex_);
    }

    states_.watchClip(duplicatedClipId_);
    states_.captureAfter();
    madeClipId_ = duplicatedClipId_;
    executed_ = true;
}

std::optional<EditForm> DuplicateClipCommand::editForm() const {
    return executed_ ? states_.form() : EditForm{};
}

void DuplicateClipCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    // Restoring the lane takes the copy away too, and gives back what it trimmed.
    if (laneTrack_ != INVALID_TRACK_ID)
        restoreLane(clipManager, laneTrack_, laneBefore_);
    else if (duplicatedClipId_ != INVALID_CLIP_ID)
        clipManager.deleteClip(duplicatedClipId_);

    // If the ghost duplicate created the source's link group, revert the
    // source to unlinked — unless the group gained other members meanwhile.
    // makeClipUnique keeps the manager's link-group index in step.
    if (asGhost_ && sourceWasUnlinked_ && !clipManager.isGhostClip(sourceClipId_))
        clipManager.makeClipUnique(sourceClipId_);

    duplicatedClipId_ = INVALID_CLIP_ID;
    clipManager.forceNotifyClipsChanged();
}

// ============================================================================
// MakeClipUniqueCommand
// ============================================================================

MakeClipUniqueCommand::MakeClipUniqueCommand(ClipId clipId) : clipId_(clipId) {}

bool MakeClipUniqueCommand::canExecute() const {
    return ClipManager::getInstance().isGhostClip(clipId_);
}

void MakeClipUniqueCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchClip(clipId_);
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> MakeClipUniqueCommand::editForm() const {
    return states_.form();
}

void MakeClipUniqueCommand::run() {
    if (!canExecute())
        return;
    auto& clipManager = ClipManager::getInstance();
    prevLinkGroupId_ = clipManager.getClip(clipId_)->linkGroupId;
    clipManager.makeClipUnique(clipId_);
    executed_ = true;
}

void MakeClipUniqueCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    if (auto* clip = clipManager.getClip(clipId_)) {
        clip->linkGroupId = prevLinkGroupId_;
        // The funnel re-propagates this clip's content to the rejoined group
        // and repaints former lone members.
        clipManager.forceNotifyClipPropertyChanged(clipId_);
    }
}

std::vector<std::unique_ptr<DuplicateClipCommand>> createArrangementBlockDuplicateCommands(
    const std::unordered_set<ClipId>& clipIds, double tempo, bool asGhost) {
    auto& clipManager = ClipManager::getInstance();

    std::vector<ClipId> arrangementClipIds;
    arrangementClipIds.reserve(clipIds.size());
    for (ClipId clipId : clipIds) {
        const auto* clip = clipManager.getClip(clipId);
        if (clip && clip->view == ClipView::Arrangement)
            arrangementClipIds.push_back(clipId);
    }

    if (arrangementClipIds.empty())
        return {};

    std::sort(arrangementClipIds.begin(), arrangementClipIds.end(),
              [&clipManager](ClipId a, ClipId b) {
                  const auto* clipA = clipManager.getClip(a);
                  const auto* clipB = clipManager.getClip(b);
                  if (!clipA || !clipB)
                      return a < b;
                  const double startA = clipA->placement.startBeat;
                  const double startB = clipB->placement.startBeat;
                  if (startA != startB)
                      return startA < startB;
                  if (clipA->trackId != clipB->trackId)
                      return clipA->trackId < clipB->trackId;
                  return a < b;
              });

    std::vector<std::unique_ptr<DuplicateClipCommand>> commands;
    commands.reserve(arrangementClipIds.size());

    if (arrangementClipIds.size() == 1) {
        commands.push_back(
            std::make_unique<DuplicateClipCommand>(arrangementClipIds.front(), asGhost));
        return commands;
    }

    double selectionStart = std::numeric_limits<double>::max();
    double selectionEnd = 0.0;
    for (ClipId clipId : arrangementClipIds) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip)
            continue;
        selectionStart = std::min(selectionStart, clip->placement.startBeat);
        selectionEnd = std::max(selectionEnd, clip->placement.endBeat());
    }

    const double blockLengthBeats = selectionEnd - selectionStart;
    if (blockLengthBeats <= 0.0)
        return commands;

    for (ClipId clipId : arrangementClipIds) {
        const auto* clip = clipManager.getClip(clipId);
        if (!clip)
            continue;
        const double newStartBeat = clip->placement.startBeat + blockLengthBeats;
        commands.push_back(std::make_unique<DuplicateClipCommand>(
            clipId, BeatPosition{newStartBeat}, INVALID_TRACK_ID, tempo, -1, asGhost));
    }

    return commands;
}

// ============================================================================
// PasteClipCommand Implementation
// ============================================================================

PasteClipCommand::PasteClipCommand(BeatPosition pasteBeat, TrackId targetTrackId,
                                   ClipView targetView, int targetSceneIndex, double tempo)
    : pasteBeat_(pasteBeat.value),
      targetTrackId_(targetTrackId),
      targetView_(targetView),
      targetSceneIndex_(targetSceneIndex),
      tempo_(tempo) {}

bool PasteClipCommand::canExecute() const {
    return ClipManager::getInstance().hasClipsInClipboard();
}

void PasteClipCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchAll();
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> PasteClipCommand::editForm() const {
    return states_.form();
}

void PasteClipCommand::run() {
    if (!canExecute())
        return;

    auto& clipManager = ClipManager::getInstance();

    if (!executed_) {
        arrangementSnapshot_ = clipManager.getArrangementClips();
        sessionSnapshot_ = clipManager.getSessionClips();
    }

    pastedClipIds_ = clipManager.pasteFromClipboardBeats(pasteBeat_, targetTrackId_, targetView_,
                                                         targetSceneIndex_);
    executed_ = true;
}

void PasteClipCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    // Restore arrangement clips
    auto currentArrangement = clipManager.getArrangementClips();
    for (const auto& clip : currentArrangement) {
        clipManager.deleteClip(clip.id);
    }
    for (const auto& clip : arrangementSnapshot_) {
        clipManager.restoreClip(clip);
    }

    // Restore session clips
    auto currentSession = clipManager.getSessionClips();
    for (const auto& clip : currentSession) {
        clipManager.deleteClip(clip.id);
    }
    for (const auto& clip : sessionSnapshot_) {
        clipManager.restoreClip(clip);
    }

    pastedClipIds_.clear();
    clipManager.forceNotifyClipsChanged();
}

// ============================================================================
// JoinClipsCommand
// ============================================================================

JoinClipsCommand::JoinClipsCommand(ClipId leftClipId, ClipId rightClipId, double tempo)
    : leftClipId_(leftClipId), rightClipId_(rightClipId), tempo_(tempo) {}

bool JoinClipsCommand::canExecute() const {
    auto& clipManager = ClipManager::getInstance();
    auto* left = clipManager.getClip(leftClipId_);
    auto* right = clipManager.getClip(rightClipId_);

    if (!left || !right)
        return false;

    // Must be same track, same type
    if (left->trackId != right->trackId)
        return false;
    if (left->getType() != right->getType())
        return false;

    // Must be adjacent (left ends where right starts)
    return std::abs(left->placement.endBeat() - right->placement.startBeat) <= kAdjacentBeats;
}

bool JoinClipsCommand::keepsAudio(const ClipInfo& left, const ClipInfo& right, double bpm) {
    if (!left.isAudio() || !right.isAudio())
        return left.isMidi() && right.isMidi();
    const auto* a = left.primaryEvent();
    const auto* b = right.primaryEvent();
    if (a == nullptr || b == nullptr || a->sourceId != b->sourceId)
        return false;
    const bool samePlayback = a->autoTempo == b->autoTempo && a->interpBpm == b->interpBpm &&
                              a->speedRatio == b->speedRatio &&
                              a->timeStretchMode == b->timeStretchMode && !a->warpEnabled &&
                              !b->warpEnabled && a->pitchChange == b->pitchChange &&
                              a->transpose == b->transpose && !a->reversed && !b->reversed &&
                              a->gainDB == b->gainDB && a->gainEnvelope == b->gainEnvelope;
    const bool sameLevel =
        left.volumeDB == right.volumeDB && left.gainDB == right.gainDB && left.pan == right.pan;
    if (!samePlayback || !sameLevel || left.loopEnabled || right.loopEnabled ||
        a->fadeOutSeconds > 0.0 || b->fadeInSeconds > 0.0)
        return false;

    const auto rate = a->sourceSampleRate();
    const auto leftMap = ClipSourceMap::of(left, bpm, rate);
    const auto rightMap = ClipSourceMap::of(right, bpm, rate);
    if (!leftMap || !rightMap)
        return false;
    return std::abs(leftMap->sourceSecondsAt(left.placement.lengthBeats) -
                    rightMap->sourceSecondsAt(0.0)) <= 1.0 / rate;
}

ReplaceWithRenderedClipCommand::ReplaceWithRenderedClipCommand(std::vector<ClipId> clipIds,
                                                               juce::File rendered)
    : clipIds_(std::move(clipIds)), rendered_(std::move(rendered)) {}

void ReplaceWithRenderedClipCommand::join() {
    auto& clipManager = ClipManager::getInstance();
    originals_.clear();
    for (const auto id : clipIds_)
        if (const auto* clip = clipManager.getClip(id))
            originals_.push_back(*clip);
    if (originals_.empty() || !rendered_.existsAsFile())
        return;
    std::ranges::sort(originals_, {},
                      [](const ClipInfo& clip) { return clip.placement.startBeat; });

    const auto& first = originals_.front();
    double endBeat = first.placement.endBeat();
    for (const auto& clip : originals_)
        endBeat = std::max(endBeat, clip.placement.endBeat());
    for (const auto& clip : originals_)
        clipManager.deleteClip(clip.id);
    const auto* tempoMap =
        TimelineController::getCurrent() ? TimelineController::getCurrent()->tempoMap() : nullptr;
    joinedId_ = clipManager.createRenderedAudioClip(
        first.trackId, first.placement.startBeat, endBeat - first.placement.startBeat,
        rendered_.getFullPathName(), renderedBpm(first.placement.startBeat, endBeat, tempoMap));
    if (auto* joined = clipManager.getClip(joinedId_)) {
        joined->name = first.name;
        joined->colour = first.colour;
    }
    clipManager.forceNotifyClipsChanged();
}

void ReplaceWithRenderedClipCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchAll();
    states_.captureBefore();
    join();
    states_.captureAfter();
}

void ReplaceWithRenderedClipCommand::undo() {
    // The rendered file stays: a redo or a copy that applied the step plays it.
    states_.restoreBefore();
}

std::optional<EditForm> ReplaceWithRenderedClipCommand::editForm() const {
    return states_.formWithSources();
}

namespace {

/// The earliest of @p clipIds and the latest beat any of them reaches; null when one is gone.
std::pair<const ClipInfo*, double> joinSpan(const std::vector<ClipId>& clipIds) {
    const ClipInfo* first = nullptr;
    double endBeat = 0.0;
    for (const auto id : clipIds) {
        const auto* clip = ClipManager::getInstance().getClip(id);
        if (clip == nullptr)
            return {nullptr, 0.0};
        if (first == nullptr || clip->placement.startBeat < first->placement.startBeat)
            first = clip;
        endBeat = std::max(endBeat, clip->placement.endBeat());
    }
    return {first, endBeat};
}

}  // namespace

bool ReplaceWithRenderedClipCommand::spanHoldsOnly(const std::vector<ClipId>& clipIds) {
    const auto [first, endBeat] = joinSpan(clipIds);
    if (first == nullptr)
        return false;
    auto& clipManager = ClipManager::getInstance();
    for (const auto id : clipManager.getClipsOnTrack(first->trackId, ClipView::Arrangement)) {
        if (std::ranges::find(clipIds, id) != clipIds.end())
            continue;
        const auto* other = clipManager.getClip(id);
        if (other != nullptr && other->placement.startBeat < endBeat &&
            other->placement.endBeat() > first->placement.startBeat)
            return false;
    }
    return true;
}

bool ReplaceWithRenderedClipCommand::fillRender(OfflineRenderRequest& request,
                                                const std::vector<ClipId>& clipIds) {
    const auto [first, endBeat] = joinSpan(clipIds);
    if (first == nullptr || first->primaryEvent() == nullptr)
        return false;

    auto rendersDir = ProjectManager::getInstance().getRendersDirectory();
    if (rendersDir == juce::File())
        rendersDir = juce::File(first->primaryEvent()->sourceFilePath())
                         .getParentDirectory()
                         .getChildFile("renders");
    rendersDir.createDirectory();
    const auto* track = TrackManager::getInstance().getTrack(first->trackId);
    const auto trackName = track != nullptr ? track->name : juce::String("Track");
    request.destination = rendersDir.getNonexistentChildFile(
        expandRenderPattern(first->name, trackName), ".wav", false);

    const auto& project = ProjectManager::getInstance().getCurrentProjectInfo();
    request.bitDepth = project.renderBitDepth;
    request.sampleRate = project.sampleRate;
    request.usePlugins = false;
    request.useMasterPlugins = false;
    request.useTrackEffects = false;
    request.range = {{first->placement.startBeat}, {endBeat}};
    request.trackIds = {first->trackId};
    return true;
}

std::optional<juce::String> joinRefusal(const std::vector<ClipId>& clipIds) {
    auto& clipManager = ClipManager::getInstance();
    std::vector<const ClipInfo*> clips;
    for (const auto id : clipIds)
        if (const auto* clip = clipManager.getClip(id))
            clips.push_back(clip);
    if (clips.size() < 2 || clips.size() != clipIds.size())
        return juce::String("Select two or more clips to join.");
    std::ranges::sort(clips, {}, [](const ClipInfo* clip) { return clip->placement.startBeat; });

    if (std::ranges::any_of(
            clips, [](const ClipInfo* clip) { return clip->view != ClipView::Arrangement; }))
        return juce::String("Only clips in the arrangement join.");
    for (size_t i = 1; i < clips.size(); ++i) {
        if (clips[i]->trackId != clips[0]->trackId)
            return juce::String("Only clips on one track join.");
        if (clips[i]->getType() != clips[0]->getType())
            return juce::String("Audio and MIDI clips do not join.");
        if (clips[0]->isMidi() && std::abs(clips[i - 1]->placement.endBeat() -
                                           clips[i]->placement.startBeat) > kAdjacentBeats)
            return juce::String("MIDI clips join only where each one ends as the next starts.");
    }
    return std::nullopt;
}

JoinResult joinClipsInApp(std::vector<ClipId> clipIds, AudioEngine* engine, double bpm) {
    const auto refuse = [](const juce::String& why) { return JoinResult{.refusal = why}; };
    if (const auto why = joinRefusal(clipIds))
        return refuse(*why);

    auto& clipManager = ClipManager::getInstance();
    std::ranges::sort(clipIds, {}, [&clipManager](ClipId id) {
        return clipManager.getClip(id)->placement.startBeat;
    });

    bool keepsAudio = true;
    for (size_t i = 1; i < clipIds.size(); ++i)
        keepsAudio = keepsAudio && JoinClipsCommand(clipIds[i - 1], clipIds[i], bpm).canExecute() &&
                     JoinClipsCommand::keepsAudio(*clipManager.getClip(clipIds[i - 1]),
                                                  *clipManager.getClip(clipIds[i]), bpm);

    auto& undo = UndoManager::getInstance();
    if (keepsAudio) {
        undo.beginCompoundOperation("Join Clips");
        for (size_t i = 1; i < clipIds.size(); ++i)
            undo.executeCommand(
                std::make_unique<JoinClipsCommand>(clipIds.front(), clipIds[i], bpm));
        undo.endCompoundOperation();
        return {.joined = clipIds.front()};
    }

    // Rendered, so an overlap joins as it sounds and a gap joins as silence.
    if (engine == nullptr || !engine->hasActiveEdit())
        return refuse("Joining these clips needs the audio engine.");
    if (!ReplaceWithRenderedClipCommand::spanHoldsOnly(clipIds))
        return refuse("Another clip lies in the range to join. Select it too, or move it.");
    OfflineRenderRequest request;
    if (!ReplaceWithRenderedClipCommand::fillRender(request, clipIds))
        return {};
    auto session = engine->createOfflineRenderSession(engine->isPlaying());
    if (!session)
        return refuse("The render that joins these clips could not start.");
    RenderProgressWindow progress("Joining clips...", session->createTask(request));
    const bool finished = progress.runThread();
    if (!finished || !progress.wasSuccessful()) {
        request.destination.deleteFile();
        return finished ? refuse("The render that joins these clips failed.") : JoinResult{};
    }
    auto command = std::make_unique<ReplaceWithRenderedClipCommand>(clipIds, request.destination);
    auto* raw = command.get();
    undo.executeCommand(std::move(command));
    return {.joined = raw->getJoinedClipId()};
}

JoinClipsState JoinClipsCommand::captureState() {
    auto& clipManager = ClipManager::getInstance();
    JoinClipsState state;

    auto* left = clipManager.getClip(leftClipId_);
    auto* right = clipManager.getClip(rightClipId_);

    state.leftClip = left ? *left : ClipInfo{};
    state.rightClip = right ? *right : ClipInfo{};

    return state;
}

void JoinClipsCommand::restoreState(const JoinClipsState& state) {
    auto& clipManager = ClipManager::getInstance();

    // Restore left clip from snapshot
    if (auto* left = clipManager.getClip(leftClipId_)) {
        *left = state.leftClip;
    }

    // Restore right clip (may have been deleted)
    if (!clipManager.getClip(rightClipId_)) {
        clipManager.restoreClip(state.rightClip);
    } else {
        *clipManager.getClip(rightClipId_) = state.rightClip;
    }

    clipManager.forceNotifyClipsChanged();
    clipManager.forceNotifyClipPropertyChanged(leftClipId_);
}

void JoinClipsCommand::performAction() {
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchClip(leftClipId_);
    states_.watchClip(rightClipId_);
    states_.captureBefore();
    join();
    states_.captureAfter();
}

std::optional<EditForm> JoinClipsCommand::editForm() const {
    return wasExecuted() ? states_.form() : EditForm{};
}

void JoinClipsCommand::join() {
    auto& clipManager = ClipManager::getInstance();
    auto* left = clipManager.getClip(leftClipId_);
    auto* right = clipManager.getClip(rightClipId_);

    if (!left || !right)
        return;

    const double bpm = resolveTimelineBpm(tempo_);
    const double newEndBeats = right->getEndBeats(bpm);
    const double leftStartBeats = left->getStartBeats(bpm);
    const double joinedLengthBeats = newEndBeats - leftStartBeats;

    if (left->isMidi()) {
        // MIDI join behaves like a consolidation pass: render each clip's visible MIDI into
        // plain local clip coordinates, then append the right clip at its timeline offset.
        double beatOffset = right->getStartBeats(bpm) - leftStartBeats;
        ClipInfo flattenedLeft = *left;
        ClipInfo flattenedRight = *right;
        ClipOperations::flattenMidiClip(flattenedLeft);
        ClipOperations::flattenMidiClip(flattenedRight);

        left->midiNotes = std::move(flattenedLeft.midiNotes);
        left->midiCCData = std::move(flattenedLeft.midiCCData);
        left->midiPitchBendData = std::move(flattenedLeft.midiPitchBendData);
        left->midiChannelPressureData = std::move(flattenedLeft.midiChannelPressureData);
        left->midiPolyAftertouchData = std::move(flattenedLeft.midiPolyAftertouchData);
        left->midiProgramChangeData = std::move(flattenedLeft.midiProgramChangeData);
        left->extensionLanes = std::move(flattenedLeft.extensionLanes);

        for (const auto& note : flattenedRight.midiNotes) {
            MidiNote adjustedNote = note;
            adjustedNote.startBeat += beatOffset;
            left->midiNotes.push_back(adjustedNote);
        }

        for (const auto& cc : flattenedRight.midiCCData) {
            MidiCCData adjustedCC = cc;
            adjustedCC.beatPosition += beatOffset;
            left->midiCCData.push_back(adjustedCC);
        }

        for (const auto& pitchBend : flattenedRight.midiPitchBendData) {
            MidiPitchBendData adjustedPitchBend = pitchBend;
            adjustedPitchBend.beatPosition += beatOffset;
            left->midiPitchBendData.push_back(adjustedPitchBend);
        }

        for (const auto& pressure : flattenedRight.midiChannelPressureData) {
            auto adjusted = pressure;
            adjusted.beatPosition += beatOffset;
            left->midiChannelPressureData.push_back(adjusted);
        }
        for (const auto& pressure : flattenedRight.midiPolyAftertouchData) {
            auto adjusted = pressure;
            adjusted.beatPosition += beatOffset;
            left->midiPolyAftertouchData.push_back(adjusted);
        }
        for (const auto& change : flattenedRight.midiProgramChangeData) {
            auto adjusted = change;
            adjusted.beatPosition += beatOffset;
            left->midiProgramChangeData.push_back(adjusted);
        }
        for (const auto& [id, events] : flattenedRight.extensionLanes)
            for (auto adjusted : events) {
                adjusted.beatPosition += beatOffset;
                left->extensionLanes[id].push_back(std::move(adjusted));
            }

        MidiClipEdit::clear(*left);
    } else if (auto* event = left->primaryEvent()) {
        // The left clip's read carries on over the right one; the joined end is the right's.
        if (const auto* tail = right->primaryEvent()) {
            event->fadeOutSeconds = tail->fadeOutSeconds;
            event->fadeOutType = tail->fadeOutType;
            event->fadeOutBehaviour = tail->fadeOutBehaviour;
        }
    }

    // Extend left clip length
    left->setPlacementBeats(leftStartBeats, joinedLengthBeats);
    // A non-looped event's region is exactly what it plays, as splitClipAtBeat leaves each half.
    if (auto* event = left->primaryEvent(); event != nullptr && !left->loopEnabled)
        event->setLoopLengthSeconds(
            event->sourceExtentSeconds(left->placement.lengthBeats, left->getTimelineLength(bpm)));

    // Delete right clip
    clipManager.deleteClip(rightClipId_);

    // The left clip is mutated in place. Deleting the right clip only emits a structural
    // notification, whose sync planner does not resync already-mapped clips.
    clipManager.forceNotifyClipPropertyChanged(leftClipId_);
}

bool JoinClipsCommand::validateState() const {
    auto& clipManager = ClipManager::getInstance();

    auto* left = clipManager.getClip(leftClipId_);
    if (!left)
        return false;

    return left->trackId != INVALID_TRACK_ID;
}

// ============================================================================
// StretchClipCommand
// ============================================================================

StretchClipCommand::StretchClipCommand(ClipId clipId, ClipInfo beforeState)
    : clipId_(clipId), beforeState_(std::move(beforeState)) {}

void StretchClipCommand::execute() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip)
        return;

    if (afterState_.id == INVALID_CLIP_ID) {
        // First execution: clip is already in final state from drag updates.
        // Just capture it for redo.
        afterState_ = *clip;
    } else {
        // Redo: restore the after-state
        *clip = afterState_;
        clipManager.forceNotifyClipsChanged();
    }
}

std::optional<EditForm> StretchClipCommand::editForm() const {
    if (afterState_.id == INVALID_CLIP_ID)
        return EditForm{};
    return clipStatesForm({beforeState_}, {afterState_});
}

void StretchClipCommand::undo() {
    auto& clipManager = ClipManager::getInstance();
    if (auto* clip = clipManager.getClip(clipId_)) {
        *clip = beforeState_;
        clipManager.forceNotifyClipsChanged();
    }
}

// ============================================================================
// SetFadeCommand
// ============================================================================

SetFadeCommand::SetFadeCommand(ClipId clipId, ClipInfo beforeState)
    : clipId_(clipId), beforeState_(std::move(beforeState)) {}

void SetFadeCommand::execute() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip)
        return;

    if (afterState_.id == INVALID_CLIP_ID) {
        // First execution: clip is already in final state from drag updates.
        // Just capture it for redo.
        afterState_ = *clip;
    } else {
        // Redo: restore the after-state
        *clip = afterState_;
        clipManager.forceNotifyClipsChanged();
    }
}

std::optional<EditForm> SetFadeCommand::editForm() const {
    if (afterState_.id == INVALID_CLIP_ID)
        return EditForm{};
    return clipStatesForm({beforeState_}, {afterState_});
}

void SetFadeCommand::undo() {
    auto& clipManager = ClipManager::getInstance();
    if (auto* clip = clipManager.getClip(clipId_)) {
        *clip = beforeState_;
        clipManager.forceNotifyClipsChanged();
    }
}

// ============================================================================
// SetCrossfadeCommand
// ============================================================================

SetCrossfadeCommand::SetCrossfadeCommand(ClipId leftId, ClipId rightId, double startBeat,
                                         double endBeat, double tempo)
    : leftId_(leftId), rightId_(rightId), startBeat_(startBeat), endBeat_(endBeat), tempo_(tempo) {
    auto& clipManager = ClipManager::getInstance();
    const auto* left = clipManager.getClip(leftId_);
    const auto* right = clipManager.getClip(rightId_);
    if (left && right) {
        leftBefore_ = *left;
        rightBefore_ = *right;
        captured_ = true;
    }
}

void SetCrossfadeCommand::execute() {
    if (!captured_)
        return;
    states_.watchClip(leftId_);
    states_.watchClip(rightId_);
    states_.captureBefore();
    succeeded_ = ClipManager::getInstance().setCrossfadeRegionBeats(leftId_, rightId_, startBeat_,
                                                                    endBeat_, tempo_);
    states_.captureAfter();
}

void SetCrossfadeCommand::undo() {
    if (!captured_)
        return;
    auto& clipManager = ClipManager::getInstance();
    if (auto* left = clipManager.getClip(leftId_))
        *left = leftBefore_;
    if (auto* right = clipManager.getClip(rightId_))
        *right = rightBefore_;
    clipManager.forceNotifyClipsChanged();
}

// ============================================================================
// SetVolumeCommand
// ============================================================================

SetVolumeCommand::SetVolumeCommand(ClipId clipId, ClipInfo beforeState)
    : clipId_(clipId), beforeState_(std::move(beforeState)) {}

void SetVolumeCommand::execute() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip)
        return;

    if (afterState_.id == INVALID_CLIP_ID) {
        // First execution: clip is already in final state from drag updates.
        // Just capture it for redo.
        afterState_ = *clip;
    } else {
        // Redo: restore the after-state
        *clip = afterState_;
        clipManager.forceNotifyClipsChanged();
    }
}

std::optional<EditForm> SetVolumeCommand::editForm() const {
    if (afterState_.id == INVALID_CLIP_ID)
        return EditForm{};
    return clipStatesForm({beforeState_}, {afterState_});
}

void SetVolumeCommand::undo() {
    auto& clipManager = ClipManager::getInstance();
    if (auto* clip = clipManager.getClip(clipId_)) {
        *clip = beforeState_;
        clipManager.forceNotifyClipsChanged();
    }
}

// ============================================================================
// RenderClipCommand
// ============================================================================

RenderClipCommand::RenderClipCommand(ClipId clipId, AudioEngine* engine)
    : clipId_(clipId), engine_(engine) {}

void RenderClipCommand::render() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isAudio() || !engine_) {
        DBG("RenderClipCommand: invalid clip or engine");
        return;
    }

    // Snapshot original clip for undo
    originalClipSnapshot_ = *clip;

    if (!engine_->hasActiveEdit()) {
        DBG("RenderClipCommand: no active edit");
        return;
    }

    // Determine output file path — always use the project's renders directory
    juce::File sourceFile(magda::audioEventRef(*clip).sourceFilePath());
    auto rendersDir = ProjectManager::getInstance().getRendersDirectory();
    if (rendersDir == juce::File())
        rendersDir = sourceFile.getParentDirectory().getChildFile("renders");
    rendersDir.createDirectory();

    auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
    juce::String trackName = trackInfo ? trackInfo->name : "Track";
    juce::String clipName =
        clip->name.isNotEmpty() ? clip->name : sourceFile.getFileNameWithoutExtension();
    renderedFile_ =
        rendersDir.getNonexistentChildFile(expandRenderPattern(clipName, trackName), ".wav", false);

    const auto& project = ProjectManager::getInstance().getCurrentProjectInfo();
    OfflineRenderRequest request;
    request.destination = renderedFile_;
    request.bitDepth = project.renderBitDepth;
    request.sampleRate = project.sampleRate;
    request.usePlugins = false;
    request.useMasterPlugins = false;
    request.range = {{clip->placement.startBeat}, {clip->placement.endBeat()}};
    request.trackIds = {clip->trackId};
    request.clipIds = {clipId_};

    // Run render on background thread with progress UI
    auto renderSession = engine_->createOfflineRenderSession(engine_->isPlaying());
    RenderProgressWindow progressWindow(
        "Rendering Clip...", renderSession ? renderSession->createTask(request) : nullptr);
    bool userCancelled = !progressWindow.runThread();

    if (userCancelled || !progressWindow.wasSuccessful()) {
        if (!userCancelled)
            DBG("RenderClipCommand: render failed, no output file");
        if (renderedFile_.existsAsFile())
            renderedFile_.deleteFile();
        return;
    }

    // Capture original clip properties before deletion
    const double startBeats = clip->placement.startBeat;
    const double lengthBeats = clip->placement.lengthBeats;
    TrackId trackId = clip->trackId;
    juce::Colour colour = clip->colour;
    juce::String name = clip->name;

    clipManager.deleteClip(clipId_);

    newClipId_ = clipManager.createRenderedAudioClip(
        trackId, startBeats, lengthBeats, renderedFile_.getFullPathName(),
        renderedBpm(startBeats, startBeats + lengthBeats, engine_->tempoMap()));

    // Copy over visual properties to the new clip
    if (auto* newClip = clipManager.getClip(newClipId_)) {
        newClip->colour = colour;
        newClip->name = name.isNotEmpty() ? name : renderedFile_.getFileNameWithoutExtension();
        clipManager.forceNotifyClipsChanged();

        // Select the new clip so the old (deleted) clip ID doesn't linger in selection
        SelectionManager::getInstance().selectClip(newClipId_);
    }

    success_ = true;
}

void RenderClipCommand::execute() {
    // A redo puts back what the first run made, ids included, and renders nothing.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        success_ = true;
        return;
    }
    states_.watchAll();
    states_.captureBefore();
    render();
    states_.captureAfter();
}

void RenderClipCommand::undo() {
    // The rendered file stays: a redo or a copy that applied the step plays it.
    states_.restoreBefore();
    success_ = false;
}

std::optional<EditForm> RenderClipCommand::editForm() const {
    return states_.formWithSources();
}

// ============================================================================
// RenderTimeSelectionCommand
// ============================================================================

RenderTimeSelectionCommand::RenderTimeSelectionCommand(double startBeat, double endBeat,
                                                       const std::vector<TrackId>& trackIds,
                                                       AudioEngine* engine)
    : startBeat_(startBeat), endBeat_(endBeat), trackIds_(trackIds), engine_(engine) {}

void RenderTimeSelectionCommand::render() {
    if (!engine_ || startBeat_ >= endBeat_ || trackIds_.empty()) {
        DBG("RenderTimeSelectionCommand: invalid inputs");
        return;
    }

    if (!engine_->hasActiveEdit()) {
        DBG("RenderTimeSelectionCommand: no active edit");
        return;
    }

    auto& clipManager = ClipManager::getInstance();

    trackStates_.clear();
    newClipIds_.clear();

    const BeatRange selectionBeats{{startBeat_}, {endBeat_}};

    auto renderSession = engine_->createOfflineRenderSession(engine_->isPlaying());
    if (!renderSession) {
        DBG("RenderTimeSelectionCommand: could not create render session");
        return;
    }

    int trackIndex_ = 0;
    for (auto trackId : trackIds_) {
        ++trackIndex_;
        // Get overlapping clips on this track
        auto overlappingIds = clipManager.getClipsInRange(trackId, startBeat_, endBeat_);
        if (overlappingIds.empty())
            continue;

        // Check all overlapping clips are audio
        bool allAudio = true;
        for (auto cid : overlappingIds) {
            auto* c = clipManager.getClip(cid);
            if (!c || !c->isAudio()) {
                allAudio = false;
                break;
            }
        }
        if (!allAudio)
            continue;

        // Snapshot all overlapping clips for undo
        RenderTrackState trackState;
        trackState.trackId = trackId;
        for (auto cid : overlappingIds) {
            auto* c = clipManager.getClip(cid);
            if (c)
                trackState.originalClips.push_back(*c);
        }

        // Determine output file path from first overlapping clip's source
        auto* firstClip = clipManager.getClip(overlappingIds[0]);
        juce::File sourceFile(magda::audioEventRef(*firstClip).sourceFilePath());
        auto rendersDir = ProjectManager::getInstance().getRendersDirectory();
        if (rendersDir == juce::File())
            rendersDir = sourceFile.getParentDirectory().getChildFile("renders");
        rendersDir.createDirectory();

        auto* trackInfo = TrackManager::getInstance().getTrack(trackId);
        juce::String trackName = trackInfo ? trackInfo->name : "Track";
        auto* firstClipInfo = clipManager.getClip(overlappingIds[0]);
        juce::String clipName = firstClipInfo ? firstClipInfo->name : trackName;
        trackState.renderedFile = rendersDir.getNonexistentChildFile(
            expandRenderPattern(clipName, trackName), ".wav", false);

        const auto& project = ProjectManager::getInstance().getCurrentProjectInfo();
        OfflineRenderRequest request;
        request.destination = trackState.renderedFile;
        request.bitDepth = project.renderBitDepth;
        request.sampleRate = project.sampleRate;
        request.usePlugins = false;
        request.useMasterPlugins = false;
        request.range = selectionBeats;
        request.trackIds = {trackId};

        // Run render on background thread with progress UI
        int trackTotal = static_cast<int>(trackIds_.size());
        juce::String title = "Rendering track " + juce::String(trackIndex_) + " of " +
                             juce::String(trackTotal) + "...";
        RenderProgressWindow progressWindow(title, renderSession->createTask(request));
        bool userCancelled = !progressWindow.runThread();

        if (userCancelled || !progressWindow.wasSuccessful()) {
            if (!userCancelled)
                DBG("RenderTimeSelectionCommand: render failed for track " << trackId);
            if (trackState.renderedFile.existsAsFile())
                trackState.renderedFile.deleteFile();
            if (userCancelled)
                break;
            continue;
        }

        // Delete all overlapping clips
        for (auto cid : overlappingIds) {
            clipManager.deleteClip(cid);
        }

        // Create new clean clip at selection start with selection length
        juce::Colour colour = trackState.originalClips[0].colour;

        trackState.newClipId = clipManager.createRenderedAudioClip(
            trackId, startBeat_, endBeat_ - startBeat_, trackState.renderedFile.getFullPathName(),
            renderedBpm(startBeat_, endBeat_, engine_->tempoMap()));

        if (auto* newClip = clipManager.getClip(trackState.newClipId)) {
            newClip->colour = colour;
            newClip->name = trackName + " (rendered)";
        }

        newClipIds_.push_back(trackState.newClipId);
        trackStates_.push_back(std::move(trackState));
    }

    if (!trackStates_.empty()) {
        clipManager.forceNotifyClipsChanged();
        success_ = true;
    }
}

void RenderTimeSelectionCommand::execute() {
    // A redo puts back what the first run made, ids included, and renders nothing.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        success_ = true;
        return;
    }
    states_.watchAll();
    states_.captureBefore();
    render();
    states_.captureAfter();
}

void RenderTimeSelectionCommand::undo() {
    // The rendered file stays: a redo or a copy that applied the step plays it.
    states_.restoreBefore();
    success_ = false;
}

std::optional<EditForm> RenderTimeSelectionCommand::editForm() const {
    return states_.formWithSources();
}

// ============================================================================
namespace {
bool trimLoopedClip(ClipManager& clipManager, const ClipInfo& clip, double selStart, double selEnd,
                    bool ripple, double durationBeats, std::vector<ClipId>& clipsToDelete,
                    std::vector<ClipId>& clipsToResync, double tempo) {
    if (!clip.loopEnabled)
        return false;

    auto* liveClip = clipManager.getClip(clip.id);
    if (!liveClip)
        return false;

    const double bpm = resolveTimelineBpm(tempo);
    const double clipStart = clip.placement.startBeat;
    const double clipLength = clip.placement.lengthBeats;
    const double clipEnd = clip.placement.endBeat();
    bool startsBeforeSel = clipStart < selStart;
    bool endsAfterSel = clipEnd > selEnd;

    if (startsBeforeSel && endsAfterSel) {
        if (!ripple) {
            // Non-ripple: need two clips with a gap — fall through to normal split logic
            return false;
        }
        // Ripple: reduce length by duration, gap gets closed
        ClipOperations::setBeatPlacement(*liveClip, liveClip->placement.startBeat,
                                         liveClip->placement.lengthBeats - durationBeats, bpm);
        clipsToResync.push_back(clip.id);
    } else if (startsBeforeSel) {
        // Spans left boundary: trim right edge
        ClipOperations::setBeatPlacement(*liveClip, liveClip->placement.startBeat,
                                         selStart - clipStart, bpm);
        clipsToResync.push_back(clip.id);
    } else if (endsAfterSel) {
        // Spans right boundary: trim left edge, adjust phase
        const double trimBeats = selEnd - clipStart;
        ClipOperations::setBeatPlacement(*liveClip, ripple ? selStart : selEnd,
                                         clipLength - trimBeats, bpm);
        clipsToResync.push_back(clip.id);

        // E1: the start is the content heard past the trimmed portion.
        if (clip.isMidi())
            MidiClipEdit::startAt(*liveClip, clip, trimBeats);
    } else {
        // Fully inside: delete
        clipsToDelete.push_back(clip.id);
    }

    return true;
}

/// Removes what @p trackIds (all when empty) hold between the beats, without moving what follows.
void clearBeatRange(double startBeat, double endBeat, const std::vector<TrackId>& trackIds,
                    double tempo) {
    auto& clipManager = ClipManager::getInstance();
    const double durationBeats = endBeat - startBeat;
    const double bpm = resolveTimelineBpm(tempo);

    auto isAffectedTrack = [&trackIds](TrackId trackId) {
        return trackIds.empty() || std::ranges::find(trackIds, trackId) != trackIds.end();
    };

    std::vector<ClipId> clipsToDelete;
    // Trimmed in place, so they need a property notification for the engine to take the new
    // length: forceNotifyClipsChanged() only reconciles add, remove and move.
    std::vector<ClipId> clipsToResync;

    for (const auto& clip : clipManager.getArrangementClips()) {
        if (!isAffectedTrack(clip.trackId))
            continue;

        const double clipStart = clip.placement.startBeat;
        const double clipEnd = clip.placement.endBeat();
        if (clipStart >= endBeat || clipEnd <= startBeat)
            continue;

        // Looped clips: just adjust boundaries, don't split/delete notes
        if (trimLoopedClip(clipManager, clip, startBeat, endBeat, false, durationBeats,
                           clipsToDelete, clipsToResync, tempo))
            continue;

        const bool startsBeforeSel = clipStart < startBeat;
        const bool endsAfterSel = clipEnd > endBeat;

        if (startsBeforeSel && endsAfterSel) {
            // Keep both sides: split at each edge and delete the middle piece.
            const ClipId rightId = clipManager.splitClipAtBeat(clip.id, startBeat, tempo);
            if (rightId != INVALID_CLIP_ID) {
                clipManager.splitClipAtBeat(rightId, endBeat, tempo);
                clipsToDelete.push_back(rightId);
            }
        } else if (startsBeforeSel) {
            if (auto* liveClip = clipManager.getClip(clip.id)) {
                ClipOperations::setBeatPlacement(*liveClip, liveClip->placement.startBeat,
                                                 startBeat - clipStart, bpm);
                clipsToResync.push_back(clip.id);
            }
        } else if (endsAfterSel) {
            clipManager.splitClipAtBeat(clip.id, endBeat, tempo);
            clipsToDelete.push_back(clip.id);
        } else {
            clipsToDelete.push_back(clip.id);
        }
    }

    for (const auto clipId : clipsToDelete)
        clipManager.deleteClip(clipId);

    clipManager.forceNotifyClipsChanged();
    clipManager.forceNotifyMultipleClipPropertiesChanged(clipsToResync);
}
}  // namespace

// ============================================================================
// DeleteTimeSelectionCommand (no ripple)
// ============================================================================

DeleteTimeSelectionCommand::DeleteTimeSelectionCommand(double startBeat, double endBeat,
                                                       const std::vector<TrackId>& trackIds,
                                                       double tempo)
    : startBeat_(startBeat), endBeat_(endBeat), trackIds_(trackIds), tempo_(tempo) {}

void DeleteTimeSelectionCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchTracks(trackIds_);
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> DeleteTimeSelectionCommand::editForm() const {
    return states_.form();
}

void DeleteTimeSelectionCommand::run() {
    // Snapshot all arrangement clips for reliable undo
    snapshot_ = ClipManager::getInstance().getArrangementClips();
    if (endBeat_ <= startBeat_)
        return;
    clearBeatRange(startBeat_, endBeat_, trackIds_, tempo_);
    executed_ = true;
}

void DeleteTimeSelectionCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }

    for (const auto& clip : snapshot_) {
        clipManager.restoreClip(clip);
    }

    clipManager.forceNotifyClipsChanged();
    // Re-trimmed/kept clips keep their engine mapping, so forceNotifyClipsChanged
    // (topology only) won't restore their length/position. Push every restored
    // clip's placement back to the engine; unchanged clips are cheap no-ops.
    clipManager.forceNotifyMultipleClipPropertiesChanged(
        snapshot_ | std::views::transform(&ClipInfo::id) | toStd<std::vector<ClipId>>());
    executed_ = false;
}

// ============================================================================
// InsertTimeCommand (ripple insert empty space, beats-native)
// ============================================================================

InsertTimeCommand::InsertTimeCommand(double insertBeat, double durationBeats,
                                     const std::vector<TrackId>& trackIds, double tempo)
    : insertBeat_(insertBeat), durationBeats_(durationBeats), trackIds_(trackIds), tempo_(tempo) {}

void InsertTimeCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchTracks(trackIds_);
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> InsertTimeCommand::editForm() const {
    return states_.form();
}

void InsertTimeCommand::run() {
    auto& clipManager = ClipManager::getInstance();

    // Snapshot all arrangement clips for reliable undo
    snapshot_ = clipManager.getArrangementClips();

    if (durationBeats_ <= 0.0)
        return;
    // Timeline placement is beat-domain, so the ripple is a pure beat delta.
    // bpm is only needed at the seconds-cache boundary inside setBeatPlacement.
    const double bpm = resolveTimelineBpm(tempo_);
    constexpr double epsilon = 1.0e-9;

    auto isAffectedTrack = [this](TrackId trackId) {
        if (trackIds_.empty())
            return true;
        return std::find(trackIds_.begin(), trackIds_.end(), trackId) != trackIds_.end();
    };

    // Clips shifted/grown/split in place. forceNotifyClipsChanged() only
    // reconciles add/remove/move topology, so these need an explicit property
    // notification or the engine keeps their original placement.
    std::vector<ClipId> clipsToResync;

    // Work on a copy of the clip list since we split/shift live clips as we go.
    auto allClips = clipManager.getArrangementClips();
    for (const auto& clip : allClips) {
        if (!isAffectedTrack(clip.trackId))
            continue;

        const double clipStartBeat = clip.placement.startBeat;
        const double clipEndBeat = clip.placement.endBeat();

        // Entirely before the insert point: untouched.
        if (clipEndBeat <= insertBeat_ + epsilon)
            continue;

        if (clipStartBeat >= insertBeat_ - epsilon) {
            // Entirely at/after the insert point: shift right by durationBeats.
            auto* liveClip = clipManager.getClip(clip.id);
            if (liveClip) {
                ClipOperations::setBeatPlacement(*liveClip,
                                                 liveClip->placement.startBeat + durationBeats_,
                                                 liveClip->placement.lengthBeats, bpm);
                clipsToResync.push_back(clip.id);
            }
            continue;
        }

        // Clip spans the insert point (clipStartBeat < insertBeat_ < clipEndBeat).
        if (clip.loopEnabled) {
            // Looped clip: grow its length by durationBeats so the loop plays
            // through the inserted gap rather than being cut.
            auto* liveClip = clipManager.getClip(clip.id);
            if (liveClip) {
                ClipOperations::setBeatPlacement(*liveClip, liveClip->placement.startBeat,
                                                 liveClip->placement.lengthBeats + durationBeats_,
                                                 bpm);
                clipsToResync.push_back(clip.id);
            }
            continue;
        }

        // Non-looped clip: split at the insert beat and push the tail right.
        ClipId tailId = clipManager.splitClipAtBeat(clip.id, insertBeat_, bpm);
        if (tailId != INVALID_CLIP_ID) {
            auto* tailClip = clipManager.getClip(tailId);
            if (tailClip) {
                ClipOperations::setBeatPlacement(*tailClip, insertBeat_ + durationBeats_,
                                                 tailClip->placement.lengthBeats, bpm);
                clipsToResync.push_back(tailId);
            }
        }
    }

    clipManager.forceNotifyClipsChanged();
    clipManager.forceNotifyMultipleClipPropertiesChanged(clipsToResync);
    executed_ = true;
}

void InsertTimeCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    // Delete all current arrangement clips
    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }

    // Restore from snapshot
    for (const auto& clip : snapshot_) {
        clipManager.restoreClip(clip);
    }

    clipManager.forceNotifyClipsChanged();
    // Push every restored placement back to the engine so shifted/split clips
    // return to their pre-insert positions; unchanged clips are cheap no-ops.
    clipManager.forceNotifyMultipleClipPropertiesChanged(
        snapshot_ | std::views::transform(&ClipInfo::id) | toStd<std::vector<ClipId>>());
    executed_ = false;
}

// ============================================================================
// SplitClipsAtBeatCommand
// ============================================================================

SplitClipsAtBeatCommand::SplitClipsAtBeatCommand(double splitBeat,
                                                 const std::vector<TrackId>& trackIds, double tempo)
    : splitBeat_(splitBeat), trackIds_(trackIds), tempo_(tempo) {}

void SplitClipsAtBeatCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchTracks(trackIds_);
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> SplitClipsAtBeatCommand::editForm() const {
    return states_.form();
}

void SplitClipsAtBeatCommand::run() {
    auto& clipManager = ClipManager::getInstance();

    // Snapshot all arrangement clips for reliable undo
    snapshot_ = clipManager.getArrangementClips();
    createdClipIds_.clear();

    const double bpm = resolveTimelineBpm(tempo_);
    constexpr double epsilon = 1.0e-9;

    auto isAffectedTrack = [this](TrackId trackId) {
        if (trackIds_.empty())
            return true;
        return std::find(trackIds_.begin(), trackIds_.end(), trackId) != trackIds_.end();
    };

    // Collect the clips to split first: splitClipAtBeat adds a new clip, so we
    // must not iterate the live list while mutating it.
    std::vector<ClipId> clipsToSplit;
    for (const auto& clip : clipManager.getArrangementClips()) {
        if (!isAffectedTrack(clip.trackId))
            continue;
        // Only clips that strictly straddle the beat need a cut.
        if (clip.placement.startBeat < splitBeat_ - epsilon &&
            clip.placement.endBeat() > splitBeat_ + epsilon)
            clipsToSplit.push_back(clip.id);
    }

    for (auto clipId : clipsToSplit) {
        ClipId rightId = clipManager.splitClipAtBeat(clipId, splitBeat_, bpm);
        if (rightId != INVALID_CLIP_ID)
            createdClipIds_.push_back(rightId);
    }

    executed_ = true;
}

void SplitClipsAtBeatCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    // Delete all current arrangement clips
    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }

    // Restore from snapshot
    for (const auto& clip : snapshot_) {
        clipManager.restoreClip(clip);
    }

    clipManager.forceNotifyClipsChanged();
    // Re-merged clips keep their engine mapping, so push every restored
    // placement back to the engine; unchanged clips are cheap no-ops.
    clipManager.forceNotifyMultipleClipPropertiesChanged(
        snapshot_ | std::views::transform(&ClipInfo::id) | toStd<std::vector<ClipId>>());
    createdClipIds_.clear();
    executed_ = false;
}

// ============================================================================
// RippleDeleteRangeCommand
// ============================================================================

RippleDeleteRangeCommand::RippleDeleteRangeCommand(double startBeat, double endBeat,
                                                   const std::vector<TrackId>& trackIds,
                                                   double tempo)
    : startBeat_(startBeat), endBeat_(endBeat), trackIds_(trackIds), tempo_(tempo) {}

void RippleDeleteRangeCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchTracks(trackIds_);
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> RippleDeleteRangeCommand::editForm() const {
    return states_.form();
}

void RippleDeleteRangeCommand::run() {
    auto& clipManager = ClipManager::getInstance();

    snapshot_ = clipManager.getArrangementClips();

    const double duration = endBeat_ - startBeat_;
    if (duration <= 0.0)
        return;
    const double bpm = resolveTimelineBpm(tempo_);
    constexpr double eps = 1.0e-9;

    auto isAffectedTrack = [this](TrackId trackId) {
        if (trackIds_.empty())
            return true;
        return std::find(trackIds_.begin(), trackIds_.end(), trackId) != trackIds_.end();
    };

    std::vector<ClipId> clipsToDelete;
    std::vector<ClipId> clipsToResync;

    auto allClips = clipManager.getArrangementClips();
    for (const auto& clip : allClips) {
        if (!isAffectedTrack(clip.trackId))
            continue;

        const double clipStart = clip.placement.startBeat;
        const double clipEnd = clip.placement.endBeat();

        // Entirely before the range: untouched. Entirely after: handled by the
        // ripple pass below.
        if (clipEnd <= startBeat_ + eps || clipStart >= endBeat_ - eps)
            continue;

        const bool spansStart = clipStart < startBeat_ - eps;
        const bool spansEnd = clipEnd > endBeat_ + eps;

        if (clip.loopEnabled) {
            // Looped clips adjust their bounds instead of splitting.
            auto* live = clipManager.getClip(clip.id);
            if (!live)
                continue;
            if (spansStart && spansEnd) {
                ClipOperations::setBeatPlacement(*live, clipStart, (clipEnd - clipStart) - duration,
                                                 bpm);
                clipsToResync.push_back(clip.id);
            } else if (spansStart) {
                ClipOperations::setBeatPlacement(*live, clipStart, startBeat_ - clipStart, bpm);
                clipsToResync.push_back(clip.id);
            } else if (spansEnd) {
                ClipOperations::setBeatPlacement(*live, startBeat_, clipEnd - endBeat_, bpm);
                if (clip.isMidi())
                    MidiClipEdit::startAt(*live, clip, endBeat_ - clipStart);
                clipsToResync.push_back(clip.id);
            } else {
                clipsToDelete.push_back(clip.id);
            }
            continue;
        }

        if (spansStart && spansEnd) {
            // Split at both boundaries, drop the middle, pull the tail left.
            ClipId rightId = clipManager.splitClipAtBeat(clip.id, startBeat_, bpm);
            if (rightId != INVALID_CLIP_ID) {
                ClipId tailId = clipManager.splitClipAtBeat(rightId, endBeat_, bpm);
                clipsToDelete.push_back(rightId);
                if (tailId != INVALID_CLIP_ID) {
                    auto* tail = clipManager.getClip(tailId);
                    if (tail) {
                        ClipOperations::setBeatPlacement(*tail, startBeat_,
                                                         tail->placement.lengthBeats, bpm);
                        clipsToResync.push_back(tailId);
                    }
                }
            }
        } else if (spansStart) {
            auto* live = clipManager.getClip(clip.id);
            if (live) {
                ClipOperations::setBeatPlacement(*live, clipStart, startBeat_ - clipStart, bpm);
                clipsToResync.push_back(clip.id);
            }
        } else if (spansEnd) {
            ClipId tailId = clipManager.splitClipAtBeat(clip.id, endBeat_, bpm);
            clipsToDelete.push_back(clip.id);
            if (tailId != INVALID_CLIP_ID) {
                auto* tail = clipManager.getClip(tailId);
                if (tail) {
                    ClipOperations::setBeatPlacement(*tail, startBeat_, tail->placement.lengthBeats,
                                                     bpm);
                    clipsToResync.push_back(tailId);
                }
            }
        } else {
            clipsToDelete.push_back(clip.id);
        }
    }

    for (auto clipId : clipsToDelete)
        clipManager.deleteClip(clipId);

    // Ripple pass: shift clips at/after the range end left to close the gap.
    for (auto& clip : clipManager.getArrangementClips()) {
        if (!isAffectedTrack(clip.trackId))
            continue;
        auto* live = clipManager.getClip(clip.id);
        if (live && live->placement.startBeat >= endBeat_ - eps) {
            ClipOperations::setBeatPlacement(*live, live->placement.startBeat - duration,
                                             live->placement.lengthBeats, bpm);
            clipsToResync.push_back(clip.id);
        }
    }

    clipManager.forceNotifyClipsChanged();
    clipManager.forceNotifyMultipleClipPropertiesChanged(clipsToResync);
    executed_ = true;
}

void RippleDeleteRangeCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }

    for (const auto& clip : snapshot_) {
        clipManager.restoreClip(clip);
    }

    clipManager.forceNotifyClipsChanged();
    clipManager.forceNotifyMultipleClipPropertiesChanged(
        snapshot_ | std::views::transform(&ClipInfo::id) | toStd<std::vector<ClipId>>());
    executed_ = false;
}

// ============================================================================
// BounceInPlaceCommand
// ============================================================================

BounceInPlaceCommand::BounceInPlaceCommand(ClipId clipId, AudioEngine* engine, BounceRange range)
    : clipId_(clipId), engine_(engine), range_(range) {}

void BounceInPlaceCommand::render() {
    // Reset per-run so a stale failure message can't leak into a later
    // success/cancel (redo re-invokes execute() on the same object).
    errorMessage_.clear();
    success_ = false;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || !engine_) {
        DBG("BounceInPlaceCommand: invalid clip (must be MIDI) or engine");
        return;
    }

    // Must be on a track with an instrument
    auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
    if (!trackInfo || !trackInfo->hasInstrument()) {
        DBG("BounceInPlaceCommand: clip must be on a track with an instrument");
        return;
    }

    // Snapshot original clip for undo
    replacement_.setOriginalClip(*clip);
    const double projectBPM = currentProjectBpm();
    const auto* tempoMap =
        TimelineController::getCurrent() ? TimelineController::getCurrent()->tempoMap() : nullptr;
    const auto bounceRange =
        resolveBounceRenderRange(replacement_.getOriginalClip(), range_, tempoMap, true);

    if (!engine_->hasActiveEdit()) {
        DBG("BounceInPlaceCommand: no active edit");
        return;
    }

    // Determine output file path — always the project's renders directory.
    // A bounce file is referenced by a clip inside the project, so it must live
    // in the project media tree (so save/collect/move keeps it). It must NOT
    // honour Config::getRenderFolder(): that is the global Export-to-file
    // folder, and letting it hijack bounce output drops the file outside the
    // project (e.g. on the Desktop) where the project can't track it.
    auto rendersDir = ProjectManager::getInstance().getRendersDirectory();
    if (rendersDir == juce::File())
        rendersDir = engine_->getEditFile().getParentDirectory().getChildFile("renders");
    // Verify the destination is actually writable before handing the renderer a
    // dead destFile. On a read-only / unavailable project media tree the render
    // would otherwise fail with only a DBG line and no bounced clip, leaving the
    // user with nothing and no explanation. Bail with a visible error instead.
    // Safe to return here: the transport hasn't been touched yet.
    if (rendersDir.createDirectory().failed() || !rendersDir.hasWriteAccess()) {
        errorMessage_ =
            "Bounce failed: can't write to the renders folder:\n" + rendersDir.getFullPathName();
        juce::Logger::writeToLog(errorMessage_);
        return;
    }

    {
        auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
        juce::String trackName = trackInfo ? trackInfo->name : "Track";
        juce::String clipName = clip->name.isNotEmpty() ? clip->name : "clip";
        // Renders and bounces share this folder and expand independently
        // configurable patterns, so the two can name the same file. Claim a
        // free name: overwriting would leave another clip playing this audio
        // and let undo delete a file it does not own.
        renderedFile_ = rendersDir.getNonexistentChildFile(expandBouncePattern(clipName, trackName),
                                                           ".wav", false);
    }

    // Match the original bounce lifecycle: stop before capture or FX bypass,
    // and resume once after every render/capture cleanup has completed.
    PlaybackResumeScope playbackScope(*engine_);

    // External insert returns only exist live — run the capture pass first,
    // with the chain still fully enabled (#1623). The taps substitute the
    // captured returns during the offline render below.
    InsertCaptureScope captureScope;
    if (trackNeedsInsertCapture(clip->trackId)) {
        const double renderRate = ProjectManager::getInstance().getCurrentProjectInfo().sampleRate;
        if (!runInsertCapturePass(*engine_, bounceRange.startSeconds, bounceRange.endSeconds,
                                  renderRate)) {
            // A user cancel (no recorded error) stays quiet; a real capture
            // failure gets the toast.
            auto* service = engine_->getInsertRenderCapture();
            if (service != nullptr &&
                service->getLastPassError() != InsertRenderCapture::PassError::None) {
                errorMessage_ = "Bounce failed: couldn't capture the external insert return.";
                juce::Logger::writeToLog(errorMessage_);
            }
            return;
        }
        captureScope.service = engine_->getInsertRenderCapture();

        // The pass ran the live transport; listener callbacks may have
        // invalidated the model clip pointer — re-resolve.
        clip = clipManager.getClip(clipId_);
        if (clip == nullptr) {
            errorMessage_ = "Bounce failed: the clip disappeared during the capture pass.";
            juce::Logger::writeToLog(errorMessage_);
            return;
        }
    }

    const auto& project = ProjectManager::getInstance().getCurrentProjectInfo();
    // The instrument's own output: the effects after it stay out of the bounce.
    const auto request = bounceRenderRequest(bounceRange, clip->trackId, clipId_, renderedFile_,
                                             project.bounceBitDepth, project.sampleRate, false);

    // Render
    bool userCancelled = false;
    bool renderSucceeded = false;
    {
        auto renderSession = engine_->createOfflineRenderSession(false);
        RenderProgressWindow progressWindow(
            "Bouncing In Place...", renderSession ? renderSession->createTask(request) : nullptr);
        userCancelled = !progressWindow.runThread();
        renderSucceeded = progressWindow.wasSuccessful();
    }

    if (userCancelled || !renderSucceeded) {
        if (!userCancelled) {
            errorMessage_ = "Bounce failed: couldn't write the audio file "
                            "(the disk may be full or unwritable):\n" +
                            renderedFile_.getFullPathName();
            juce::Logger::writeToLog(errorMessage_);
        }
        if (renderedFile_.existsAsFile())
            renderedFile_.deleteFile();
        return;
    }

    // Replace only the selected portion. The helper retains source material on
    // either side of a partial bounce and keeps its undo bookkeeping local.
    if (!replacement_.replace(clipManager, clipId_, bounceRange, renderedFile_.getFullPathName(),
                              projectBPM)) {
        renderedFile_.deleteFile();
        errorMessage_ = "Bounce failed: couldn't replace the source clip with bounced audio.";
        return;
    }

    if (auto* newClip = clipManager.getClip(replacement_.getNewClipId())) {
        const auto& originalClip = replacement_.getOriginalClip();
        newClip->colour = originalClip.colour;
        newClip->name = originalClip.name.isNotEmpty()
                            ? originalClip.name
                            : renderedFile_.getFileNameWithoutExtension();
        clipManager.forceNotifyClipsChanged();
    }

    success_ = true;
}

void BounceInPlaceCommand::execute() {
    // A redo puts back what the first run made, ids included, and renders nothing.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        success_ = true;
        return;
    }
    states_.watchAll();
    states_.captureBefore();
    render();
    states_.captureAfter();
}

void BounceInPlaceCommand::undo() {
    // The rendered file stays: a redo or a copy that applied the step plays it.
    states_.restoreBefore();
    success_ = false;
}

std::optional<EditForm> BounceInPlaceCommand::editForm() const {
    return states_.formWithSources();
}

// ============================================================================
// BounceToNewTrackCommand
// ============================================================================

BounceToNewTrackCommand::BounceToNewTrackCommand(ClipId clipId, AudioEngine* engine,
                                                 BounceRange range)
    : clipId_(clipId), engine_(engine), range_(range) {}

void BounceToNewTrackCommand::render() {
    // Reset per-run so a stale failure message can't leak into a later
    // success/cancel (redo re-invokes execute() on the same object).
    errorMessage_.clear();
    success_ = false;
    newClipId_ = INVALID_CLIP_ID;
    newTrackId_ = INVALID_TRACK_ID;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !engine_) {
        DBG("BounceToNewTrackCommand: invalid clip or engine");
        return;
    }

    if (!engine_->hasActiveEdit()) {
        DBG("BounceToNewTrackCommand: no active edit");
        return;
    }

    const auto* tempoMap =
        TimelineController::getCurrent() ? TimelineController::getCurrent()->tempoMap() : nullptr;
    const auto bounceRange = resolveBounceRenderRange(*clip, range_, tempoMap, false);
    const auto sourceClipName = clip->name;
    const auto sourceClipColour = clip->colour;
    const auto sourceTrackId = clip->trackId;

    // Determine output file path — always the project's renders directory.
    // A bounce file is referenced by a clip inside the project, so it must live
    // in the project media tree (so save/collect/move keeps it). It must NOT
    // honour Config::getRenderFolder(): that is the global Export-to-file
    // folder, and letting it hijack bounce output drops the file outside the
    // project (e.g. on the Desktop) where the project can't track it.
    auto rendersDir = ProjectManager::getInstance().getRendersDirectory();
    if (rendersDir == juce::File())
        rendersDir = engine_->getEditFile().getParentDirectory().getChildFile("renders");
    // Verify the destination is actually writable before handing the renderer a
    // dead destFile. On a read-only / unavailable project media tree the render
    // would otherwise fail with only a DBG line and no bounced clip, leaving the
    // user with nothing and no explanation. Bail with a visible error instead.
    // Safe to return here: the transport hasn't been touched yet.
    if (rendersDir.createDirectory().failed() || !rendersDir.hasWriteAccess()) {
        errorMessage_ =
            "Bounce failed: can't write to the renders folder:\n" + rendersDir.getFullPathName();
        juce::Logger::writeToLog(errorMessage_);
        return;
    }

    {
        auto* trackInfo = TrackManager::getInstance().getTrack(clip->trackId);
        juce::String trackName = trackInfo ? trackInfo->name : "Track";
        juce::String clipName = clip->name.isNotEmpty() ? clip->name : "clip";
        // Renders and bounces share this folder and expand independently
        // configurable patterns, so the two can name the same file. Claim a
        // free name: overwriting would leave another clip playing this audio
        // and let undo delete a file it does not own.
        renderedFile_ = rendersDir.getNonexistentChildFile(expandBouncePattern(clipName, trackName),
                                                           ".wav", false);
    }

    PlaybackResumeScope playbackScope(*engine_);

    const auto& project = ProjectManager::getInstance().getCurrentProjectInfo();

    // External insert returns only exist live — capture them first (#1623).
    InsertCaptureScope captureScope;
    if (trackNeedsInsertCapture(sourceTrackId)) {
        if (!runInsertCapturePass(*engine_, bounceRange.startSeconds, bounceRange.endSeconds,
                                  project.sampleRate)) {
            auto* service = engine_->getInsertRenderCapture();
            if (service != nullptr &&
                service->getLastPassError() != InsertRenderCapture::PassError::None) {
                errorMessage_ = "Bounce failed: couldn't capture the external insert return.";
                juce::Logger::writeToLog(errorMessage_);
            }
            return;
        }
        captureScope.service = engine_->getInsertRenderCapture();
    }

    const auto request = bounceRenderRequest(bounceRange, sourceTrackId, clipId_, renderedFile_,
                                             project.bounceBitDepth, project.sampleRate, true);

    // Render
    bool userCancelled = false;
    bool renderSucceeded = false;
    {
        auto renderSession = engine_->createOfflineRenderSession(false);
        RenderProgressWindow progressWindow("Bouncing To New Track...",
                                            renderSession ? renderSession->createTask(request)
                                                          : nullptr);
        userCancelled = !progressWindow.runThread();
        renderSucceeded = progressWindow.wasSuccessful();
    }

    if (userCancelled || !renderSucceeded) {
        if (!userCancelled) {
            errorMessage_ = "Bounce failed: couldn't write the audio file "
                            "(the disk may be full or unwritable):\n" +
                            renderedFile_.getFullPathName();
            juce::Logger::writeToLog(errorMessage_);
        }
        if (renderedFile_.existsAsFile())
            renderedFile_.deleteFile();
        return;
    }

    // Create new audio track after the source track
    auto& trackManager = TrackManager::getInstance();
    juce::String trackName =
        sourceClipName.isNotEmpty() ? sourceClipName + " (bounced)" : "Bounced";
    newTrackId_ = trackManager.createTrack(trackName, TrackType::Media);

    // Move new track to position after source track
    int sourceIndex = trackManager.getTrackIndex(sourceTrackId);
    if (sourceIndex >= 0) {
        trackManager.moveTrack(newTrackId_, sourceIndex + 1);
    }

    // Create audio clip on new track
    newClipId_ = clipManager.createRenderedAudioClip(
        newTrackId_, bounceRange.startBeats, bounceRange.lengthBeats(),
        renderedFile_.getFullPathName(),
        renderedBpm(bounceRange.lengthBeats(), bounceRange.endSeconds - bounceRange.startSeconds),
        ClipView::Arrangement);

    if (auto* newClip = clipManager.getClip(newClipId_)) {
        newClip->colour = sourceClipColour;
        newClip->name = sourceClipName.isNotEmpty() ? sourceClipName
                                                    : renderedFile_.getFileNameWithoutExtension();
        clipManager.forceNotifyClipsChanged();
    }

    success_ = true;
}

void BounceToNewTrackCommand::execute() {
    // A redo puts back the track the first run made, ids included, and renders nothing.
    if (made_) {
        restoreTracks(*made_);
        success_ = true;
        return;
    }
    render();
    if (success_)
        made_ = TrackRestore{newTrackId_, collectTrackSubtree(newTrackId_), {}};
}

void BounceToNewTrackCommand::undo() {
    if (!success_)
        return;
    // The rendered file stays: a redo or a copy that applied the step plays it.
    TrackManager::getInstance().deleteTrack(made_->rootId);
    success_ = false;
}

std::optional<EditForm> BounceToNewTrackCommand::editForm() const {
    if (!made_)
        return EditForm{};
    EditForm form;
    if (auto pooled = sourcesRestoreOperation(made_->tracks.front().clips))
        form.forward.push_back(std::move(*pooled));
    form.append(trackCreationForm(*made_));
    return form;
}

// ============================================================================
// BounceTrackRangeCommand
// ============================================================================

namespace {

/// The tracks keying a sidechain on a device or rack of @p track.
std::vector<TrackId> sidechainKeys(const TrackInfo& track) {
    std::vector<TrackId> keys;
    const auto collect = [&keys](const SidechainConfig& sidechain) {
        if (sidechain.isActive())
            keys.push_back(sidechain.sourceTrackId);
    };
    chain_walk::forEachNode(
        track.chain.fxChainElements, ChainNodePath::trackLevel(track.id), chain_walk::Pads::Enter,
        [&](const DeviceInfo& device, const ChainNodePath&) { collect(device.sidechain); },
        [&](const RackInfo& rack, const ChainNodePath&) {
            collect(rack.sidechain);
            return chain_walk::Descend::Into;
        });
    for (const auto& element : track.chain.postFxChainElements)
        collect(element.device.sidechain);
    return keys;
}

/**
 * @brief The tracks a track bounce renders: the track alone in place; to a new track, its stem's
 *        sources and whatever keys their sidechains, which the stem render keeps out of its output.
 */
std::vector<TrackId> trackBounceSources(TrackId trackId, TrackBounceTarget target) {
    if (target == TrackBounceTarget::InPlace)
        return {trackId};
    auto& trackManager = TrackManager::getInstance();
    const auto& tracks = trackManager.getTracks();
    auto sources = daw::engine_host::stemSources(tracks, trackId);
    for (size_t i = 0; i < sources.size(); ++i) {
        const auto* track = trackManager.getTrack(sources[i]);
        if (track == nullptr)
            continue;
        for (const auto key : sidechainKeys(*track))
            for (const auto source : daw::engine_host::stemSources(tracks, key))
                if (std::ranges::find(sources, source) == sources.end())
                    sources.push_back(source);
    }
    return sources;
}

const TempoMap* currentTempoMap() {
    auto* controller = TimelineController::getCurrent();
    return controller != nullptr ? controller->tempoMap() : nullptr;
}

}  // namespace

OfflineRenderRequest trackBounceRenderRequest(TrackId trackId, const BounceRange& range,
                                              TrackBounceTarget target,
                                              const juce::File& destination, int bitDepth,
                                              double sampleRate) {
    const bool toNewTrack = target == TrackBounceTarget::NewTrack;
    OfflineRenderRequest request;
    request.destination = destination;
    request.bitDepth = bitDepth;
    request.sampleRate = sampleRate;
    request.usePlugins = true;
    request.useMasterPlugins = false;
    request.useTrackEffects = toNewTrack;
    request.range = {{range.startBeats}, {range.endBeats}};
    // A tail is kept by selecting past the end, as for a clip bounce (#3693).
    request.tailSeconds = 0.0;
    request.trackIds = trackBounceSources(trackId, target);
    request.stemTrackId = toNewTrack ? trackId : INVALID_TRACK_ID;
    return request;
}

BounceTrackRangeCommand::BounceTrackRangeCommand(TrackId trackId, BounceRange range,
                                                 TrackBounceTarget target, juce::File rendered)
    : trackId_(trackId), range_(range), target_(target), rendered_(std::move(rendered)) {}

juce::String BounceTrackRangeCommand::refusal(TrackId trackId, const BounceRange& range,
                                              TrackBounceTarget target) {
    if (!range.isValid())
        return "The range to bounce is empty.";
    auto& trackManager = TrackManager::getInstance();
    const auto* track = trackManager.getTrack(trackId);
    if (track == nullptr)
        return "The track to bounce is gone.";
    if (track->type == TrackType::Master || !traitsOf(track->type).isRendered)
        return track->name + " can't be bounced.";

    if (target == TrackBounceTarget::InPlace) {
        if (track->frozen)
            return track->name + " is frozen, so it can't be bounced in place.";
        if (!traitsOf(track->type).hasTimeline || !track->hasInstrument())
            return "Bounce In Place needs an instrument on " + track->name + ".";
    }

    // Without a clip or an instrument among the rendered tracks the render is silence.
    const auto sources = trackBounceSources(trackId, target);
    const bool sounds = std::ranges::any_of(sources, [&](TrackId id) {
        const auto* source = trackManager.getTrack(id);
        return source != nullptr && (source->hasInstrument() ||
                                     !ClipManager::getInstance()
                                          .getClipsInRange(id, range.startBeats, range.endBeats)
                                          .empty());
    });
    if (!sounds)
        return "Nothing plays on " + track->name + " in the range to bounce.";
    return {};
}

juce::String BounceTrackRangeCommand::fillRender(OfflineRenderRequest& request, TrackId trackId,
                                                 const BounceRange& range,
                                                 TrackBounceTarget target) {
    if (auto why = refusal(trackId, range, target); why.isNotEmpty())
        return why;

    // In the project's media tree, so save and collect keep the file the clip plays.
    const auto rendersDir = ProjectManager::getInstance().getRendersDirectory();
    if (rendersDir == juce::File() || rendersDir.createDirectory().failed() ||
        !rendersDir.hasWriteAccess())
        return "Bounce failed: can't write to the renders folder:\n" + rendersDir.getFullPathName();

    const auto trackName = TrackManager::getInstance().getTrack(trackId)->name;
    const auto& project = ProjectManager::getInstance().getCurrentProjectInfo();
    request =
        trackBounceRenderRequest(trackId, range, target,
                                 rendersDir.getNonexistentChildFile(
                                     expandBouncePattern(trackName, trackName), ".wav", false),
                                 project.bounceBitDepth, project.sampleRate);
    return {};
}

bool BounceTrackRangeCommand::needsInsertCapture(TrackId trackId, TrackBounceTarget target) {
    return std::ranges::any_of(trackBounceSources(trackId, target), trackNeedsInsertCapture);
}

void BounceTrackRangeCommand::bounceInPlace() {
    auto& clipManager = ClipManager::getInstance();
    const auto* track = TrackManager::getInstance().getTrack(trackId_);
    if (track == nullptr || !rendered_.existsAsFile())
        return;

    clearBeatRange(range_.startBeats, range_.endBeats, {trackId_}, resolveTimelineBpm(0.0));
    newClipId_ = clipManager.createRenderedAudioClip(
        trackId_, range_.startBeats, range_.endBeats - range_.startBeats,
        rendered_.getFullPathName(),
        renderedBpm(range_.startBeats, range_.endBeats, currentTempoMap()));
    if (auto* clip = clipManager.getClip(newClipId_)) {
        clip->name = track->name;
        clip->colour = track->colour;
    }
    clipManager.forceNotifyClipsChanged();
}

void BounceTrackRangeCommand::bounceToNewTrack() {
    auto& trackManager = TrackManager::getInstance();
    const auto* source = trackManager.getTrack(trackId_);
    if (source == nullptr || !rendered_.existsAsFile())
        return;
    const auto sourceName = source->name;
    const auto sourceColour = source->colour;

    const auto newTrackId = trackManager.createTrack(sourceName + " (bounced)", TrackType::Media);
    if (newTrackId == INVALID_TRACK_ID)
        return;
    if (const int sourceIndex = trackManager.getTrackIndex(trackId_); sourceIndex >= 0)
        trackManager.moveTrack(newTrackId, sourceIndex + 1);

    auto& clipManager = ClipManager::getInstance();
    newClipId_ = clipManager.createRenderedAudioClip(
        newTrackId, range_.startBeats, range_.endBeats - range_.startBeats,
        rendered_.getFullPathName(),
        renderedBpm(range_.startBeats, range_.endBeats, currentTempoMap()));
    if (auto* clip = clipManager.getClip(newClipId_)) {
        clip->name = sourceName;
        clip->colour = sourceColour;
    }
    clipManager.forceNotifyClipsChanged();
    made_ = TrackRestore{newTrackId, collectTrackSubtree(newTrackId), {}};
}

void BounceTrackRangeCommand::execute() {
    // A redo puts back what the first run made, ids included.
    if (target_ == TrackBounceTarget::NewTrack) {
        if (made_)
            restoreTracks(*made_);
        else
            bounceToNewTrack();
        return;
    }
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchTracks({trackId_});
    states_.captureBefore();
    bounceInPlace();
    states_.captureAfter();
}

void BounceTrackRangeCommand::undo() {
    // The rendered file stays: a redo or a copy that applied the step plays it.
    if (target_ == TrackBounceTarget::NewTrack) {
        if (made_)
            TrackManager::getInstance().deleteTrack(made_->rootId);
        return;
    }
    states_.restoreBefore();
}

std::optional<EditForm> BounceTrackRangeCommand::editForm() const {
    if (target_ == TrackBounceTarget::InPlace)
        return states_.formWithSources();
    if (!made_)
        return EditForm{};
    EditForm form;
    if (auto pooled = sourcesRestoreOperation(made_->tracks.front().clips))
        form.forward.push_back(std::move(*pooled));
    form.append(trackCreationForm(*made_));
    return form;
}

juce::String bounceTracksInApp(const std::vector<TrackId>& trackIds, const BounceRange& range,
                               TrackBounceTarget target, AudioEngine* engine) {
    if (engine == nullptr || !engine->hasActiveEdit())
        return "Bouncing needs the audio engine.";

    struct Rendered {
        TrackId trackId;
        juce::File file;
    };
    std::vector<Rendered> rendered;
    juce::String firstRefusal;
    bool cancelled = false;
    {
        // Stopped before a capture pass or render, and resumed once every one is done.
        PlaybackResumeScope playbackScope(*engine);
        const auto* tempoMap = currentTempoMap();
        const auto& project = ProjectManager::getInstance().getCurrentProjectInfo();
        int index = 0;
        for (const auto trackId : trackIds) {
            ++index;
            OfflineRenderRequest request;
            if (auto why = BounceTrackRangeCommand::fillRender(request, trackId, range, target);
                why.isNotEmpty()) {
                if (firstRefusal.isEmpty())
                    firstRefusal = why;
                continue;
            }

            InsertCaptureScope captureScope;
            if (BounceTrackRangeCommand::needsInsertCapture(trackId, target)) {
                if (!runInsertCapturePass(
                        *engine, timelineSecondsForBeat(range.startBeats, tempoMap),
                        timelineSecondsForBeat(range.endBeats, tempoMap), project.sampleRate)) {
                    auto* service = engine->getInsertRenderCapture();
                    cancelled = service == nullptr ||
                                service->getLastPassError() == InsertRenderCapture::PassError::None;
                    if (!cancelled && firstRefusal.isEmpty())
                        firstRefusal =
                            "Bounce failed: couldn't capture the external insert return.";
                    break;
                }
                captureScope.service = engine->getInsertRenderCapture();
            }

            const auto* track = TrackManager::getInstance().getTrack(trackId);
            auto title = (target == TrackBounceTarget::InPlace ? "Bouncing In Place: "
                                                               : "Bouncing To New Track: ") +
                         (track != nullptr ? track->name : juce::String());
            if (trackIds.size() > 1)
                title << " (" << index << " of " << static_cast<int>(trackIds.size()) << ")";
            auto session = engine->createOfflineRenderSession(false);
            RenderProgressWindow progress(title, session ? session->createTask(request) : nullptr);
            const bool finished = progress.runThread();
            if (!finished || !progress.wasSuccessful()) {
                request.destination.deleteFile();
                cancelled = !finished;
                if (finished && firstRefusal.isEmpty())
                    firstRefusal = "Bounce failed: couldn't write the audio file "
                                   "(the disk may be full or unwritable):\n" +
                                   request.destination.getFullPathName();
                if (cancelled)
                    break;
                continue;
            }
            rendered.push_back({trackId, request.destination});
        }
    }

    // A cancel keeps nothing, so one undo never holds half a selection.
    if (cancelled) {
        for (const auto& [trackId, file] : rendered)
            file.deleteFile();
        return {};
    }

    auto& undo = UndoManager::getInstance();
    undo.beginCompoundOperation(target == TrackBounceTarget::InPlace ? "Bounce In Place"
                                                                     : "Bounce To New Track");
    for (const auto& [trackId, file] : rendered)
        undo.executeCommand(
            std::make_unique<BounceTrackRangeCommand>(trackId, range, target, file));
    undo.endCompoundOperation();
    return firstRefusal;
}

// ============================================================================
// FlattenMidiClipCommand
// ============================================================================

FlattenMidiClipCommand::FlattenMidiClipCommand(ClipId clipId) : clipId_(clipId) {}

void FlattenMidiClipCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    states_.watchClip(clipId_);
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> FlattenMidiClipCommand::editForm() const {
    return states_.form();
}

void FlattenMidiClipCommand::run() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    beforeSnapshot_ = *clip;
    // Unrolling rewrites shared content, so a ghost cannot stay in its link
    // group: the notify below would propagate the flattened note list over
    // every sibling's windowed loop. Mirror the split detach semantics.
    clipManager.makeClipUnique(clipId_);
    ClipOperations::flattenMidiClip(*clip);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void FlattenMidiClipCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip)
        return;

    *clip = beforeSnapshot_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = false;
}

// ============================================================================
// FlattenClipStackCommand
// ============================================================================

namespace {

/// Timeline beat a note sits at, for a clip whose loops have been unrolled and
/// whose offsets are therefore zero.
double noteTimelineBeat(const ClipInfo& flattened, const MidiNote& note) {
    return flattened.placement.startBeat + note.startBeat;
}

bool playsAt(const AudibleSpan& span, double timelineBeat) {
    constexpr double tolBeats = 1e-6;
    if (!span.audible)
        return false;
    if (timelineBeat < span.startBeat - tolBeats || timelineBeat >= span.endBeat() - tolBeats)
        return false;
    const auto silencedHere = [timelineBeat](const auto& hole) {
        return timelineBeat >= hole.start.value - tolBeats &&
               timelineBeat < hole.end.value - tolBeats;
    };

    return std::ranges::none_of(span.silenced, silencedHere);
}

}  // namespace

FlattenClipStackCommand::FlattenClipStackCommand(ClipId anchorClipId) : anchorId_(anchorClipId) {}

std::vector<ClipId> FlattenClipStackCommand::collectStack(ClipId anchorClipId) {
    auto& clipManager = ClipManager::getInstance();
    const auto* anchor = clipManager.getClip(anchorClipId);
    if (anchor == nullptr || anchor->view != ClipView::Arrangement || !anchor->isMidi())
        return {};

    std::vector<ClipInfo> lane;
    for (ClipId id : clipManager.getClipsOnTrack(anchor->trackId, ClipView::Arrangement)) {
        if (const auto* clip = clipManager.getClip(id))
            lane.push_back(*clip);
    }

    auto overlaps = [](const ClipInfo& a, const ClipInfo& b) {
        const double aEnd = a.placement.startBeat + a.placement.lengthBeats;
        const double bEnd = b.placement.startBeat + b.placement.lengthBeats;
        return a.placement.startBeat < bEnd && b.placement.startBeat < aEnd;
    };

    // Grow the group until it stops picking up new clips: A over B over C
    // flattens as one stack even when A and C never touch.
    std::vector<ClipId> stack{anchorClipId};
    bool grew = true;
    while (grew) {
        grew = false;
        for (const auto& candidate : lane) {
            if (std::find(stack.begin(), stack.end(), candidate.id) != stack.end())
                continue;
            for (ClipId inStack : stack) {
                const auto* member = clipManager.getClip(inStack);
                if (member == nullptr || !overlaps(*member, candidate))
                    continue;
                // An audio clip in the stack cannot be merged into notes.
                if (!candidate.isMidi())
                    return {};
                stack.push_back(candidate.id);
                grew = true;
                break;
            }
        }
    }

    return stack.size() > 1 ? stack : std::vector<ClipId>{};
}

void FlattenClipStackCommand::execute() {
    // A redo puts back what the first run made, so later steps find the ids they named.
    if (states_.hasAfter()) {
        states_.restoreAfter();
        return;
    }
    if (const auto* anchor = ClipManager::getInstance().getClip(anchorId_))
        states_.watchTrack(anchor->trackId);
    states_.captureBefore();
    run();
    states_.captureAfter();
}

std::optional<EditForm> FlattenClipStackCommand::editForm() const {
    return states_.form();
}

void FlattenClipStackCommand::run() {
    auto& clipManager = ClipManager::getInstance();

    const auto stack = collectStack(anchorId_);
    if (stack.size() < 2)
        return;

    const auto* anchor = clipManager.getClip(anchorId_);
    if (anchor == nullptr)
        return;
    const TrackId trackId = anchor->trackId;

    if (!executed_)
        arrangementSnapshot_ = clipManager.getArrangementClips();

    std::vector<ClipInfo> lane;
    for (ClipId id : clipManager.getClipsOnTrack(trackId, ClipView::Arrangement)) {
        if (const auto* clip = clipManager.getClip(id))
            lane.push_back(*clip);
    }
    const auto spans = computeAudibleSpans(lane);

    // Bottom to top, so notes land in the order they are stacked.
    std::vector<ClipInfo> members;
    for (ClipId id : stack) {
        if (const auto* clip = clipManager.getClip(id))
            members.push_back(*clip);
    }
    std::sort(members.begin(), members.end(), [](const ClipInfo& a, const ClipInfo& b) {
        if (a.stackOrder != b.stackOrder)
            return a.stackOrder < b.stackOrder;
        return a.id < b.id;
    });

    double mergedStart = std::numeric_limits<double>::max();
    double mergedEnd = std::numeric_limits<double>::lowest();
    for (const auto& member : members) {
        mergedStart = std::min(mergedStart, member.placement.startBeat);
        mergedEnd = std::max(mergedEnd, member.placement.startBeat + member.placement.lengthBeats);
    }
    if (!(mergedEnd > mergedStart))
        return;

    std::vector<MidiNote> mergedNotes;
    std::vector<MidiCCData> mergedCC;
    std::vector<MidiPitchBendData> mergedPitchBend;
    std::vector<MidiChannelPressureData> mergedChannelPressure;
    std::vector<MidiPolyAftertouchData> mergedPolyAftertouch;
    std::vector<MidiProgramChangeData> mergedProgramChanges;
    ExtensionLanes mergedExtensionLanes;

    for (const auto& member : members) {
        // Unroll first: what a looped clip plays is its expanded note list, and
        // that is what has to end up in the merged clip.
        ClipInfo flattened = member;
        ClipOperations::flattenMidiClip(flattened);

        const auto spanIt = spans.find(member.id);
        if (spanIt == spans.end())
            continue;
        const auto& span = spanIt->second;

        for (const auto& note : flattened.midiNotes) {
            const double timelineBeat = noteTimelineBeat(flattened, note);
            if (!playsAt(span, timelineBeat))
                continue;
            MidiNote moved = note;
            moved.startBeat = timelineBeat - mergedStart;
            mergedNotes.push_back(moved);
        }
        for (const auto& cc : flattened.midiCCData) {
            const double timelineBeat = flattened.placement.startBeat + cc.beatPosition;
            if (!playsAt(span, timelineBeat))
                continue;
            MidiCCData moved = cc;
            moved.beatPosition = timelineBeat - mergedStart;
            mergedCC.push_back(moved);
        }
        for (const auto& pb : flattened.midiPitchBendData) {
            const double timelineBeat = flattened.placement.startBeat + pb.beatPosition;
            if (!playsAt(span, timelineBeat))
                continue;
            MidiPitchBendData moved = pb;
            moved.beatPosition = timelineBeat - mergedStart;
            mergedPitchBend.push_back(moved);
        }
        for (const auto& pressure : flattened.midiChannelPressureData) {
            const double timelineBeat = flattened.placement.startBeat + pressure.beatPosition;
            if (!playsAt(span, timelineBeat))
                continue;
            auto moved = pressure;
            moved.beatPosition = timelineBeat - mergedStart;
            mergedChannelPressure.push_back(moved);
        }
        for (const auto& pressure : flattened.midiPolyAftertouchData) {
            const double timelineBeat = flattened.placement.startBeat + pressure.beatPosition;
            if (!playsAt(span, timelineBeat))
                continue;
            auto moved = pressure;
            moved.beatPosition = timelineBeat - mergedStart;
            mergedPolyAftertouch.push_back(moved);
        }
        for (const auto& change : flattened.midiProgramChangeData) {
            const double timelineBeat = flattened.placement.startBeat + change.beatPosition;
            if (!playsAt(span, timelineBeat))
                continue;
            auto moved = change;
            moved.beatPosition = timelineBeat - mergedStart;
            mergedProgramChanges.push_back(moved);
        }
        for (const auto& [id, events] : flattened.extensionLanes)
            for (const auto& event : events) {
                const double timelineBeat = flattened.placement.startBeat + event.beatPosition;
                if (!playsAt(span, timelineBeat))
                    continue;
                auto moved = event;
                moved.beatPosition = timelineBeat - mergedStart;
                mergedExtensionLanes[id].push_back(std::move(moved));
            }
    }

    std::sort(mergedNotes.begin(), mergedNotes.end(),
              [](const MidiNote& a, const MidiNote& b) { return a.startBeat < b.startBeat; });

    // The clip the user acted on survives and keeps its name and colour; the
    // rest of the stack is folded into it.
    clipManager.makeClipUnique(anchorId_);
    for (ClipId id : stack) {
        if (id != anchorId_)
            clipManager.deleteClip(id);
    }

    auto* target = clipManager.getClip(anchorId_);
    if (target == nullptr)
        return;

    const double bpm = ProjectManager::getInstance().getCurrentProjectInfo().tempo;
    target->midiNotes = std::move(mergedNotes);
    target->midiCCData = std::move(mergedCC);
    target->midiPitchBendData = std::move(mergedPitchBend);
    target->midiChannelPressureData = std::move(mergedChannelPressure);
    target->midiPolyAftertouchData = std::move(mergedPolyAftertouch);
    target->midiProgramChangeData = std::move(mergedProgramChanges);
    for (auto& [id, events] : mergedExtensionLanes)
        std::ranges::stable_sort(events, {}, &ExtensionLaneEvent::beatPosition);
    target->extensionLanes = std::move(mergedExtensionLanes);
    // The members numbered their events apart, so the merged set repeats ids.
    target->ensureMidiEventIds();
    MidiClipEdit::clear(*target);
    ClipOperations::setBeatPlacement(*target, mergedStart, mergedEnd - mergedStart,
                                     isValidBpm(bpm) ? bpm : 120.0);

    clipManager.forceNotifyClipsChanged();
    executed_ = true;
}

void FlattenClipStackCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();

    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }
    for (const auto& clip : arrangementSnapshot_) {
        clipManager.restoreClip(clip);
    }

    clipManager.forceNotifyClipsChanged();
    executed_ = false;
}

// ============================================================================
// RecordSessionToArrangementCommand
// ============================================================================

RecordSessionToArrangementCommand::RecordSessionToArrangementCommand(
    const std::vector<ClipInfo>& preRecordSnapshot)
    : preRecordSnapshot_(preRecordSnapshot) {}

void RecordSessionToArrangementCommand::execute() {
    auto& clipManager = ClipManager::getInstance();

    if (!snapshotCaptured_) {
        // First execution: the arrangement already contains the recorded clips.
        // Just capture the current state for redo.
        postRecordSnapshot_ = clipManager.getArrangementClips();
        snapshotCaptured_ = true;
    } else {
        // Redo: restore post-recording state
        auto currentClips = clipManager.getArrangementClips();
        for (const auto& clip : currentClips) {
            clipManager.deleteClip(clip.id);
        }
        for (const auto& clip : postRecordSnapshot_) {
            clipManager.restoreClip(clip);
        }
        clipManager.forceNotifyClipsChanged();
    }
}

void RecordSessionToArrangementCommand::undo() {
    auto& clipManager = ClipManager::getInstance();

    // Restore arrangement to pre-recording state
    auto currentClips = clipManager.getArrangementClips();
    for (const auto& clip : currentClips) {
        clipManager.deleteClip(clip.id);
    }
    for (const auto& clip : preRecordSnapshot_) {
        clipManager.restoreClip(clip);
    }
    clipManager.forceNotifyClipsChanged();
}

// ============================================================================
// RecordTakeCommand
// ============================================================================

RecordTakeCommand::RecordTakeCommand(TrackId trackId, ClipView view, std::vector<ClipInfo> before)
    : trackId_(trackId), view_(view), before_(std::move(before)) {}

std::vector<ClipInfo> RecordTakeCommand::snapshot(TrackId trackId, ClipView view) {
    auto& clipManager = ClipManager::getInstance();
    std::vector<ClipInfo> clips;
    for (const auto clipId : clipManager.getClipsOnTrack(trackId, view))
        if (const auto* clip = clipManager.getClip(clipId))
            clips.push_back(*clip);
    return clips;
}

void RecordTakeCommand::execute() {
    // The take is already on the track the first time; only a redo puts it back.
    if (!executed_) {
        after_ = snapshot(trackId_, view_);
        executed_ = true;
        return;
    }
    replaceWith(after_);
}

void RecordTakeCommand::undo() {
    replaceWith(before_);
}

void RecordTakeCommand::replaceWith(const std::vector<ClipInfo>& clips) {
    auto& clipManager = ClipManager::getInstance();
    for (const auto clipId : clipManager.getClipsOnTrack(trackId_, view_))
        clipManager.deleteClip(clipId);
    for (const auto& clip : clips)
        clipManager.restoreClip(clip);
    clipManager.forceNotifyClipsChanged();
}

// ============================================================================
// Slice Utilities
// ============================================================================

void sliceClipAtBeats(ClipId clipId, const std::vector<double>& splitBeats, double tempo) {
    if (splitBeats.empty())
        return;

    auto& undoManager = UndoManager::getInstance();
    undoManager.beginCompoundOperation("Slice Clip");

    ClipId currentClipId = clipId;
    const double bpm = resolveTimelineBpm(tempo);

    for (double splitBeat : splitBeats) {
        auto cmd = std::make_unique<SplitClipCommand>(currentClipId, BeatPosition{splitBeat}, bpm);
        auto* cmdPtr = cmd.get();
        undoManager.executeCommand(std::move(cmd));
        currentClipId = cmdPtr->getRightClipId();
        if (currentClipId == INVALID_CLIP_ID)
            break;
    }

    undoManager.endCompoundOperation();
}

void sliceClipAtWarpMarkers(ClipId clipId, double tempo) {
    auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip || !clip->isAudio())
        return;

    auto markers = getClipWarpMarkers(clipId);
    if (markers.size() <= 2)
        return;  // Only boundary markers

    // Splits map source offsets linearly, which warp markers do not; with warp off
    // each marker's sourceTime converts to a linear timeline beat.
    if (auto* warpEvent = clip->primaryEvent()) {
        warpEvent->warpEnabled = false;
        warpEvent->warpMarkers.clear();
    }

    const double bpm = resolveTimelineBpm(tempo);
    const double clipStart = clip->placement.startBeat;
    const double clipEnd = clip->placement.endBeat();
    const auto& event = magda::audioEventRef(*clip);
    const auto* tempoMap = ClipManager::getInstance().tempoMap();

    std::vector<double> splitBeats;
    splitBeats.reserve(markers.size());

    // Skip first and last markers (boundary markers at 0 and file end).
    for (size_t i = 1; i + 1 < markers.size(); ++i) {
        const double splitBeat = ClipOperations::unloopedTimelineBeat(
            *clip, event, markers[i].sourceTime, bpm, tempoMap);
        if (splitBeat > clipStart && splitBeat < clipEnd) {
            splitBeats.push_back(splitBeat);
        }
    }

    std::sort(splitBeats.begin(), splitBeats.end());
    splitBeats.erase(std::unique(splitBeats.begin(), splitBeats.end()), splitBeats.end());

    sliceClipAtBeats(clipId, splitBeats, tempo);
}

void sliceClipAtGrid(ClipId clipId, double gridBeats, double tempo) {
    if (gridBeats <= 0.0)
        return;

    auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip)
        return;

    // Disable warp before splitting if enabled
    if (auto* warpEvent = clip->primaryEvent(); warpEvent != nullptr && warpEvent->warpEnabled) {
        warpEvent->warpEnabled = false;
        warpEvent->warpMarkers.clear();
    }

    const double clipStart = clip->placement.startBeat;
    const double clipEnd = clip->placement.endBeat();

    // Each line is a multiple of the grid, not a running sum, so none drifts off it.
    std::vector<double> splitBeats;
    for (double k = std::ceil(clipStart / gridBeats);; k += 1.0) {
        const double beat = k * gridBeats;
        if (beat >= clipEnd)
            break;
        if (beat > clipStart)
            splitBeats.push_back(beat);
    }

    sliceClipAtBeats(clipId, splitBeats, tempo);
}

namespace {

void prepareDrumGridAdsrMacros(DeviceInfo& drumGridDevice) {
    static constexpr std::array<const char*, 4> kMacroNames = {"Attack", "Decay", "Sustain",
                                                               "Release"};
    static constexpr std::array<float, 4> kMacroValues = {0.0f, 0.1f, 1.0f, 0.1f};
    if (static_cast<int>(drumGridDevice.macros.size()) < static_cast<int>(kMacroNames.size()))
        drumGridDevice.macros = createDefaultMacros();

    for (int i = 0; i < static_cast<int>(kMacroNames.size()); ++i) {
        auto& macro = drumGridDevice.macros[static_cast<size_t>(i)];
        macro.name = kMacroNames[static_cast<size_t>(i)];
        macro.value = kMacroValues[static_cast<size_t>(i)];
        macro.links.clear();
    }
}

/// A pad device's own address in the model: `PadRack(grid) > PadChain(pad) >
/// Device`, rooted at the track whatever the grid is nested in.
ChainNodePath padDevicePath(TrackId trackId, DeviceId gridDeviceId, ChainId padChainId,
                            DeviceId padDeviceId) {
    return ChainNodePath::padChain(trackId, gridDeviceId, padChainId).withDevice(padDeviceId);
}

/// Flatten the pad sampler's envelope so the DrumGrid ADSR macros, which are
/// added next, are the only thing shaping it.
///
/// On the MODEL, which owns a device's parameters and projects them onto the
/// plugin (#2317). Written onto the plugin instead, the flattened envelope was
/// gone at the next rebuild while the macros shaping it stayed (#2379).
void zeroSamplerAdsrBase(const ChainNodePath& samplerPath,
                         const daw::audio::MagdaSamplerPlugin& sampler) {
    using Sampler = daw::audio::MagdaSamplerPlugin;
    auto& trackManager = TrackManager::getInstance();
    const auto lowest = [&sampler](int index) { return sampler.parameterInfo(index).minValue; };

    trackManager.setDeviceParameterValue(samplerPath, Sampler::kAttack, lowest(Sampler::kAttack));
    trackManager.setDeviceParameterValue(samplerPath, Sampler::kDecay, lowest(Sampler::kDecay));
    trackManager.setDeviceParameterValue(samplerPath, Sampler::kSustain, 0.0f);
    trackManager.setDeviceParameterValue(samplerPath, Sampler::kRelease, lowest(Sampler::kRelease));
}

void linkAssignedDrumGridSamplerAdsrMacros(DeviceInfo& drumGridDevice, TrackId trackId) {
    prepareDrumGridAdsrMacros(drumGridDevice);
    if (!drumGridDevice.pads)
        return;
    using Sampler = daw::audio::MagdaSamplerPlugin;
    const Sampler sampler;
    constexpr std::array<int, 4> indices = {Sampler::kAttack, Sampler::kDecay, Sampler::kSustain,
                                            Sampler::kRelease};
    for (const auto& pad : drumGridDevice.pads->chains) {
        const auto devices = pad.getDevices();
        if (devices.empty() || !devices.front()->pluginId.equalsIgnoreCase(Sampler::xmlTypeName))
            continue;
        const auto path = padDevicePath(trackId, drumGridDevice.id, pad.id, devices.front()->id);
        zeroSamplerAdsrBase(path, sampler);
        for (size_t i = 0; i < indices.size(); ++i) {
            MacroLink link;
            link.target = ControlTarget::pluginParam(path, indices[i]);
            link.amount = 1.0f;
            link.bipolar = false;
            drumGridDevice.macros[i].links.push_back(link);
        }
    }
}

/**
 * Core helper: given pre-computed slice regions, create a DrumGrid
 * track, load each region to a pad, and write a MIDI clip.
 */
void buildDrumGridFromSlices(const std::vector<DrumGridSlice>& slices, const ClipInfo& clip,
                             const juce::File& audioFile) {
    if (slices.empty())
        return;

    int numSlices = static_cast<int>(slices.size());
    numSlices = std::min(numSlices, kPadCount);

    // Read before any edit: creating tracks and clips can move the clip's storage.
    const auto placement = clip.placement;

    // Create Instrument track with DrumGridPlugin
    auto& trackManager = TrackManager::getInstance();
    juce::String clipName =
        clip.name.isNotEmpty() ? clip.name : audioFile.getFileNameWithoutExtension();
    TrackId newTrackId = trackManager.createTrack("Drum Grid - " + clipName, TrackType::Media);
    if (newTrackId == INVALID_TRACK_ID)
        return;

    DeviceInfo dgDevice;
    dgDevice.name = "Drum Grid";
    dgDevice.pluginId = "drumgrid";
    dgDevice.format = PluginFormat::Internal;
    dgDevice.isInstrument = true;
    dgDevice.padPage = 0;  // The slices fill the pads from C0, so open where they start.
    dgDevice.selectedPad = 0;
    DeviceId drumGridDeviceId = trackManager.addDeviceToTrack(newTrackId, dgDevice);
    if (drumGridDeviceId == INVALID_DEVICE_ID)
        return;

    const auto gridPath = ChainNodePath::topLevelDevice(newTrackId, drumGridDeviceId);
    // Load samples to pads and set region boundaries. Both go into the MODEL
    // and the plugin follows by sync: the markers are what makes a slice a
    // slice, and written onto the plugin they would be gone at the next
    // rebuild, leaving sixteen pads playing the whole file (#2379).
    for (int i = 0; i < numSlices; ++i) {
        const auto& slice = slices[static_cast<size_t>(i)];
        const auto samplerDeviceId = trackManager.setPadDevice(
            gridPath, i, padSamplerDevice(audioFile.getFullPathName(), kPadRootNote));

        const auto* pad = trackManager.getPad(gridPath, i);
        if (samplerDeviceId == INVALID_DEVICE_ID || pad == nullptr)
            continue;

        const auto samplerPath =
            padDevicePath(newTrackId, drumGridDeviceId, pad->id, samplerDeviceId);
        trackManager.setDeviceParameterValue(samplerPath,
                                             daw::audio::MagdaSamplerPlugin::kSampleStart,
                                             static_cast<float>(slice.sourceStart));
        trackManager.setDeviceParameterValue(samplerPath,
                                             daw::audio::MagdaSamplerPlugin::kSampleEnd,
                                             static_cast<float>(slice.sourceEnd));
    }

    // Looked up after the pads: a pointer taken before them dangled by here.
    auto* drumGridDevice = trackManager.getDevice(newTrackId, drumGridDeviceId);
    if (drumGridDevice == nullptr)
        return;
    linkAssignedDrumGridSamplerAdsrMacros(*drumGridDevice, newTrackId);
    trackManager.notifyTrackDevicesChanged(newTrackId);

    // Create MIDI clip with notes triggering each pad
    auto& clipManager = ClipManager::getInstance();
    ClipId midiClipId =
        clipManager.createMidiClipBeats(newTrackId, placement.startBeat, placement.lengthBeats);
    if (midiClipId == INVALID_CLIP_ID)
        return;

    for (int i = 0; i < numSlices; ++i) {
        const auto& slice = slices[static_cast<size_t>(i)];
        const double noteStartBeat = std::max(slice.clipBeat, 0.0);
        const double nextBeat = (i + 1 < numSlices) ? slices[static_cast<size_t>(i) + 1].clipBeat
                                                    : placement.lengthBeats;
        double noteLengthBeats = nextBeat - slice.clipBeat;

        if (noteLengthBeats <= 0.0)
            noteLengthBeats = 0.01;

        MidiNote note;
        note.noteNumber = kPadBaseNote + i;
        note.velocity = 100;
        note.startBeat = noteStartBeat;
        note.lengthBeats = noteLengthBeats;
        clipManager.addMidiNote(midiClipId, note);
    }

    clipManager.forceNotifyClipsChanged();
}

}  // namespace

namespace {

/// Under one sample at any rate: a slice this short holds no audio (#3654).
constexpr double kMinSliceSeconds = 1.0e-6;

}  // namespace

std::vector<DrumGridSlice> drumGridSlicesAtMarkers(const ClipInfo& clip,
                                                   const std::vector<WarpMarker>& markers,
                                                   double bpm) {
    if (!clip.isAudio() || markers.size() <= 2 || !isValidBpm(bpm))
        return {};

    std::vector<double> boundaries;
    boundaries.reserve(markers.size());
    for (const auto& marker : markers)
        boundaries.push_back(marker.sourceTime);
    std::sort(boundaries.begin(), boundaries.end());

    // Through the clip's warp: a warped clip reads its source at no single rate.
    const auto sourceMap =
        ClipSourceMap::of(clip, bpm, magda::audioEventRef(clip).sourceSampleRate());
    if (!sourceMap)
        return {};
    constexpr int kSteps = 4096;
    const double lengthBeats = clip.placement.endBeat() - clip.placement.startBeat;

    // Cut to what the clip plays: a region outside it would load a pad with nothing heard.
    double playedStart = std::numeric_limits<double>::infinity();
    double playedEnd = -std::numeric_limits<double>::infinity();
    for (int i = 0; i <= kSteps; ++i) {
        const double source = sourceMap->sourceSecondsAt(lengthBeats * i / kSteps);
        playedStart = std::min(playedStart, source);
        playedEnd = std::max(playedEnd, source);
    }

    std::vector<DrumGridSlice> slices;
    for (size_t i = 0; i + 1 < boundaries.size(); ++i) {
        const double start = std::max(boundaries[i], playedStart);
        const double end = std::min(boundaries[i + 1], playedEnd);
        if (end - start <= kMinSliceSeconds)
            continue;
        const auto beats = sourceMap->clipBeatsOf(start, 0.0, lengthBeats, kSteps);
        const double beat = beats.empty() ? 0.0 : beats.front();
        slices.push_back({start, end, beat});
    }

    return slices;
}

std::vector<DrumGridSlice> drumGridSlicesAtGrid(const ClipInfo& clip, double gridBeats,
                                                double bpm) {
    if (!clip.isAudio() || gridBeats <= 0.0 || !isValidBpm(bpm))
        return {};

    const auto sourceMap =
        ClipSourceMap::of(clip, bpm, magda::audioEventRef(clip).sourceSampleRate());
    if (!sourceMap)
        return {};
    const double startBeat = clip.placement.startBeat;
    const double lengthBeats = clip.placement.endBeat() - startBeat;

    // Multiples of the grid, as sliceClipAtGrid cuts; a line a rounding error from
    // either end would cut a slice of no length.
    const double tolerance = gridBeats * 1.0e-6;
    std::vector<double> beats{0.0};
    for (double k = std::ceil(startBeat / gridBeats);; k += 1.0) {
        const double beat = (k * gridBeats) - startBeat;
        if (beat >= lengthBeats - tolerance)
            break;
        if (beat > tolerance)
            beats.push_back(beat);
    }
    beats.push_back(lengthBeats);

    // Through the clip's warp; a slice ending on a loop's wrap reads up to the wrap.
    std::vector<DrumGridSlice> slices;
    for (size_t i = 0; i + 1 < beats.size(); ++i) {
        const double start = sourceMap->sourceSecondsAt(beats[i]);
        double end = sourceMap->sourceSecondsAt(beats[i + 1]);
        if (end <= start)
            end = sourceMap->sourceSecondsAt(beats[i + 1] - tolerance);
        slices.push_back({start, end, beats[i]});
    }
    return slices;
}

void sliceWarpMarkersToDrumGrid(ClipId clipId, double tempo) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip || !clip->isAudio() || magda::audioEventRef(*clip).sourceFilePath().isEmpty())
        return;

    juce::File audioFile(magda::audioEventRef(*clip).sourceFilePath());
    if (!audioFile.existsAsFile())
        return;

    buildDrumGridFromSlices(
        drumGridSlicesAtMarkers(*clip, getClipWarpMarkers(clipId), resolveTimelineBpm(tempo)),
        *clip, audioFile);
}

void sliceAtGridToDrumGrid(ClipId clipId, double gridBeats, double tempo) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip || !clip->isAudio() || magda::audioEventRef(*clip).sourceFilePath().isEmpty())
        return;

    juce::File audioFile(magda::audioEventRef(*clip).sourceFilePath());
    if (!audioFile.existsAsFile())
        return;

    buildDrumGridFromSlices(drumGridSlicesAtGrid(*clip, gridBeats, resolveTimelineBpm(tempo)),
                            *clip, audioFile);
}

}  // namespace magda
