// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <utility>

#include "TrackLayoutCapture.hpp"
#include "TrackManager.hpp"
#include "UndoManager.hpp"

namespace magda {

/// A tracks.update form that sets @p field to @p after and back to @p before.
inline EditForm trackUpdateForm(TrackId trackId, const char* field, juce::var after,
                                juce::var before) {
    return setterForm("tracks.update", editParams({{"trackId", trackId}, {field, after}}),
                      editParams({{"trackId", trackId}, {field, before}}));
}

/// A master.update form that sets @p field to @p after and back to @p before (#3540).
inline EditForm masterUpdateForm(const char* field, juce::var after, juce::var before) {
    return setterForm("master.update", editParams({{field, after}}), editParams({{field, before}}));
}

inline const char* inputMonitorName(InputMonitorMode mode) {
    switch (mode) {
        case InputMonitorMode::In:
            return "in";
        case InputMonitorMode::Auto:
            return "auto";
        case InputMonitorMode::Off:
            break;
    }
    return "off";
}

/**
 * @brief Command for setting track volume (supports merging for slider drags)
 */
class SetTrackVolumeCommand : public UndoableCommand {
  public:
    SetTrackVolumeCommand(TrackId trackId, float newVolume)
        : trackId_(trackId), newVolume_(newVolume) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldVolume_ = track->volume;
    }

    void execute() override {
        TrackManager::getInstance().setTrackVolume(trackId_, newVolume_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackVolume(trackId_, oldVolume_);
    }
    juce::String getDescription() const override {
        return "Set Track Volume";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "volume", static_cast<double>(newVolume_),
                               static_cast<double>(oldVolume_));
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetTrackVolumeCommand*>(other))
            return o->trackId_ == trackId_;
        return false;
    }
    void mergeWith(const UndoableCommand* other) override {
        newVolume_ = static_cast<const SetTrackVolumeCommand*>(other)->newVolume_;
    }

  private:
    TrackId trackId_;
    float oldVolume_ = 1.0f, newVolume_;
};

/**
 * @brief Command for setting track pan (supports merging for slider drags)
 */
class SetTrackPanCommand : public UndoableCommand {
  public:
    SetTrackPanCommand(TrackId trackId, float newPan) : trackId_(trackId), newPan_(newPan) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldPan_ = track->pan;
    }
    SetTrackPanCommand(TrackId trackId, float oldPan, float newPan)
        : trackId_(trackId), oldPan_(oldPan), newPan_(newPan) {}

    void execute() override {
        TrackManager::getInstance().setTrackPan(trackId_, newPan_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackPan(trackId_, oldPan_);
    }
    juce::String getDescription() const override {
        return "Set Track Pan";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "pan", static_cast<double>(newPan_),
                               static_cast<double>(oldPan_));
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetTrackPanCommand*>(other))
            return o->trackId_ == trackId_;
        return false;
    }
    void mergeWith(const UndoableCommand* other) override {
        newPan_ = static_cast<const SetTrackPanCommand*>(other)->newPan_;
    }

  private:
    TrackId trackId_;
    float oldPan_ = 0.0f, newPan_;
};

class SetTrackMixerChannelWidthCommand : public UndoableCommand {
  public:
    SetTrackMixerChannelWidthCommand(TrackId trackId, int newWidth)
        : trackId_(trackId), newWidth_(newWidth) {
        if (auto* track = TrackManager::getInstance().getTrack(trackId))
            oldWidth_ = track->mixerChannelWidth;
    }
    SetTrackMixerChannelWidthCommand(TrackId trackId, int oldWidth, int newWidth)
        : trackId_(trackId), oldWidth_(oldWidth), newWidth_(newWidth) {}

    void execute() override {
        TrackManager::getInstance().setTrackMixerChannelWidth(trackId_, newWidth_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackMixerChannelWidth(trackId_, oldWidth_);
    }
    juce::String getDescription() const override {
        return "Set Mixer Channel Width";
    }
    std::optional<EditForm> editForm() const override {
        return setterForm("tracks.setMixerStrip",
                          editParams({{"trackId", trackId_}, {"channelWidth", newWidth_}}),
                          editParams({{"trackId", trackId_}, {"channelWidth", oldWidth_}}));
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetTrackMixerChannelWidthCommand*>(other))
            return o->trackId_ == trackId_;
        return false;
    }
    void mergeWith(const UndoableCommand* other) override {
        newWidth_ = static_cast<const SetTrackMixerChannelWidthCommand*>(other)->newWidth_;
    }

  private:
    TrackId trackId_;
    int oldWidth_ = 0;
    int newWidth_ = 0;
};

class SetTrackMixerFaderTopInsetCommand : public UndoableCommand {
  public:
    SetTrackMixerFaderTopInsetCommand(TrackId trackId, int newInset)
        : trackId_(trackId), newInset_(newInset) {
        if (auto* track = TrackManager::getInstance().getTrack(trackId))
            oldInset_ = track->mixerFaderTopInset;
    }
    SetTrackMixerFaderTopInsetCommand(TrackId trackId, int oldInset, int newInset)
        : trackId_(trackId), oldInset_(oldInset), newInset_(newInset) {}

    void execute() override {
        TrackManager::getInstance().setTrackMixerFaderTopInset(trackId_, newInset_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackMixerFaderTopInset(trackId_, oldInset_);
    }
    juce::String getDescription() const override {
        return "Set Mixer Fader Height";
    }
    std::optional<EditForm> editForm() const override {
        return setterForm("tracks.setMixerStrip",
                          editParams({{"trackId", trackId_}, {"faderTopInset", newInset_}}),
                          editParams({{"trackId", trackId_}, {"faderTopInset", oldInset_}}));
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetTrackMixerFaderTopInsetCommand*>(other))
            return o->trackId_ == trackId_;
        return false;
    }
    void mergeWith(const UndoableCommand* other) override {
        newInset_ = static_cast<const SetTrackMixerFaderTopInsetCommand*>(other)->newInset_;
    }

  private:
    TrackId trackId_;
    int oldInset_ = 0;
    int newInset_ = 0;
};

/**
 * @brief Command for setting track mute state
 */
class SetTrackMuteCommand : public UndoableCommand {
  public:
    SetTrackMuteCommand(TrackId trackId, bool newMuted) : trackId_(trackId), newMuted_(newMuted) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldMuted_ = track->muted;
    }

    void execute() override {
        TrackManager::getInstance().setTrackMuted(trackId_, newMuted_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackMuted(trackId_, oldMuted_);
    }
    juce::String getDescription() const override {
        return "Set Track Mute";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "muted", newMuted_, oldMuted_);
    }

  private:
    TrackId trackId_;
    bool oldMuted_ = false, newMuted_;
};

/**
 * @brief Command for switching a track on or off (#3101)
 */
class SetTrackEnabledCommand : public UndoableCommand {
  public:
    SetTrackEnabledCommand(TrackId trackId, bool newEnabled)
        : trackId_(trackId), newEnabled_(newEnabled) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldEnabled_ = track->enabled;
    }

    void execute() override {
        TrackManager::getInstance().setTrackEnabled(trackId_, newEnabled_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackEnabled(trackId_, oldEnabled_);
    }
    juce::String getDescription() const override {
        return newEnabled_ ? "Enable Track" : "Disable Track";
    }
    std::optional<EditForm> editForm() const override {
        return setterForm("tracks.setEnabled",
                          editParams({{"trackId", trackId_}, {"enabled", newEnabled_}}),
                          editParams({{"trackId", trackId_}, {"enabled", oldEnabled_}}));
    }

  private:
    TrackId trackId_;
    bool oldEnabled_ = true, newEnabled_;
};

/// Switch a track on or off as an undoable edit. Empty on success; a track held off by a device
/// this build does not register is refused, and the reason returned (#3101).
juce::String switchTrackEnabled(TrackId trackId, bool enabled);

/**
 * @brief Command for setting track solo state
 */
class SetTrackSoloCommand : public UndoableCommand {
  public:
    SetTrackSoloCommand(TrackId trackId, bool newSoloed)
        : trackId_(trackId), newSoloed_(newSoloed) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldSoloed_ = track->soloed;
    }

    void execute() override {
        TrackManager::getInstance().setTrackSoloed(trackId_, newSoloed_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackSoloed(trackId_, oldSoloed_);
    }
    juce::String getDescription() const override {
        return "Set Track Solo";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "soloed", newSoloed_, oldSoloed_);
    }

  private:
    TrackId trackId_;
    bool oldSoloed_ = false, newSoloed_;
};

/**
 * @brief Command for setting track record-arm state
 */
class SetTrackRecordArmedCommand : public UndoableCommand {
  public:
    SetTrackRecordArmedCommand(TrackId trackId, bool newArmed)
        : trackId_(trackId), newArmed_(newArmed) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldArmed_ = track->recordArmed;
    }

    void execute() override {
        TrackManager::getInstance().setTrackRecordArmed(trackId_, newArmed_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackRecordArmed(trackId_, oldArmed_);
    }
    juce::String getDescription() const override {
        return "Set Track Record Arm";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "recordArmed", newArmed_, oldArmed_);
    }

  private:
    TrackId trackId_;
    bool oldArmed_ = false, newArmed_;
};

/**
 * @brief Command for setting track input monitor mode
 */
class SetTrackInputMonitorCommand : public UndoableCommand {
  public:
    SetTrackInputMonitorCommand(TrackId trackId, InputMonitorMode newMode)
        : trackId_(trackId), newMode_(newMode) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldMode_ = track->inputMonitor;
    }

    void execute() override {
        TrackManager::getInstance().setTrackInputMonitor(trackId_, newMode_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackInputMonitor(trackId_, oldMode_);
    }
    juce::String getDescription() const override {
        return "Set Track Input Monitor";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "inputMonitor", inputMonitorName(newMode_),
                               inputMonitorName(oldMode_));
    }

  private:
    TrackId trackId_;
    InputMonitorMode oldMode_ = InputMonitorMode::Off, newMode_;
};

/** @brief Move a track to a 1-based position among its siblings. */
class MoveTrackCommand : public TrackLayoutCommand {
  public:
    MoveTrackCommand(TrackId trackId, int newPosition)
        : trackId_(trackId), newPosition_(newPosition) {}

    juce::String getDescription() const override {
        return "Move Track";
    }

  private:
    void apply() override {
        TrackManager::getInstance().moveTrackToPosition(trackId_, newPosition_);
    }

    TrackId trackId_;
    int newPosition_;
};

/** @brief Group tracks under a new group track. */
class GroupTracksCommand : public TrackLayoutCommand {
  public:
    GroupTracksCommand(std::vector<TrackId> trackIds, juce::String name)
        : trackIds_(std::move(trackIds)), name_(std::move(name)) {}

    juce::String getDescription() const override {
        return "Group Tracks";
    }
    TrackId getCreatedGroupId() const {
        return groupId_;
    }

  private:
    void apply() override {
        groupId_ = TrackManager::getInstance().groupTracks(trackIds_, name_);
    }

    std::vector<TrackId> trackIds_;
    juce::String name_;
    TrackId groupId_ = INVALID_TRACK_ID;
};

/** @brief Ungroup a group track: its children take its place and it is deleted. */
class UngroupTrackCommand : public TrackLayoutCommand {
  public:
    explicit UngroupTrackCommand(TrackId groupId) : groupId_(groupId) {
        if (const auto* group = TrackManager::getInstance().getTrack(groupId))
            children_ = group->childIds;
    }

    juce::String getDescription() const override {
        return "Ungroup Track";
    }

    /// The children captured before ungrouping (for callers that select them).
    const std::vector<TrackId>& getChildren() const {
        return children_;
    }

  private:
    void apply() override {
        TrackManager::getInstance().ungroupTrack(groupId_);
    }
    std::vector<TrackId> mayRemove() const override {
        return {groupId_};
    }

    TrackId groupId_;
    std::vector<TrackId> children_;
};

/** @brief Move a track to a 0-based index of the flat track list, as a drag-reorder does. */
class MoveTrackToIndexCommand : public TrackLayoutCommand {
  public:
    MoveTrackToIndexCommand(TrackId trackId, int newIndex)
        : trackId_(trackId), newIndex_(newIndex) {}

    juce::String getDescription() const override {
        return "Move Track";
    }

  private:
    void apply() override {
        TrackManager::getInstance().moveTrack(trackId_, newIndex_);
    }

    TrackId trackId_;
    int newIndex_;
};

/** @brief Move a track before another child of its group, or to the group's end. */
class MoveChildWithinGroupCommand : public TrackLayoutCommand {
  public:
    MoveChildWithinGroupCommand(TrackId childId, TrackId beforeChildId)
        : childId_(childId), beforeChildId_(beforeChildId) {}

    juce::String getDescription() const override {
        return "Move Track in Group";
    }

  private:
    void apply() override {
        TrackManager::getInstance().moveChildWithinGroup(childId_, beforeChildId_);
    }

    TrackId childId_;
    TrackId beforeChildId_;
};

/** @brief Add a track to a group, routing its output to the group. */
class AddTrackToGroupCommand : public TrackLayoutCommand {
  public:
    AddTrackToGroupCommand(TrackId trackId, TrackId groupId)
        : trackId_(trackId), groupId_(groupId) {}

    juce::String getDescription() const override {
        return "Add Track to Group";
    }

  private:
    void apply() override {
        TrackManager::getInstance().addTrackToGroup(trackId_, groupId_);
    }

    TrackId trackId_;
    TrackId groupId_;
};

/** @brief Take a track out of its group, routing its output to the master. */
class RemoveTrackFromGroupCommand : public TrackLayoutCommand {
  public:
    explicit RemoveTrackFromGroupCommand(TrackId trackId) : trackId_(trackId) {}

    juce::String getDescription() const override {
        return "Remove Track from Group";
    }

  private:
    void apply() override {
        TrackManager::getInstance().removeTrackFromGroup(trackId_);
    }

    TrackId trackId_;
};

/**
 * @brief Command for setting track name
 */
class SetTrackNameCommand : public UndoableCommand {
  public:
    SetTrackNameCommand(TrackId trackId, juce::String newName)
        : trackId_(trackId), newName_(std::move(newName)) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldName_ = track->name;
    }

    void execute() override {
        TrackManager::getInstance().setTrackName(trackId_, newName_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackName(trackId_, oldName_);
    }
    juce::String getDescription() const override {
        return "Set Track Name";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "name", newName_, oldName_);
    }

  private:
    TrackId trackId_;
    juce::String oldName_, newName_;
};

/**
 * @brief Command for setting what a track holds (#3497, #3504)
 */
class SetTrackRoleCommand : public UndoableCommand {
  public:
    SetTrackRoleCommand(TrackId trackId, TrackRole newRole) : trackId_(trackId), newRole_(newRole) {
        if (const auto* track = TrackManager::getInstance().getTrack(trackId))
            oldRole_ = track->role;
    }

    void execute() override {
        TrackManager::getInstance().setTrackRole(trackId_, newRole_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackRole(trackId_, oldRole_);
    }
    juce::String getDescription() const override {
        return "Set Track Role";
    }
    std::optional<EditForm> editForm() const override {
        const auto id = [](TrackRole role) {
            const auto text = trackRoleId(role);
            return juce::String(text.data(), text.size());
        };
        return trackUpdateForm(trackId_, "role", id(newRole_), id(oldRole_));
    }

  private:
    TrackId trackId_;
    TrackRole oldRole_ = TrackRole::None;
    TrackRole newRole_;
};

/// sends.setAll on @p trackId, setting @p after and back to @p before (#3525).
EditForm trackSendsForm(TrackId trackId, const std::vector<SendInfo>& before,
                        const std::vector<SendInfo>& after);

/**
 * @brief Command for setting send level (supports merging for slider drags)
 */
class SetSendLevelCommand : public UndoableCommand {
  public:
    SetSendLevelCommand(TrackId trackId, int busIndex, float newLevel);

    void execute() override {
        TrackManager::getInstance().setSendLevel(trackId_, busIndex_, newLevel_);
    }
    void undo() override {
        TrackManager::getInstance().setSendLevel(trackId_, busIndex_, oldLevel_);
    }
    juce::String getDescription() const override {
        return "Set Send Level";
    }
    std::optional<EditForm> editForm() const override;

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetSendLevelCommand*>(other))
            return o->trackId_ == trackId_ && o->busIndex_ == busIndex_;
        return false;
    }
    void mergeWith(const UndoableCommand* other) override {
        newLevel_ = static_cast<const SetSendLevelCommand*>(other)->newLevel_;
    }

  private:
    TrackId trackId_;
    int busIndex_;
    float oldLevel_ = 1.0f, newLevel_;
    std::vector<SendInfo> before_;
};

/**
 * @brief Command for adding a send
 */
class AddSendCommand : public UndoableCommand {
  public:
    AddSendCommand(TrackId sourceTrackId, TrackId destTrackId)
        : sourceTrackId_(sourceTrackId), destTrackId_(destTrackId) {}

    void execute() override;
    void undo() override {
        if (busIndex_ >= 0)
            TrackManager::getInstance().removeSend(sourceTrackId_, busIndex_);
    }
    juce::String getDescription() const override {
        return "Add Send";
    }
    std::optional<EditForm> editForm() const override;

  private:
    TrackId sourceTrackId_;
    TrackId destTrackId_;
    int busIndex_ = -1;
    std::vector<SendInfo> before_;
    std::vector<SendInfo> after_;
};

/**
 * @brief Command for removing a send; undo puts the track's sends back as they were.
 */
class RemoveSendCommand : public UndoableCommand {
  public:
    RemoveSendCommand(TrackId sourceTrackId, int busIndex);

    void execute() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Remove Send";
    }
    std::optional<EditForm> editForm() const override;

  private:
    TrackId sourceTrackId_;
    int busIndex_;
    bool hasSaved_ = false;
    std::vector<SendInfo> before_;
    std::vector<SendInfo> after_;
};

/**
 * @brief Command for setting master volume (supports merging for slider drags)
 */
class SetMasterVolumeCommand : public UndoableCommand {
  public:
    explicit SetMasterVolumeCommand(float newVolume) : newVolume_(newVolume) {
        oldVolume_ = TrackManager::getInstance().getMasterChannel().volume;
    }

    void execute() override {
        TrackManager::getInstance().setMasterVolume(newVolume_);
    }
    void undo() override {
        TrackManager::getInstance().setMasterVolume(oldVolume_);
    }
    juce::String getDescription() const override {
        return "Set Master Volume";
    }
    std::optional<EditForm> editForm() const override {
        return masterUpdateForm("volume", static_cast<double>(newVolume_),
                                static_cast<double>(oldVolume_));
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        return dynamic_cast<const SetMasterVolumeCommand*>(other) != nullptr;
    }
    void mergeWith(const UndoableCommand* other) override {
        newVolume_ = static_cast<const SetMasterVolumeCommand*>(other)->newVolume_;
    }

  private:
    float oldVolume_ = 1.0f, newVolume_;
};

/**
 * @brief Command for setting master pan (supports merging for slider drags)
 */
class SetMasterPanCommand : public UndoableCommand {
  public:
    explicit SetMasterPanCommand(float newPan) : newPan_(newPan) {
        oldPan_ = TrackManager::getInstance().getMasterChannel().pan;
    }
    SetMasterPanCommand(float oldPan, float newPan) : oldPan_(oldPan), newPan_(newPan) {}

    void execute() override {
        TrackManager::getInstance().setMasterPan(newPan_);
    }
    void undo() override {
        TrackManager::getInstance().setMasterPan(oldPan_);
    }
    juce::String getDescription() const override {
        return "Set Master Pan";
    }
    std::optional<EditForm> editForm() const override {
        return masterUpdateForm("pan", static_cast<double>(newPan_), static_cast<double>(oldPan_));
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        return dynamic_cast<const SetMasterPanCommand*>(other) != nullptr;
    }
    void mergeWith(const UndoableCommand* other) override {
        newPan_ = static_cast<const SetMasterPanCommand*>(other)->newPan_;
    }

  private:
    float oldPan_ = 0.0f, newPan_;
};

/**
 * @brief Command for setting master mute state
 */
class SetMasterMuteCommand : public UndoableCommand {
  public:
    explicit SetMasterMuteCommand(bool newMuted) : newMuted_(newMuted) {
        oldMuted_ = TrackManager::getInstance().getMasterChannel().muted;
    }

    void execute() override {
        TrackManager::getInstance().setMasterMuted(newMuted_);
    }
    void undo() override {
        TrackManager::getInstance().setMasterMuted(oldMuted_);
    }
    juce::String getDescription() const override {
        return "Set Master Mute";
    }
    std::optional<EditForm> editForm() const override {
        return masterUpdateForm("muted", newMuted_, oldMuted_);
    }

  private:
    bool oldMuted_ = false, newMuted_;
};
/**
 * @brief Command for setting track colour
 */
class SetTrackColourCommand : public UndoableCommand {
  public:
    SetTrackColourCommand(TrackId trackId, juce::Colour newColour)
        : trackId_(trackId), newColour_(newColour) {
        auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track)
            oldColour_ = track->colour;
    }

    void execute() override {
        TrackManager::getInstance().setTrackColour(trackId_, newColour_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackColour(trackId_, oldColour_);
    }
    juce::String getDescription() const override {
        return "Set Track Colour";
    }
    std::optional<EditForm> editForm() const override {
        return trackUpdateForm(trackId_, "colourArgb",
                               static_cast<juce::int64>(newColour_.getARGB()),
                               static_cast<juce::int64>(oldColour_.getARGB()));
    }

  private:
    TrackId trackId_;
    juce::Colour oldColour_, newColour_;
};

}  // namespace magda
