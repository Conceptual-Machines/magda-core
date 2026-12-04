// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_content_commands.hpp"

#include <utility>

#include "../core/ClipManager.hpp"
#include "../core/RestoreCommands.hpp"

namespace magda::remote {
namespace {

/// The chord track made forward and deleted back, then the clips replaced by @p made.
EditForm progressionForm(bool createdTrack, const TrackInfo& track,
                         const TrackRestorePosition& position, const std::vector<ClipInfo>& old,
                         const std::optional<ClipInfo>& made) {
    EditForm form;
    if (createdTrack)
        form = trackCreationForm(TrackRestore{track.id, {{track, position, {}}}, {}});
    std::vector<ClipInfo> after;
    if (made)
        after.push_back(*made);
    form.append(clipStatesForm(old, after));
    return form;
}

/// @p clip holding @p chords, each chord's notes in its own chord group.
ClipInfo populatedProgression(const ClipInfo& clip, const std::vector<ProgressionChord>& chords) {
    ClipInfo populated = clip;
    for (size_t i = 0; i < chords.size(); ++i) {
        const auto& chord = chords[i];
        const auto group = static_cast<int>(i + 1);
        populated.chordAnnotations.push_back(
            {chord.startBeat, chord.lengthBeats, chord.name, group});
        for (auto note : chord.notes) {
            note.chordGroup = group;
            populated.midiNotes.push_back(std::move(note));
        }
    }
    populated.nextChordGroupId = static_cast<int>(chords.size() + 1);
    populated.ensureMidiEventIds();
    return populated;
}

}  // namespace

// =============================================================================
// Session scenes
// =============================================================================

SessionSceneCommand::SessionSceneCommand(SessionApi& session,
                                         std::function<bool(SessionApi&)> action,
                                         juce::String description)
    : session_(session), action_(std::move(action)), description_(std::move(description)) {}

void SessionSceneCommand::execute() {
    if (captured_) {
        session_.restoreSceneState(after_);
        mutated_ = true;
        return;
    }
    before_ = session_.captureSceneState();
    mutated_ = action_(session_);
    if (mutated_)
        after_ = session_.captureSceneState();
    captured_ = true;
}

void SessionSceneCommand::undo() {
    if (mutated_)
        session_.restoreSceneState(before_);
}

std::optional<EditForm> SessionSceneCommand::editForm() const {
    if (!mutated_)
        return EditForm{};
    auto form =
        setterForm("session.setScenes", sessionScenesParams(after_), sessionScenesParams(before_));
    form.append(clipStatesForm(before_.clips, after_.clips));
    return form;
}

juce::var sessionScenesParams(const SessionSceneState& state) {
    juce::Array<juce::var> scenes;
    for (const auto& scene : state.scenes)
        scenes.add(editParams({{"id", scene.id},
                               {"name", scene.name},
                               {"colour", static_cast<juce::int64>(scene.colourArgb)}}));
    return editParams({{"scenes", scenes}, {"nextSceneId", state.nextSceneId}});
}

std::optional<SessionSceneState> readSessionScenes(const juce::var& params, juce::String& error) {
    SessionSceneState state;
    state.nextSceneId = static_cast<SceneId>(static_cast<int>(params["nextSceneId"]));
    for (const auto& item : *params["scenes"].getArray()) {
        ProjectScene scene;
        scene.id = static_cast<SceneId>(static_cast<int>(item["id"]));
        scene.name = item["name"].toString();
        scene.colourArgb = static_cast<std::uint32_t>(static_cast<juce::int64>(item["colour"]));
        if (scene.id == INVALID_SCENE_ID || scene.id >= state.nextSceneId) {
            error = "scene " + juce::String(scene.id) + " is not below nextSceneId";
            return std::nullopt;
        }
        state.scenes.push_back(std::move(scene));
    }
    return state;
}

// =============================================================================
// Session clip launch settings
// =============================================================================

SessionClipLaunchSettingsCommand::SessionClipLaunchSettingsCommand(SessionApi& session,
                                                                   ClipId clipId,
                                                                   SessionClipLaunchSettings before,
                                                                   SessionClipLaunchSettings after)
    : session_(session), clipId_(clipId), before_(before), after_(after), states_(clipId) {}

void SessionClipLaunchSettingsCommand::execute() {
    states_.captureBefore();
    mutated_ = session_.setClipLaunchSettings(clipId_, after_);
    states_.captureAfter();
}

void SessionClipLaunchSettingsCommand::undo() {
    session_.setClipLaunchSettings(clipId_, before_);
}

// =============================================================================
// Chord progressions
// =============================================================================

ReplaceChordProgressionCommand::ReplaceChordProgressionCommand(std::vector<ProgressionChord> chords,
                                                               std::shared_ptr<bool> completed)
    : chords_(std::move(chords)), completed_(std::move(completed)) {}

void ReplaceChordProgressionCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    auto& clips = ClipManager::getInstance();
    if (materialised_) {
        if (createdTrack_)
            tracks.restoreTrack(trackSnapshot_, trackPosition_);
        for (const auto& old : oldClips_)
            clips.deleteClip(old.id);
        if (newClip_)
            clips.restoreClip(*newClip_);
        mutated_ = true;
        *completed_ = true;
        return;
    }

    trackId_ = tracks.getChordTrackId();
    if (trackId_ == INVALID_TRACK_ID && !chords_.empty()) {
        trackId_ = tracks.ensureChordTrack();
        if (trackId_ == INVALID_TRACK_ID)
            return;
        createdTrack_ = true;
        trackSnapshot_ = *tracks.getTrack(trackId_);
        trackPosition_ = tracks.restorePositionOf(trackId_);
    }
    if (trackId_ == INVALID_TRACK_ID)
        return;

    for (const auto id : clips.getClipsOnTrack(trackId_)) {
        if (const auto* clip = clips.getClip(id))
            oldClips_.push_back(*clip);
    }
    for (const auto& old : oldClips_)
        clips.deleteClip(old.id);

    if (!chords_.empty()) {
        const auto& last = chords_.back();
        const auto endBeat = last.startBeat + last.lengthBeats;
        const auto id = clips.createMidiClipBeats(trackId_, 0.0, endBeat);
        if (const auto* clip = clips.getClip(id)) {
            auto populated = populatedProgression(*clip, chords_);
            clips.replaceClipState(populated);
            newClip_ = std::move(populated);
        } else {
            for (const auto& old : oldClips_)
                clips.restoreClip(old);
            if (createdTrack_)
                tracks.deleteTrack(trackId_);
            return;
        }
    }
    materialised_ = true;
    mutated_ = true;
    *completed_ = true;
}

void ReplaceChordProgressionCommand::undo() {
    auto& clips = ClipManager::getInstance();
    if (newClip_)
        clips.deleteClip(newClip_->id);
    for (const auto& old : oldClips_)
        clips.restoreClip(old);
    if (createdTrack_)
        TrackManager::getInstance().deleteTrack(trackId_);
    mutated_ = false;
}

std::optional<EditForm> ReplaceChordProgressionCommand::editForm() const {
    if (!materialised_)
        return EditForm{};
    return progressionForm(createdTrack_, trackSnapshot_, trackPosition_, oldClips_, newClip_);
}

CreateChordProgressionCommand::CreateChordProgressionCommand(std::vector<ProgressionChord> chords,
                                                             double startBeat, double lengthBeats,
                                                             bool replaceExisting,
                                                             std::shared_ptr<ClipId> createdClipId,
                                                             std::shared_ptr<bool> completed)
    : chords_(std::move(chords)),
      startBeat_(startBeat),
      lengthBeats_(lengthBeats),
      replaceExisting_(replaceExisting),
      createdClipId_(std::move(createdClipId)),
      completed_(std::move(completed)) {}

void CreateChordProgressionCommand::execute() {
    auto& tracks = TrackManager::getInstance();
    auto& clips = ClipManager::getInstance();
    ClipManager::BatchScope notificationBatch;
    if (materialised_) {
        if (createdTrack_)
            tracks.restoreTrack(trackSnapshot_, trackPosition_);
        for (const auto& old : replacedClips_)
            clips.deleteClip(old.id);
        clips.restoreClip(*createdClip_);
        mutated_ = true;
        *createdClipId_ = createdClip_->id;
        *completed_ = true;
        return;
    }

    trackId_ = tracks.getChordTrackId();
    if (trackId_ == INVALID_TRACK_ID) {
        trackId_ = tracks.ensureChordTrack();
        if (trackId_ == INVALID_TRACK_ID)
            return;
        createdTrack_ = true;
        trackSnapshot_ = *tracks.getTrack(trackId_);
        trackPosition_ = tracks.restorePositionOf(trackId_);
    }
    if (replaceExisting_) {
        for (const auto id : clips.getClipsOnTrack(trackId_))
            if (const auto* clip = clips.getClip(id))
                replacedClips_.push_back(*clip);
        for (const auto& old : replacedClips_)
            clips.deleteClip(old.id);
    }

    const auto id = clips.createMidiClipBeats(trackId_, startBeat_, lengthBeats_);
    const auto* clip = clips.getClip(id);
    if (clip == nullptr) {
        for (const auto& old : replacedClips_)
            clips.restoreClip(old);
        if (createdTrack_)
            tracks.deleteTrack(trackId_);
        return;
    }
    auto populated = populatedProgression(*clip, chords_);
    clips.replaceClipState(populated);
    createdClip_ = std::move(populated);
    *createdClipId_ = id;
    *completed_ = true;
    materialised_ = true;
    mutated_ = true;
}

void CreateChordProgressionCommand::undo() {
    auto& clips = ClipManager::getInstance();
    ClipManager::BatchScope notificationBatch;
    if (createdClip_)
        clips.deleteClip(createdClip_->id);
    for (const auto& old : replacedClips_)
        clips.restoreClip(old);
    if (createdTrack_)
        TrackManager::getInstance().deleteTrack(trackId_);
    mutated_ = false;
}

std::optional<EditForm> CreateChordProgressionCommand::editForm() const {
    if (!materialised_)
        return EditForm{};
    return progressionForm(createdTrack_, trackSnapshot_, trackPosition_, replacedClips_,
                           createdClip_);
}

}  // namespace magda::remote
