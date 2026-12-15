// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <optional>
#include <utility>

#include "ClipManager.hpp"
#include "ClipStateCapture.hpp"
#include "CommandPattern.hpp"
#include "UndoManager.hpp"

namespace magda {

/**
 * @brief Command for setting clip name
 */
class SetClipNameCommand : public UndoableCommand {
  public:
    SetClipNameCommand(ClipId clipId, juce::String newName)
        : clipId_(clipId), newName_(std::move(newName)) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            oldName_ = clip->name;
    }

    void execute() override {
        ClipManager::getInstance().setClipName(clipId_, newName_);
    }
    void undo() override {
        ClipManager::getInstance().setClipName(clipId_, oldName_);
    }
    juce::String getDescription() const override {
        return "Set Clip Name";
    }
    std::optional<EditForm> editForm() const override {
        return setterForm("clips.update", editParams({{"clipId", clipId_}, {"name", newName_}}),
                          editParams({{"clipId", clipId_}, {"name", oldName_}}));
    }

  private:
    ClipId clipId_;
    juce::String oldName_, newName_;
};

/**
 * Snapshot-backed command for ClipManager setters that may update several
 * fields at once. This is intended for inspector property edits where undo
 * must restore the full clip state, not just the visible control value.
 */
class SetClipPropertyCommand : public SnapshotCommand<ClipInfo> {
  public:
    using ApplyFn = std::function<void(ClipManager&, ClipId)>;

    SetClipPropertyCommand(ClipId clipId, juce::String description, ApplyFn apply)
        : clipId_(clipId), description_(std::move(description)), apply_(std::move(apply)) {}

    juce::String getDescription() const override {
        return description_;
    }

    bool canExecute() const override {
        return ClipManager::getInstance().getClip(clipId_) != nullptr && static_cast<bool>(apply_);
    }

  protected:
    ClipInfo captureState() override {
        auto* clip = ClipManager::getInstance().getClip(clipId_);
        return clip ? *clip : ClipInfo{};
    }

    void restoreState(const ClipInfo& state) override {
        if (auto* clip = ClipManager::getInstance().getClip(clipId_)) {
            *clip = state;
            ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
        }
    }

    void performAction() override {
        states_.captureBefore();
        apply_(ClipManager::getInstance(), clipId_);
        states_.captureAfter();
    }

  public:
    std::optional<EditForm> editForm() const override {
        return wasExecuted() ? states_.form() : EditForm{};
    }

  private:
    ClipId clipId_;
    juce::String description_;
    ApplyFn apply_;
    ClipStateCapture states_{clipId_};
};

/**
 * @brief Command for setting a clip's source tempo (supports merging).
 *
 * Restating tempo restates beat count and may refit the loop region, so
 * undo restores the whole clip rather than just the BPM field.
 */
class SetSourceTempoCommand : public ClipEditCommand {
  public:
    SetSourceTempoCommand(ClipId clipId, double newBpm)
        : ClipEditCommand(clipId), clipId_(clipId), newBpm_(newBpm) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId)) {
            oldClip_ = *clip;
            hasOldClip_ = true;
        }
    }

    void apply() override {
        ClipManager::getInstance().setSourceTempo(clipId_, newBpm_);
    }
    void undo() override {
        if (!hasOldClip_)
            return;
        if (auto* clip = ClipManager::getInstance().getClip(clipId_)) {
            *clip = oldClip_;
            ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
        }
    }
    juce::String getDescription() const override {
        return "Set Source BPM";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetSourceTempoCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newBpm_ = static_cast<const SetSourceTempoCommand*>(other)->newBpm_;
    }

  private:
    ClipId clipId_;
    double newBpm_;
    ClipInfo oldClip_;
    bool hasOldClip_ = false;
};

/**
 * @brief Command for setting a clip's source beat count (supports merging).
 *
 * Restating beat count restates tempo and may refit the loop region, so
 * undo restores the whole clip rather than just the beat-count field.
 */
class SetSourceBeatCountCommand : public ClipEditCommand {
  public:
    SetSourceBeatCountCommand(ClipId clipId, double newBeats)
        : ClipEditCommand(clipId), clipId_(clipId), newBeats_(newBeats) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId)) {
            oldClip_ = *clip;
            hasOldClip_ = true;
        }
    }

    void apply() override {
        ClipManager::getInstance().setSourceBeatCount(clipId_, newBeats_);
    }
    void undo() override {
        if (!hasOldClip_)
            return;
        if (auto* clip = ClipManager::getInstance().getClip(clipId_)) {
            *clip = oldClip_;
            ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
        }
    }
    juce::String getDescription() const override {
        return "Set Source Beats";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetSourceBeatCountCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newBeats_ = static_cast<const SetSourceBeatCountCommand*>(other)->newBeats_;
    }

  private:
    ClipId clipId_;
    double newBeats_;
    ClipInfo oldClip_;
    bool hasOldClip_ = false;
};

/**
 * @brief Command for setting a clip's playback intent (beat mode).
 *
 * Entering or leaving beat mode changes stretch engine, speed and placement
 * together, so undo restores the whole clip. Not mergeable: this
 * is a discrete mode switch, not a value drag.
 */
class SetPlaybackIntentCommand : public ClipEditCommand {
  public:
    /// @p assumeTempo: a Beat request no tempo can grant assumes the project tempo instead.
    SetPlaybackIntentCommand(ClipId clipId, PlaybackIntent newIntent, double projectBpm,
                             bool assumeTempo = false)
        : ClipEditCommand(clipId),
          clipId_(clipId),
          newIntent_(newIntent),
          projectBpm_(projectBpm),
          assumeTempo_(assumeTempo) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId)) {
            oldClip_ = *clip;
            hasOldClip_ = true;
        }
    }

    void apply() override {
        auto& clips = ClipManager::getInstance();
        clips.setPlaybackIntent(clipId_, newIntent_, projectBpm_);
        const auto* clip = clips.getClip(clipId_);
        if (assumeTempo_ && newIntent_ == PlaybackIntent::Beat && clip != nullptr &&
            clip->isAudio() && !audioEventRef(*clip).autoTempo)
            clips.assumeTempoForBeatMode(clipId_, projectBpm_);
    }
    void undo() override {
        if (!hasOldClip_)
            return;
        if (auto* clip = ClipManager::getInstance().getClip(clipId_)) {
            *clip = oldClip_;
            ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
        }
    }
    juce::String getDescription() const override {
        return "Set Clip Beat Mode";
    }

  private:
    ClipId clipId_;
    PlaybackIntent newIntent_;
    double projectBpm_;
    bool assumeTempo_ = false;
    ClipInfo oldClip_;
    bool hasOldClip_ = false;
};

/**
 * @brief The start and loop region a MIDI edit left, so a redo or a merged drag plays what the
 *        edit made: P4 can move the start or region along the way, which the last value alone
 *        does not repeat.
 */
struct MidiFoldAfter {
    std::optional<MidiFold> fold;

    template <typename Edit> void apply(ClipId clipId, Edit&& edit) {
        auto& clips = ClipManager::getInstance();
        edit();
        if (fold) {
            clips.restoreMidiPlayback(clipId, *fold);
        } else if (const auto* clip = clips.getClip(clipId); clip != nullptr && clip->isMidi()) {
            fold = clip->midiFold();
        }
    }
};

/**
 * @brief Command for setting clip offset (supports merging)
 */
class SetClipOffsetCommand : public ClipEditCommand {
  public:
    SetClipOffsetCommand(ClipId clipId, double newOffset)
        : ClipEditCommand(clipId), clipId_(clipId), newOffset_(newOffset) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip) {
            oldClip_ = *clip;
            hasOldClip_ = true;
            const auto* ev = clip->primaryEvent();
            oldOffset_ = clip->isMidi() ? clip->midiFold().anchorBeats
                                        : (ev != nullptr ? ev->anchorSeconds() : 0.0);
        }
    }

    void apply() override {
        midiAfter_.apply(clipId_,
                         [this] { ClipManager::getInstance().setOffset(clipId_, newOffset_); });
    }
    void undo() override {
        if (hasOldClip_) {
            if (auto* clip = ClipManager::getInstance().getClip(clipId_)) {
                *clip = oldClip_;
                ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
            }
        } else {
            ClipManager::getInstance().setOffset(clipId_, oldOffset_);
        }
    }
    juce::String getDescription() const override {
        return "Set Clip Offset";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipOffsetCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetClipOffsetCommand*>(other);
        newOffset_ = o->newOffset_;
        midiAfter_ = o->midiAfter_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    double oldOffset_ = 0.0, newOffset_;
    ClipInfo oldClip_;
    bool hasOldClip_ = false;
};

/**
 * @brief Command for setting loop phase: source seconds for audio, beats for MIDI, from the loop
 *        start.
 */
class SetClipLoopPhaseCommand : public ClipEditCommand {
  public:
    SetClipLoopPhaseCommand(ClipId clipId, double newPhase)
        : ClipEditCommand(clipId), clipId_(clipId), newPhase_(newPhase) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip != nullptr) {
            const auto* ev = clip->primaryEvent();
            oldPhase_ = clip->isMidi() ? clip->midiLoopPhaseBeats()
                                       : (ev != nullptr ? ev->loopPhaseSeconds() : 0.0);
            isMidi_ = clip->isMidi();
            oldMidi_ = clip->midiFold();
        }
    }

    void apply() override {
        midiAfter_.apply(clipId_,
                         [this] { ClipManager::getInstance().setLoopPhase(clipId_, newPhase_); });
    }
    void undo() override {
        if (isMidi_)
            ClipManager::getInstance().restoreMidiPlayback(clipId_, oldMidi_);
        else
            ClipManager::getInstance().setLoopPhase(clipId_, oldPhase_);
    }
    juce::String getDescription() const override {
        return "Set Clip Loop Phase";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipLoopPhaseCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetClipLoopPhaseCommand*>(other);
        newPhase_ = o->newPhase_;
        midiAfter_ = o->midiAfter_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    double oldPhase_ = 0.0, newPhase_;
    bool isMidi_ = false;
    MidiFold oldMidi_;
};

/**
 * @brief Command for setting a clip's loop start (source-time seconds).
 *
 * Used for inspector edits where the caller separately handles offset/phase
 * via SetClipOffsetCommand. For drag edits in editors that intentionally snap
 * the phase, prefer SetClipLoopRangeCommand which captures both fields.
 */
class SetClipLoopStartCommand : public ClipEditCommand {
  public:
    SetClipLoopStartCommand(ClipId clipId, double newLoopStart, double bpm = 120.0)
        : ClipEditCommand(clipId), clipId_(clipId), newLoopStart_(newLoopStart), bpm_(bpm) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId)) {
            if (const auto* ev = clip->primaryEvent())
                oldLoopStart_ = ev->loopStartSeconds();
            isMidi_ = clip->isMidi();
            oldMidi_ = clip->midiFold();
        }
    }

    void apply() override {
        midiAfter_.apply(clipId_, [this] {
            ClipManager::getInstance().setLoopStart(clipId_, newLoopStart_, bpm_);
        });
    }
    void undo() override {
        if (isMidi_)
            ClipManager::getInstance().restoreMidiPlayback(clipId_, oldMidi_);
        else
            ClipManager::getInstance().setLoopStart(clipId_, oldLoopStart_, bpm_);
    }
    juce::String getDescription() const override {
        return "Set Clip Loop Start";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipLoopStartCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetClipLoopStartCommand*>(other);
        midiAfter_ = o->midiAfter_;
        newLoopStart_ = o->newLoopStart_;
        bpm_ = o->bpm_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    double oldLoopStart_ = 0.0, newLoopStart_;
    bool isMidi_ = false;
    MidiFold oldMidi_;
    double bpm_;
};

/**
 * @brief Command for setting a clip's loop length (source-time seconds).
 *
 * Undo restores the region's samples and extent rather than re-setting a
 * length, which would tag an interpretation-sized region Explicit.
 */
class SetClipLoopLengthCommand : public ClipEditCommand {
  public:
    SetClipLoopLengthCommand(ClipId clipId, double newLoopLength, double bpm = 120.0)
        : ClipEditCommand(clipId), clipId_(clipId), newLoopLength_(newLoopLength), bpm_(bpm) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId)) {
            if (const auto* ev = clip->primaryEvent()) {
                oldLoopLengthState_ = ev->loopLengthState();
                isAudio_ = true;
            } else if (clip->isMidi()) {
                oldMidi_ = clip->midiFold();
            }
        }
    }

    void apply() override {
        midiAfter_.apply(clipId_, [this] {
            ClipManager::getInstance().setLoopLength(clipId_, newLoopLength_, bpm_);
        });
    }
    void undo() override {
        if (isAudio_)
            ClipManager::getInstance().restoreLoopLength(clipId_, oldLoopLengthState_, bpm_);
        else
            ClipManager::getInstance().restoreMidiPlayback(clipId_, oldMidi_);
    }
    juce::String getDescription() const override {
        return "Set Clip Loop Length";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipLoopLengthCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetClipLoopLengthCommand*>(other);
        midiAfter_ = o->midiAfter_;
        newLoopLength_ = o->newLoopLength_;
        bpm_ = o->bpm_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    LoopLengthState oldLoopLengthState_;
    bool isAudio_ = false;
    MidiFold oldMidi_;
    double newLoopLength_;
    double bpm_;
};

class SetAudioClipLoopLengthBeatsCommand : public ClipEditCommand {
  public:
    SetAudioClipLoopLengthBeatsCommand(ClipId clipId, double newLoopLengthBeats)
        : ClipEditCommand(clipId), clipId_(clipId), newLoopLengthBeats_(newLoopLengthBeats) {
        if (const auto* clip = ClipManager::getInstance().getClip(clipId))
            if (const auto* event = clip->primaryEvent())
                oldLoopLengthState_ = event->loopLengthState();
    }

    void apply() override {
        ClipManager::getInstance().setAudioLoopLengthBeats(clipId_, newLoopLengthBeats_);
    }
    void undo() override {
        ClipManager::getInstance().restoreLoopLength(clipId_, oldLoopLengthState_);
    }
    juce::String getDescription() const override {
        return "Set Audio Clip Loop Length";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetAudioClipLoopLengthBeatsCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newLoopLengthBeats_ =
            static_cast<const SetAudioClipLoopLengthBeatsCommand*>(other)->newLoopLengthBeats_;
    }

  private:
    ClipId clipId_;
    LoopLengthState oldLoopLengthState_;
    double newLoopLengthBeats_;
};

class SetMidiClipLoopStartBeatsCommand : public ClipEditCommand {
  public:
    SetMidiClipLoopStartBeatsCommand(ClipId clipId, double newLoopStartBeats, double bpm = 120.0)
        : ClipEditCommand(clipId),
          clipId_(clipId),
          newLoopStartBeats_(newLoopStartBeats),
          bpm_(bpm) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId))
            if (clip->isMidi())
                oldMidi_ = clip->midiFold();
    }

    void apply() override {
        midiAfter_.apply(clipId_, [this] {
            ClipManager::getInstance().setMidiLoopStartBeats(clipId_, newLoopStartBeats_, bpm_);
        });
    }
    void undo() override {
        ClipManager::getInstance().restoreMidiPlayback(clipId_, oldMidi_);
    }
    juce::String getDescription() const override {
        return "Set MIDI Clip Loop Start";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetMidiClipLoopStartBeatsCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetMidiClipLoopStartBeatsCommand*>(other);
        midiAfter_ = o->midiAfter_;
        newLoopStartBeats_ = o->newLoopStartBeats_;
        bpm_ = o->bpm_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    MidiFold oldMidi_;
    double newLoopStartBeats_;
    double bpm_;
};

class SetMidiClipLoopLengthBeatsCommand : public ClipEditCommand {
  public:
    SetMidiClipLoopLengthBeatsCommand(ClipId clipId, double newLoopLengthBeats, double bpm = 120.0)
        : ClipEditCommand(clipId),
          clipId_(clipId),
          newLoopLengthBeats_(newLoopLengthBeats),
          bpm_(bpm) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId))
            if (clip->isMidi())
                oldMidi_ = clip->midiFold();
    }

    void apply() override {
        midiAfter_.apply(clipId_, [this] {
            ClipManager::getInstance().setMidiLoopLengthBeats(clipId_, newLoopLengthBeats_, bpm_);
        });
    }
    void undo() override {
        ClipManager::getInstance().restoreMidiPlayback(clipId_, oldMidi_);
    }
    juce::String getDescription() const override {
        return "Set MIDI Clip Loop Length";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetMidiClipLoopLengthBeatsCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetMidiClipLoopLengthBeatsCommand*>(other);
        midiAfter_ = o->midiAfter_;
        newLoopLengthBeats_ = o->newLoopLengthBeats_;
        bpm_ = o->bpm_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    MidiFold oldMidi_;
    double newLoopLengthBeats_;
    double bpm_;
};

/** @brief Moves a MIDI clip's loop region, start and length in content beats, as one edit. */
class SetMidiClipLoopRegionBeatsCommand : public ClipEditCommand {
  public:
    SetMidiClipLoopRegionBeatsCommand(ClipId clipId, double loopStartBeats, double loopLengthBeats)
        : ClipEditCommand(clipId),
          clipId_(clipId),
          loopStartBeats_(loopStartBeats),
          loopLengthBeats_(loopLengthBeats) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId))
            if (clip->isMidi())
                oldMidi_ = clip->midiFold();
    }

    void apply() override {
        midiAfter_.apply(clipId_, [this] {
            ClipManager::getInstance().setMidiLoopRegionBeats(clipId_, loopStartBeats_,
                                                              loopLengthBeats_);
        });
    }
    void undo() override {
        ClipManager::getInstance().restoreMidiPlayback(clipId_, oldMidi_);
    }
    juce::String getDescription() const override {
        return "Set MIDI Clip Loop Region";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetMidiClipLoopRegionBeatsCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetMidiClipLoopRegionBeatsCommand*>(other);
        midiAfter_ = o->midiAfter_;
        loopStartBeats_ = o->loopStartBeats_;
        loopLengthBeats_ = o->loopLengthBeats_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    MidiFold oldMidi_;
    double loopStartBeats_;
    double loopLengthBeats_;
};

/**
 * @brief Command for relocating a clip's loop region (start + length) as a
 *        unit. Wraps ClipManager::relocateLoopRegion, which snaps the
 *        phase to 0 by setting offset = loopStart whenever loopStart
 *        moves. Captures the pre-drag offset so undo restores the
 *        previous phase.
 */
class SetClipLoopRangeCommand : public ClipEditCommand {
  public:
    /// An audio clip's region, in source seconds. A MIDI clip's region is set in beats with
    /// SetMidiClipLoopRegionBeatsCommand.
    SetClipLoopRangeCommand(ClipId clipId, double newLoopStart, double newLoopLength)
        : ClipEditCommand(clipId),
          clipId_(clipId),
          newLoopStart_(newLoopStart),
          newLoopLength_(newLoopLength) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId)) {
            const auto* ev = clip->primaryEvent();
            if (ev != nullptr) {
                oldLoopStart_ = ev->loopStartSeconds();
                oldLoopLength_ = ev->loopLengthSeconds();
                oldLoopStartSamples_ = ev->loopStartSamples;
                oldLoopLengthState_ = ev->loopLengthState();
                oldAnchorSamples_ = ev->sourceAnchorSamples;
                oldSourceSampleRate_ = ev->sourceSampleRate();
                isAudio_ = true;
            }
            if (clip->isMidi())
                oldMidi_ = clip->midiFold();
        }
    }

    void apply() override {
        midiAfter_.apply(clipId_, [this] {
            ClipManager::getInstance().relocateLoopRegion(clipId_, newLoopStart_, newLoopLength_);
        });
    }
    void undo() override {
        if (isAudio_) {
            ClipManager::getInstance().restoreAudioLoopRegion(
                clipId_, oldLoopStartSamples_, oldLoopLengthState_, oldAnchorSamples_,
                oldSourceSampleRate_);
        } else {
            ClipManager::getInstance().restoreMidiPlayback(clipId_, oldMidi_);
        }
    }
    juce::String getDescription() const override {
        return "Set Clip Loop Range";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipLoopRangeCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetClipLoopRangeCommand*>(other);
        midiAfter_ = o->midiAfter_;
        newLoopStart_ = o->newLoopStart_;
        newLoopLength_ = o->newLoopLength_;
    }

  private:
    ClipId clipId_;
    MidiFoldAfter midiAfter_;
    double oldLoopStart_ = 0.0, newLoopStart_;
    double oldLoopLength_ = 0.0, newLoopLength_;
    int64_t oldLoopStartSamples_ = 0;
    LoopLengthState oldLoopLengthState_;
    int64_t oldAnchorSamples_ = 0;
    double oldSourceSampleRate_ = 0.0;
    bool isAudio_ = false;
    MidiFold oldMidi_;
};

class SetMusicalClipLoopRangeCommand : public ClipEditCommand {
  public:
    SetMusicalClipLoopRangeCommand(ClipId clipId, double newLoopStart, double newLoopLengthBeats)
        : ClipEditCommand(clipId),
          clipId_(clipId),
          newLoopStart_(newLoopStart),
          newLoopLengthBeats_(newLoopLengthBeats) {
        if (const auto* clip = ClipManager::getInstance().getClip(clipId)) {
            if (const auto* event = clip->primaryEvent()) {
                oldLoopStartSamples_ = event->loopStartSamples;
                oldLoopLengthState_ = event->loopLengthState();
                oldAnchorSamples_ = event->sourceAnchorSamples;
                oldSourceSampleRate_ = event->sourceSampleRate();
            }
        }
    }

    void apply() override {
        ClipManager::getInstance().relocateMusicalLoopRegion(clipId_, newLoopStart_,
                                                             newLoopLengthBeats_);
    }
    void undo() override {
        ClipManager::getInstance().restoreAudioLoopRegion(clipId_, oldLoopStartSamples_,
                                                          oldLoopLengthState_, oldAnchorSamples_,
                                                          oldSourceSampleRate_);
    }
    juce::String getDescription() const override {
        return "Set Musical Clip Loop Range";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetMusicalClipLoopRangeCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetMusicalClipLoopRangeCommand*>(other);
        newLoopStart_ = o->newLoopStart_;
        newLoopLengthBeats_ = o->newLoopLengthBeats_;
    }

  private:
    ClipId clipId_;
    int64_t oldLoopStartSamples_ = 0;
    LoopLengthState oldLoopLengthState_;
    int64_t oldAnchorSamples_ = 0;
    double oldSourceSampleRate_ = 0.0;
    double newLoopStart_;
    double newLoopLengthBeats_;
};

class MoveClipLoopRegionCommand : public ClipEditCommand {
  public:
    MoveClipLoopRegionCommand(ClipId clipId, double newLoopStart)
        : ClipEditCommand(clipId), clipId_(clipId), newLoopStart_(newLoopStart) {
        if (const auto* clip = ClipManager::getInstance().getClip(clipId)) {
            if (const auto* event = clip->primaryEvent()) {
                oldLoopStartSamples_ = event->loopStartSamples;
                oldLoopLengthState_ = event->loopLengthState();
                oldAnchorSamples_ = event->sourceAnchorSamples;
                oldSourceSampleRate_ = event->sourceSampleRate();
            }
        }
    }

    void apply() override {
        ClipManager::getInstance().relocateLoopStartPreservingLength(clipId_, newLoopStart_);
    }
    void undo() override {
        ClipManager::getInstance().restoreAudioLoopRegion(clipId_, oldLoopStartSamples_,
                                                          oldLoopLengthState_, oldAnchorSamples_,
                                                          oldSourceSampleRate_);
    }
    juce::String getDescription() const override {
        return "Move Clip Loop Region";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const MoveClipLoopRegionCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newLoopStart_ = static_cast<const MoveClipLoopRegionCommand*>(other)->newLoopStart_;
    }

  private:
    ClipId clipId_;
    int64_t oldLoopStartSamples_ = 0;
    LoopLengthState oldLoopLengthState_;
    int64_t oldAnchorSamples_ = 0;
    double oldSourceSampleRate_ = 0.0;
    double newLoopStart_;
};

/**
 * @brief Command for setting clip pitch change (supports merging)
 */
class SetClipPitchCommand : public ClipEditCommand {
  public:
    SetClipPitchCommand(ClipId clipId, float newPitch)
        : ClipEditCommand(clipId), clipId_(clipId), newPitch_(newPitch) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldPitch_ = ev->pitchChange;
    }

    void apply() override {
        ClipManager::getInstance().setPitchChange(clipId_, newPitch_);
    }
    void undo() override {
        ClipManager::getInstance().setPitchChange(clipId_, oldPitch_);
    }
    juce::String getDescription() const override {
        return "Set Clip Pitch";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipPitchCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newPitch_ = static_cast<const SetClipPitchCommand*>(other)->newPitch_;
    }

  private:
    ClipId clipId_;
    float oldPitch_ = 0.0f, newPitch_;
};

/**
 * @brief Command for setting clip speed ratio (supports merging)
 */
class SetClipSpeedRatioCommand : public ClipEditCommand {
  public:
    SetClipSpeedRatioCommand(ClipId clipId, double newRatio)
        : ClipEditCommand(clipId), clipId_(clipId), newRatio_(newRatio) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent()) {
                oldRatio_ = ev->speedRatio;
                oldLoopLengthState_ = ev->loopLengthState();
            }
    }

    void apply() override {
        ClipManager::getInstance().setSpeedRatio(clipId_, newRatio_);
    }
    void undo() override {
        auto& cm = ClipManager::getInstance();
        cm.setSpeedRatio(clipId_, oldRatio_);
        // The speed write can rewrite an explicit region to the new extent;
        // put the captured samples/extent back on top of the ratio.
        cm.restoreLoopLength(clipId_, oldLoopLengthState_, 120.0);
    }
    juce::String getDescription() const override {
        return "Set Clip Speed Ratio";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipSpeedRatioCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newRatio_ = static_cast<const SetClipSpeedRatioCommand*>(other)->newRatio_;
    }

  private:
    ClipId clipId_;
    double oldRatio_ = 1.0, newRatio_;
    LoopLengthState oldLoopLengthState_;
};

/**
 * @brief Command for setting clip time stretch mode
 */
class SetClipStretchModeCommand : public ClipEditCommand {
  public:
    SetClipStretchModeCommand(ClipId clipId, int newMode)
        : ClipEditCommand(clipId), clipId_(clipId), newMode_(newMode) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldMode_ = ev->timeStretchMode;
    }

    void apply() override {
        ClipManager::getInstance().setTimeStretchMode(clipId_, newMode_);
    }
    void undo() override {
        ClipManager::getInstance().setTimeStretchMode(clipId_, oldMode_);
    }
    juce::String getDescription() const override {
        return "Set Clip Stretch Mode";
    }

  private:
    ClipId clipId_;
    int oldMode_ = 0, newMode_;
};

/**
 * @brief Command for setting clip volume in dB (supports merging)
 */
class SetClipVolumeDBCommand : public ClipEditCommand {
  public:
    SetClipVolumeDBCommand(ClipId clipId, float newDB)
        : ClipEditCommand(clipId), clipId_(clipId), newDB_(newDB) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            oldDB_ = clip->volumeDB;
    }

    void apply() override {
        ClipManager::getInstance().setClipVolumeDB(clipId_, newDB_);
    }
    void undo() override {
        ClipManager::getInstance().setClipVolumeDB(clipId_, oldDB_);
    }
    juce::String getDescription() const override {
        return "Set Clip Volume";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipVolumeDBCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newDB_ = static_cast<const SetClipVolumeDBCommand*>(other)->newDB_;
    }

  private:
    ClipId clipId_;
    float oldDB_ = 0.0f, newDB_;
};

/**
 * @brief Command for setting clip gain in dB (supports merging)
 */
class SetClipGainDBCommand : public ClipEditCommand {
  public:
    SetClipGainDBCommand(ClipId clipId, float newDB)
        : ClipEditCommand(clipId), clipId_(clipId), newDB_(newDB) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            oldDB_ = clip->gainDB;
    }

    void apply() override {
        ClipManager::getInstance().setClipGainDB(clipId_, newDB_);
    }
    void undo() override {
        ClipManager::getInstance().setClipGainDB(clipId_, oldDB_);
    }
    juce::String getDescription() const override {
        return "Set Clip Gain";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipGainDBCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newDB_ = static_cast<const SetClipGainDBCommand*>(other)->newDB_;
    }

  private:
    ClipId clipId_;
    float oldDB_ = 0.0f, newDB_;
};

/**
 * @brief Command for setting clip pan (supports merging)
 */
class SetClipPanCommand : public ClipEditCommand {
  public:
    SetClipPanCommand(ClipId clipId, float newPan)
        : ClipEditCommand(clipId), clipId_(clipId), newPan_(newPan) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            oldPan_ = clip->pan;
    }

    void apply() override {
        ClipManager::getInstance().setClipPan(clipId_, newPan_);
    }
    void undo() override {
        ClipManager::getInstance().setClipPan(clipId_, oldPan_);
    }
    juce::String getDescription() const override {
        return "Set Clip Pan";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipPanCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newPan_ = static_cast<const SetClipPanCommand*>(other)->newPan_;
    }

  private:
    ClipId clipId_;
    float oldPan_ = 0.0f, newPan_;
};

/**
 * @brief Command for setting clip reversed state
 */
class SetClipReversedCommand : public ClipEditCommand {
  public:
    SetClipReversedCommand(ClipId clipId, bool newReversed)
        : ClipEditCommand(clipId), clipId_(clipId), newReversed_(newReversed) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldReversed_ = ev->reversed;
    }

    void apply() override {
        ClipManager::getInstance().setIsReversed(clipId_, newReversed_);
    }
    void undo() override {
        ClipManager::getInstance().setIsReversed(clipId_, oldReversed_);
    }
    juce::String getDescription() const override {
        return "Set Clip Reversed";
    }

  private:
    ClipId clipId_;
    bool oldReversed_ = false, newReversed_;
};

/**
 * @brief Replaces a clip's gain envelope in one undo step (#3064).
 *
 * Not merged: each gesture that ends is its own step.
 */
class SetClipGainEnvelopeCommand : public ClipEditCommand {
  public:
    SetClipGainEnvelopeCommand(ClipId clipId, ClipGainEnvelope newEnvelope)
        : ClipEditCommand(clipId), clipId_(clipId), newEnvelope_(std::move(newEnvelope)) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId))
            if (const auto* ev = clip->primaryEvent())
                oldEnvelope_ = ev->gainEnvelope;
    }

    void apply() override {
        ClipManager::getInstance().setGainEnvelope(clipId_, newEnvelope_);
    }
    void undo() override {
        ClipManager::getInstance().setGainEnvelope(clipId_, oldEnvelope_);
    }
    juce::String getDescription() const override {
        return "Edit Clip Gain Envelope";
    }

  private:
    ClipId clipId_;
    ClipGainEnvelope oldEnvelope_, newEnvelope_;
};

/// Replaces a clip's label regions (#2316) in one undo step.
class SetClipLabelRegionsCommand : public ClipEditCommand {
  public:
    SetClipLabelRegionsCommand(ClipId clipId, std::vector<LabelRegion> newLabels,
                               juce::String description = "Edit Labels")
        : ClipEditCommand(clipId),
          clipId_(clipId),
          newLabels_(std::move(newLabels)),
          description_(std::move(description)) {
        if (auto* clip = ClipManager::getInstance().getClip(clipId))
            if (const auto* ev = clip->primaryEvent())
                oldLabels_ = ev->labelRegions;
    }

    void apply() override {
        ClipManager::getInstance().setLabelRegions(clipId_, newLabels_);
    }
    void undo() override {
        ClipManager::getInstance().setLabelRegions(clipId_, oldLabels_);
    }
    juce::String getDescription() const override {
        return description_;
    }

  private:
    ClipId clipId_;
    std::vector<LabelRegion> oldLabels_, newLabels_;
    juce::String description_;
};

/**
 * @brief Command for setting clip fade in duration (supports merging)
 */
class SetClipFadeInCommand : public ClipEditCommand {
  public:
    SetClipFadeInCommand(ClipId clipId, double newFadeIn)
        : ClipEditCommand(clipId), clipId_(clipId), newFadeIn_(newFadeIn) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldFadeIn_ = ev->fadeInSeconds;
    }

    void apply() override {
        ClipManager::getInstance().setFadeIn(clipId_, newFadeIn_);
    }
    void undo() override {
        ClipManager::getInstance().setFadeIn(clipId_, oldFadeIn_);
    }
    juce::String getDescription() const override {
        return "Set Clip Fade In";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipFadeInCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newFadeIn_ = static_cast<const SetClipFadeInCommand*>(other)->newFadeIn_;
    }

  private:
    ClipId clipId_;
    double oldFadeIn_ = 0.0, newFadeIn_;
};

/**
 * @brief Command for setting clip fade out duration (supports merging)
 */
class SetClipFadeOutCommand : public ClipEditCommand {
  public:
    SetClipFadeOutCommand(ClipId clipId, double newFadeOut)
        : ClipEditCommand(clipId), clipId_(clipId), newFadeOut_(newFadeOut) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldFadeOut_ = ev->fadeOutSeconds;
    }

    void apply() override {
        ClipManager::getInstance().setFadeOut(clipId_, newFadeOut_);
    }
    void undo() override {
        ClipManager::getInstance().setFadeOut(clipId_, oldFadeOut_);
    }
    juce::String getDescription() const override {
        return "Set Clip Fade Out";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipFadeOutCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newFadeOut_ = static_cast<const SetClipFadeOutCommand*>(other)->newFadeOut_;
    }

  private:
    ClipId clipId_;
    double oldFadeOut_ = 0.0, newFadeOut_;
};

/**
 * @brief Command for setting clip launch-fade length in samples (supports merging)
 */
class SetClipLaunchFadeSamplesCommand : public ClipEditCommand {
  public:
    SetClipLaunchFadeSamplesCommand(ClipId clipId, int newSamples)
        : ClipEditCommand(clipId), clipId_(clipId), newSamples_(newSamples) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            oldSamples_ = clip->launchFadeSamples;
    }

    void apply() override {
        ClipManager::getInstance().setLaunchFadeSamples(clipId_, newSamples_);
    }
    void undo() override {
        ClipManager::getInstance().setLaunchFadeSamples(clipId_, oldSamples_);
    }
    juce::String getDescription() const override {
        return "Set Clip Launch Fade";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipLaunchFadeSamplesCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        newSamples_ = static_cast<const SetClipLaunchFadeSamplesCommand*>(other)->newSamples_;
    }

  private:
    ClipId clipId_;
    int oldSamples_ = 256, newSamples_;
};

/**
 * @brief Command for setting clip length in beats (supports merging)
 */
class SetClipLengthBeatsCommand : public ClipEditCommand {
  public:
    SetClipLengthBeatsCommand(ClipId clipId, double newBeats, double bpm)
        : ClipEditCommand(clipId), clipId_(clipId), newBeats_(newBeats), bpm_(bpm) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            oldBeats_ = clip->lengthBeats;
    }

    void apply() override {
        ClipManager::getInstance().setLengthBeats(clipId_, newBeats_, bpm_);
    }
    void undo() override {
        ClipManager::getInstance().setLengthBeats(clipId_, oldBeats_, bpm_);
    }
    juce::String getDescription() const override {
        return "Set Clip Length";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        if (const auto* o = dynamic_cast<const SetClipLengthBeatsCommand*>(other))
            return o->clipId_ == clipId_;
        return false;
    }
    void mergeFrom(const UndoableCommand* other) override {
        const auto* o = static_cast<const SetClipLengthBeatsCommand*>(other);
        newBeats_ = o->newBeats_;
        bpm_ = o->bpm_;
    }

  private:
    ClipId clipId_;
    double oldBeats_ = 0.0, newBeats_;
    double bpm_;
};

/**
 * @brief Command for setting clip fade-in type
 */
class SetClipFadeInTypeCommand : public ClipEditCommand {
  public:
    SetClipFadeInTypeCommand(ClipId clipId, int newType)
        : ClipEditCommand(clipId), clipId_(clipId), newType_(newType) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldType_ = ev->fadeInType;
    }

    void apply() override {
        ClipManager::getInstance().setFadeInType(clipId_, newType_);
    }
    void undo() override {
        ClipManager::getInstance().setFadeInType(clipId_, oldType_);
    }
    juce::String getDescription() const override {
        return "Set Clip Fade In Type";
    }

  private:
    ClipId clipId_;
    int oldType_ = 1, newType_;
};

/**
 * @brief Command for setting clip fade-out type
 */
class SetClipFadeOutTypeCommand : public ClipEditCommand {
  public:
    SetClipFadeOutTypeCommand(ClipId clipId, int newType)
        : ClipEditCommand(clipId), clipId_(clipId), newType_(newType) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldType_ = ev->fadeOutType;
    }

    void apply() override {
        ClipManager::getInstance().setFadeOutType(clipId_, newType_);
    }
    void undo() override {
        ClipManager::getInstance().setFadeOutType(clipId_, oldType_);
    }
    juce::String getDescription() const override {
        return "Set Clip Fade Out Type";
    }

  private:
    ClipId clipId_;
    int oldType_ = 1, newType_;
};

/**
 * @brief Command for setting clip fade-in behaviour
 */
class SetClipFadeInBehaviourCommand : public ClipEditCommand {
  public:
    SetClipFadeInBehaviourCommand(ClipId clipId, int newBehaviour)
        : ClipEditCommand(clipId), clipId_(clipId), newBehaviour_(newBehaviour) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldBehaviour_ = ev->fadeInBehaviour;
    }

    void apply() override {
        ClipManager::getInstance().setFadeInBehaviour(clipId_, newBehaviour_);
    }
    void undo() override {
        ClipManager::getInstance().setFadeInBehaviour(clipId_, oldBehaviour_);
    }
    juce::String getDescription() const override {
        return "Set Clip Fade In Behaviour";
    }

  private:
    ClipId clipId_;
    int oldBehaviour_ = 0, newBehaviour_;
};

/**
 * @brief Command for setting clip fade-out behaviour
 */
class SetClipFadeOutBehaviourCommand : public ClipEditCommand {
  public:
    SetClipFadeOutBehaviourCommand(ClipId clipId, int newBehaviour)
        : ClipEditCommand(clipId), clipId_(clipId), newBehaviour_(newBehaviour) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            if (const auto* ev = clip->primaryEvent())
                oldBehaviour_ = ev->fadeOutBehaviour;
    }

    void apply() override {
        ClipManager::getInstance().setFadeOutBehaviour(clipId_, newBehaviour_);
    }
    void undo() override {
        ClipManager::getInstance().setFadeOutBehaviour(clipId_, oldBehaviour_);
    }
    juce::String getDescription() const override {
        return "Set Clip Fade Out Behaviour";
    }

  private:
    ClipId clipId_;
    int oldBehaviour_ = 0, newBehaviour_;
};

/**
 * @brief Command for setting clip colour
 */
class SetClipColourCommand : public ClipEditCommand {
  public:
    SetClipColourCommand(ClipId clipId, juce::Colour newColour)
        : ClipEditCommand(clipId), clipId_(clipId), newColour_(newColour) {
        auto* clip = ClipManager::getInstance().getClip(clipId);
        if (clip)
            oldColour_ = clip->colour;
    }

    void apply() override {
        ClipManager::getInstance().setClipColour(clipId_, newColour_);
    }
    void undo() override {
        ClipManager::getInstance().setClipColour(clipId_, oldColour_);
    }
    juce::String getDescription() const override {
        return "Set Clip Colour";
    }

  private:
    ClipId clipId_;
    juce::Colour oldColour_, newColour_;
};

/**
 * @brief Sets a clip's time bend; AMOUNT and CYCLES edits in a row merge into one step.
 */
class SetClipTimeBendCommand : public ClipEditCommand {
  public:
    SetClipTimeBendCommand(ClipId clipId, sdk::sequencer::TimeBend newBend)
        : ClipEditCommand(clipId), clipId_(clipId), newBend_(newBend) {
        if (const auto* clip = ClipManager::getInstance().getClip(clipId))
            oldBend_ = clip->timeBend;
    }

    void apply() override {
        ClipManager::getInstance().setTimeBend(clipId_, newBend_);
    }
    void undo() override {
        ClipManager::getInstance().setTimeBend(clipId_, oldBend_);
    }
    juce::String getDescription() const override {
        return "Set Clip Time Bend";
    }

    bool canMergeWith(const UndoableCommand* other) const override {
        const auto* o = dynamic_cast<const SetClipTimeBendCommand*>(other);
        return o != nullptr && o->clipId_ == clipId_ && onlyAmountOrCycles() &&
               o->onlyAmountOrCycles();
    }
    void mergeFrom(const UndoableCommand* other) override {
        newBend_ = static_cast<const SetClipTimeBendCommand*>(other)->newBend_;
    }

  private:
    bool onlyAmountOrCycles() const {
        auto rest = newBend_;
        rest.amount = oldBend_.amount;
        rest.cycles = oldBend_.cycles;
        return rest == oldBend_;
    }

    ClipId clipId_;
    sdk::sequencer::TimeBend oldBend_, newBend_;
};

}  // namespace magda
