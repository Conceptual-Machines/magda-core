// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "../core/ClipInfo.hpp"
#include "../core/ClipStateCapture.hpp"
#include "../core/TrackManager.hpp"
#include "../core/UndoManager.hpp"
#include "session_api.hpp"

namespace magda::remote {

/** @brief One chord of a progression, with its voicing, in song beats. */
struct ProgressionChord {
    double startBeat = 0.0;
    double lengthBeats = 0.0;
    juce::String name;
    std::vector<MidiNote> notes;
};

/** @brief A scene edit, published as the scene list and session clips around it (#3542). */
class SessionSceneCommand final : public UndoableCommand {
  public:
    SessionSceneCommand(SessionApi& session, std::function<bool(SessionApi&)> action,
                        juce::String description);

    void execute() override;
    void undo() override;
    bool didMutate() const override {
        return mutated_;
    }
    juce::String getDescription() const override {
        return description_;
    }
    std::optional<EditForm> editForm() const override;

  private:
    SessionApi& session_;
    std::function<bool(SessionApi&)> action_;
    juce::String description_;
    SessionSceneState before_;
    SessionSceneState after_;
    bool captured_ = false;
    bool mutated_ = false;
};

/// The session.setScenes params that give @p state's scene list.
juce::var sessionScenesParams(const SessionSceneState& state);
/// Reads session.setScenes params; nullopt with @p error set when a scene does not decode.
std::optional<SessionSceneState> readSessionScenes(const juce::var& params, juce::String& error);

/** @brief A session clip's launch settings, published as the clip's states (#3542). */
class SessionClipLaunchSettingsCommand final : public UndoableCommand {
  public:
    SessionClipLaunchSettingsCommand(SessionApi& session, ClipId clipId,
                                     SessionClipLaunchSettings before,
                                     SessionClipLaunchSettings after);

    void execute() override;
    void undo() override;
    bool didMutate() const override {
        return mutated_;
    }
    juce::String getDescription() const override {
        return "Update Session Clip Settings";
    }
    std::optional<EditForm> editForm() const override {
        return states_.form();
    }

  private:
    SessionApi& session_;
    ClipId clipId_;
    SessionClipLaunchSettings before_;
    SessionClipLaunchSettings after_;
    ClipStateCapture states_;
    bool mutated_ = false;
};

/** @brief The chord track's clips replaced by one holding a progression. */
class ReplaceChordProgressionCommand final : public UndoableCommand {
  public:
    ReplaceChordProgressionCommand(std::vector<ProgressionChord> chords,
                                   std::shared_ptr<bool> completed);

    void execute() override;
    void undo() override;
    bool didMutate() const override {
        return mutated_;
    }
    juce::String getDescription() const override {
        return "Replace Chord Progression";
    }
    std::optional<EditForm> editForm() const override;

  private:
    std::vector<ProgressionChord> chords_;
    std::shared_ptr<bool> completed_;
    std::vector<ClipInfo> oldClips_;
    std::optional<ClipInfo> newClip_;
    TrackInfo trackSnapshot_;
    TrackRestorePosition trackPosition_;
    TrackId trackId_ = INVALID_TRACK_ID;
    bool createdTrack_ = false;
    bool materialised_ = false;
    bool mutated_ = false;
};

/** @brief A progression written as a new clip on the chord track, made if missing. */
class CreateChordProgressionCommand final : public UndoableCommand {
  public:
    CreateChordProgressionCommand(std::vector<ProgressionChord> chords, double startBeat,
                                  double lengthBeats, bool replaceExisting,
                                  std::shared_ptr<ClipId> createdClipId,
                                  std::shared_ptr<bool> completed);

    void execute() override;
    void undo() override;
    bool didMutate() const override {
        return mutated_;
    }
    juce::String getDescription() const override {
        return "Extract Chords to Chord Track";
    }
    std::optional<EditForm> editForm() const override;

  private:
    std::vector<ProgressionChord> chords_;
    double startBeat_ = 0.0;
    double lengthBeats_ = 0.0;
    bool replaceExisting_ = false;
    std::shared_ptr<ClipId> createdClipId_;
    std::shared_ptr<bool> completed_;
    std::vector<ClipInfo> replacedClips_;
    std::optional<ClipInfo> createdClip_;
    TrackInfo trackSnapshot_;
    TrackRestorePosition trackPosition_;
    TrackId trackId_ = INVALID_TRACK_ID;
    bool createdTrack_ = false;
    bool materialised_ = false;
    bool mutated_ = false;
};

}  // namespace magda::remote
