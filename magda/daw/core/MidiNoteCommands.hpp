// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>

#include "ClipInfo.hpp"
#include "ClipManager.hpp"
#include "ClipStateCapture.hpp"
#include "UndoManager.hpp"

namespace magda {

/** Atomically replace the editable MIDI-event state of one clip. */
class SetMidiEventStateCommand : public MidiEditCommand {
  public:
    SetMidiEventStateCommand(ClipId clipId, MidiEventState before, MidiEventState after,
                             juce::String description);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return description_;
    }

    bool succeeded() const {
        return executed_;
    }

  private:
    ClipId clipId_ = INVALID_CLIP_ID;
    MidiEventState before_;
    MidiEventState after_;
    juce::String description_;
    bool executed_ = false;
};

/**
 * @brief Mode for quantizing MIDI notes
 */
enum class QuantizeMode { StartOnly, LengthOnly, StartAndLength };

/**
 * @brief Compute new note lengths for a legato transform: each selected note is
 *        stretched (or shortened) so it ends exactly where the next selected note
 *        begins. Notes sharing a start beat (a chord) all extend to the next
 *        distinct onset; trailing notes with no following onset are left as-is.
 *        Returns {noteIndex, newLength} pairs only for notes whose length changes,
 *        ready for ResizeMultipleMidiNotesCommand. Empty for fewer than two notes.
 */
std::vector<std::pair<size_t, double>> computeLegatoNoteLengths(
    const ClipInfo& clip, const std::vector<size_t>& noteIndices);

/** @brief Splits note @p noteIndex in two at clip beat @p splitBeat; nullopt unless it falls inside
 * the note. */
std::optional<MidiEventState> splitMidiNoteAt(const MidiEventState& state, size_t noteIndex,
                                              double splitBeat);

/** @brief Joins note @p noteIndex with the next note of the same pitch; nullopt when there is none.
 */
std::optional<MidiEventState> glueMidiNoteToNext(const MidiEventState& state, size_t noteIndex);

/** @brief True when every index names a note and each of those notes is muted. */
bool allMidiNotesMuted(const MidiEventState& state, const std::vector<size_t>& noteIndices);

/**
 * @brief Sets the mute of the notes at @p noteIndices; indices past the notes are ignored.
 * @return nullopt when no note changes.
 */
std::optional<MidiEventState> setMidiNotesMuted(const MidiEventState& state,
                                                const std::vector<size_t>& noteIndices, bool muted);

/** @brief setMidiNotesMuted on a clip, as one undo step. */
void setMidiNotesMutedWithUndo(ClipId clipId, const std::vector<size_t>& noteIndices, bool muted);

/**
 * @brief Moves the notes at @p noteIndices to rack channel @p rackChannel (#3938); indices past the
 *        notes are ignored.
 * @return nullopt when no note changes.
 */
std::optional<MidiEventState> setMidiNotesRackChannel(const MidiEventState& state,
                                                      const std::vector<size_t>& noteIndices,
                                                      int rackChannel);

/** @brief setMidiNotesRackChannel on a clip, as one undo step. */
void setMidiNotesRackChannelWithUndo(ClipId clipId, const std::vector<size_t>& noteIndices,
                                     int rackChannel);

/** @brief Adds a copy of the notes at @p noteIndices on rack channel @p rackChannel, as one undo
 *         step. Returns where the copies are. */
std::vector<size_t> copyMidiNotesToRackChannelWithUndo(ClipId clipId,
                                                       const std::vector<size_t>& noteIndices,
                                                       int rackChannel);

/**
 * @brief @p note with its length changed by @p lengthDelta beats, never below 1/16 beat.
 *
 * With @p fromStart the start moves and the end stays, and the start never goes below beat 0.
 */
MidiNote resizedMidiNote(MidiNote note, double lengthDelta, bool fromStart);

/** @brief resizedMidiNote on the notes at @p noteIndices of a clip, as one undo step. */
void resizeMidiNotesWithUndo(ClipId clipId, const std::vector<size_t>& noteIndices,
                             double lengthDelta, bool fromStart);

/**
 * @brief Command for adding a MIDI note to a clip
 */
class AddMidiNoteCommand : public MidiEditCommand {
  public:
    AddMidiNoteCommand(ClipId clipId, double startBeat, int noteNumber, double lengthBeats,
                       int velocity);
    AddMidiNoteCommand(ClipId clipId, MidiNote note);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add MIDI Note";
    }

  private:
    ClipId clipId_;
    MidiNote note_;
    size_t insertedIndex_ = 0;
    bool executed_ = false;
};

/**
 * @brief Command for moving a MIDI note (change start beat and/or note number)
 */
class MoveMidiNoteCommand : public MidiEditCommand {
  public:
    MoveMidiNoteCommand(ClipId clipId, size_t noteIndex, double newStartBeat, int newNoteNumber);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Move MIDI Note";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t noteIndex_;
    double oldStartBeat_;
    double newStartBeat_;
    int oldNoteNumber_;
    int newNoteNumber_;
    bool executed_ = false;
};

/**
 * @brief Command for resizing a MIDI note (change length)
 */
class ResizeMidiNoteCommand : public MidiEditCommand {
  public:
    ResizeMidiNoteCommand(ClipId clipId, size_t noteIndex, double newLengthBeats);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Resize MIDI Note";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t noteIndex_;
    double oldLengthBeats_;
    double newLengthBeats_;
    bool executed_ = false;
};

/**
 * @brief Command for deleting a MIDI note
 */
class DeleteMidiNoteCommand : public MidiEditCommand {
  public:
    DeleteMidiNoteCommand(ClipId clipId, size_t noteIndex);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Delete MIDI Note";
    }

  private:
    ClipId clipId_;
    size_t noteIndex_;
    MidiNote deletedNote_;
    bool executed_ = false;
};

/**
 * @brief Command for setting velocity of a MIDI note
 */
class SetMidiNoteVelocityCommand : public MidiEditCommand {
  public:
    SetMidiNoteVelocityCommand(ClipId clipId, size_t noteIndex, int newVelocity);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Note Velocity";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t noteIndex_;
    int oldVelocity_;
    int newVelocity_;
    bool executed_ = false;
};

/**
 * @brief Command for setting the velocity of several notes in one clip as a
 *        single undo step (#1706). Consecutive edits to the same note set merge,
 *        so a whole mouse-wheel spin collapses into one undoable change.
 */
class SetMultipleMidiNoteVelocitiesCommand : public MidiEditCommand {
  public:
    struct Entry {
        size_t noteIndex;
        int newVelocity;
    };

    SetMultipleMidiNoteVelocitiesCommand(ClipId clipId, const std::vector<Entry>& entries);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Note Velocity";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    struct Applied {
        size_t noteIndex;
        int oldVelocity;
        int newVelocity;
    };

    ClipId clipId_;
    std::vector<Applied> entries_;
    bool executed_ = false;
};

/**
 * @brief Adjust the velocity of a set of notes in one clip by `delta`, clamped to
 *        [1, 127], as a single mergeable undo step (#1706). No-op if the target
 *        set is empty. Used by the modifier + wheel velocity gesture.
 */
void adjustMidiNoteVelocities(ClipId clipId, const std::vector<size_t>& noteIndices, int delta);

/**
 * @brief Command for replacing a note's pitch glide (MPE pitch expression) points
 */
class SetNotePitchExpressionCommand : public MidiEditCommand {
  public:
    SetNotePitchExpressionCommand(ClipId clipId, size_t noteIndex,
                                  std::vector<MidiPitchExpressionPoint> newPoints);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Edit Pitch Glide";
    }

  private:
    ClipId clipId_;
    size_t noteIndex_;
    std::vector<MidiPitchExpressionPoint> newPoints_;
    std::vector<MidiPitchExpressionPoint> oldPoints_;  // captured on first execute
    bool executed_ = false;
};

/** @brief Command for replacing a note's MPE timbre or pressure points (#1571). */
class SetNoteExpressionCommand : public MidiEditCommand {
  public:
    SetNoteExpressionCommand(ClipId clipId, size_t noteIndex, NoteExpression dimension,
                             std::vector<MidiNoteExpressionPoint> newPoints);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return dimension_ == NoteExpression::Timbre ? "Edit Slide" : "Edit Pressure";
    }

  private:
    ClipId clipId_;
    size_t noteIndex_;
    NoteExpression dimension_;
    std::vector<MidiNoteExpressionPoint> newPoints_;
    std::vector<MidiNoteExpressionPoint> oldPoints_;  // captured on first execute
    bool executed_ = false;
};

/**
 * @brief Command for setting velocities of multiple MIDI notes at once
 */
class SetMultipleNoteVelocitiesCommand : public MidiEditCommand {
  public:
    SetMultipleNoteVelocitiesCommand(ClipId clipId,
                                     std::vector<std::pair<size_t, int>> noteVelocities);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Note Velocities";
    }

  private:
    ClipId clipId_;
    std::vector<std::pair<size_t, int>> newVelocities_;  // {index, newVel}
    std::vector<std::pair<size_t, int>> oldVelocities_;  // captured on first execute
    bool executed_ = false;
};

/**
 * @brief Command for moving multiple MIDI notes at once (single undo step)
 */
class MoveMultipleMidiNotesCommand : public MidiEditCommand {
  public:
    struct NoteMove {
        size_t noteIndex;
        double newStartBeat;
        int newNoteNumber;
    };

    MoveMultipleMidiNotesCommand(ClipId clipId, std::vector<NoteMove> moves);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Move MIDI Notes";
    }

  private:
    ClipId clipId_;
    std::vector<NoteMove> moves_;
    struct OldValues {
        size_t noteIndex;
        double startBeat;
        int noteNumber;
    };
    std::vector<OldValues> oldValues_;
    bool executed_ = false;
};

/**
 * @brief Command for resizing multiple MIDI notes at once (single undo step)
 */
class ResizeMultipleMidiNotesCommand : public MidiEditCommand {
  public:
    ResizeMultipleMidiNotesCommand(ClipId clipId,
                                   std::vector<std::pair<size_t, double>> noteLengths);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Resize MIDI Notes";
    }

  private:
    ClipId clipId_;
    std::vector<std::pair<size_t, double>> newLengths_;  // {index, newLength}
    std::vector<std::pair<size_t, double>> oldLengths_;  // captured on first execute
    bool executed_ = false;
};

/**
 * @brief Command for moving a MIDI note between clips
 * Removes note from source clip and adds it to destination clip
 */
class MoveMidiNoteBetweenClipsCommand : public MidiEditCommand {
  public:
    MoveMidiNoteBetweenClipsCommand(ClipId sourceClipId, size_t noteIndex, ClipId destClipId,
                                    double newStartBeat, int newNoteNumber);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Move Note Between Clips";
    }

  private:
    ClipId sourceClipId_;
    ClipId destClipId_;
    size_t sourceNoteIndex_;
    size_t destNoteIndex_ = 0;  // Where it was inserted in dest clip
    MidiNote movedNote_;
    double newStartBeat_;
    int newNoteNumber_;
    bool executed_ = false;
};

/**
 * @brief Command for quantizing multiple MIDI notes to grid
 */
class QuantizeMidiNotesCommand : public MidiEditCommand {
  public:
    /// Starts snap to the grid counted from @p originBeats, the clip's beat 1 in its editor.
    QuantizeMidiNotesCommand(ClipId clipId, std::vector<size_t> noteIndices, double gridResolution,
                             QuantizeMode mode, double originBeats = 0.0);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Quantize MIDI Notes";
    }

  private:
    ClipId clipId_;
    std::vector<size_t> noteIndices_;
    double gridResolution_;
    QuantizeMode mode_;
    double originBeats_;

    struct OldValues {
        size_t noteIndex;
        double startBeat;
        double lengthBeats;
    };
    std::vector<OldValues> oldValues_;
    bool executed_ = false;
};

/**
 * @brief Command for deleting multiple MIDI notes at once
 */
class DeleteMultipleMidiNotesCommand : public MidiEditCommand {
  public:
    DeleteMultipleMidiNotesCommand(ClipId clipId, std::vector<size_t> noteIndices);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Delete MIDI Notes";
    }

  private:
    ClipId clipId_;
    std::vector<size_t> noteIndices_;  // Original indices (sorted descending for removal)
    std::vector<std::pair<size_t, MidiNote>> deleted_;  // {originalIndex, note} for undo
    bool executed_ = false;
};

/**
 * @brief Command for adding multiple MIDI notes at once (used by paste/duplicate)
 */
class AddMultipleMidiNotesCommand : public MidiEditCommand {
  public:
    AddMultipleMidiNotesCommand(ClipId clipId, std::vector<MidiNote> notes,
                                juce::String description);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return description_;
    }

    const std::vector<size_t>& getInsertedIndices() const {
        return insertedIndices_;
    }

  private:
    ClipId clipId_;
    std::vector<MidiNote> notes_;
    juce::String description_;
    std::vector<size_t> insertedIndices_;  // Indices of inserted notes after execute
    bool executed_ = false;
};

/**
 * @brief Command for slicing selected MIDI notes into equal subdivisions.
 */
class SliceMidiNotesCommand : public MidiEditCommand {
  public:
    SliceMidiNotesCommand(ClipId clipId, std::vector<size_t> noteIndices, int subdivisions);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Slice MIDI Notes";
    }

    const std::vector<size_t>& getSlicedNoteIndices() const {
        return slicedNoteIndices_;
    }

  private:
    ClipId clipId_;
    std::vector<size_t> noteIndices_;
    int subdivisions_;
    std::vector<MidiNote> originalNotes_;
    std::vector<size_t> slicedNoteIndices_;
    bool executed_ = false;
};

/**
 * @brief Command for transposing all notes in a MIDI clip by a given number of semitones
 */
class TransposeMidiClipCommand : public MidiEditCommand {
  public:
    TransposeMidiClipCommand(ClipId clipId, int semitones);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Transpose MIDI Clip";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    int semitones_;
    std::vector<int> oldNoteNumbers_;
    bool executed_ = false;
};

// ============================================================================
// MIDI CC Commands
// ============================================================================

/**
 * @brief Command for adding a MIDI CC event to a clip
 */
class AddMidiCCEventCommand : public MidiEditCommand {
  public:
    AddMidiCCEventCommand(ClipId clipId, MidiCCData event);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add MIDI CC Event";
    }

  private:
    ClipId clipId_;
    MidiCCData event_;
    bool executed_ = false;
};

/**
 * @brief Command for editing a MIDI CC event value
 */
class EditMidiCCEventCommand : public MidiEditCommand {
  public:
    EditMidiCCEventCommand(ClipId clipId, size_t eventIndex, int newValue);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Edit MIDI CC Event";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t eventIndex_;
    int oldValue_;
    int newValue_;
    bool executed_ = false;
};

/**
 * @brief Command for deleting a MIDI CC event
 */
class DeleteMidiCCEventCommand : public MidiEditCommand {
  public:
    DeleteMidiCCEventCommand(ClipId clipId, size_t eventIndex);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Delete MIDI CC Event";
    }

  private:
    ClipId clipId_;
    size_t eventIndex_;
    MidiCCData deletedEvent_;
    bool executed_ = false;
};

/**
 * @brief Command for batch-adding MIDI CC events (freehand draw)
 */
class DrawMidiCCEventsCommand : public MidiEditCommand {
  public:
    DrawMidiCCEventsCommand(ClipId clipId, std::vector<MidiCCData> events);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Draw MIDI CC Events";
    }

  private:
    ClipId clipId_;
    std::vector<MidiCCData> events_;
    size_t insertStartIndex_ = 0;
    bool executed_ = false;
};

/**
 * @brief Command for moving a MIDI CC event (change beat position and/or value)
 */
class MoveMidiCCEventCommand : public MidiEditCommand {
  public:
    MoveMidiCCEventCommand(ClipId clipId, size_t eventIndex, double newBeatPosition, int newValue);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Move MIDI CC Event";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t eventIndex_;
    double oldBeatPosition_;
    double newBeatPosition_;
    int oldValue_;
    int newValue_;
    bool executed_ = false;
};

/**
 * @brief Command for moving a MIDI pitch bend event (change beat position and/or value)
 */
class MoveMidiPitchBendEventCommand : public MidiEditCommand {
  public:
    MoveMidiPitchBendEventCommand(ClipId clipId, size_t eventIndex, double newBeatPosition,
                                  int newValue);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Move Pitch Bend Event";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t eventIndex_;
    double oldBeatPosition_;
    double newBeatPosition_;
    int oldValue_;
    int newValue_;
    bool executed_ = false;
};

/**
 * @brief Command for deleting multiple MIDI CC events at once
 */
class DeleteMultipleMidiCCEventsCommand : public MidiEditCommand {
  public:
    DeleteMultipleMidiCCEventsCommand(ClipId clipId, std::vector<size_t> eventIndices);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Delete MIDI CC Events";
    }

  private:
    ClipId clipId_;
    std::vector<size_t> eventIndices_;
    std::vector<std::pair<size_t, MidiCCData>> deleted_;
    bool executed_ = false;
};

// ============================================================================
// MIDI Pitch Bend Commands
// ============================================================================

/**
 * @brief Command for adding a MIDI pitch bend event to a clip
 */
class AddMidiPitchBendEventCommand : public MidiEditCommand {
  public:
    AddMidiPitchBendEventCommand(ClipId clipId, MidiPitchBendData event);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Add Pitch Bend Event";
    }

  private:
    ClipId clipId_;
    MidiPitchBendData event_;
    bool executed_ = false;
};

/**
 * @brief Command for editing a MIDI pitch bend event value
 */
class EditMidiPitchBendEventCommand : public MidiEditCommand {
  public:
    EditMidiPitchBendEventCommand(ClipId clipId, size_t eventIndex, int newValue);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Edit Pitch Bend Event";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t eventIndex_;
    int oldValue_;
    int newValue_;
    bool executed_ = false;
};

/**
 * @brief Command for deleting a MIDI pitch bend event
 */
class DeleteMidiPitchBendEventCommand : public MidiEditCommand {
  public:
    DeleteMidiPitchBendEventCommand(ClipId clipId, size_t eventIndex);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Delete Pitch Bend Event";
    }

  private:
    ClipId clipId_;
    size_t eventIndex_;
    MidiPitchBendData deletedEvent_;
    bool executed_ = false;
};

/**
 * @brief Command for batch-adding MIDI pitch bend events (freehand draw)
 */
class DrawMidiPitchBendEventsCommand : public MidiEditCommand {
  public:
    DrawMidiPitchBendEventsCommand(ClipId clipId, std::vector<MidiPitchBendData> events);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Draw Pitch Bend Events";
    }

  private:
    ClipId clipId_;
    std::vector<MidiPitchBendData> events_;
    size_t insertStartIndex_ = 0;
    bool executed_ = false;
};

/**
 * @brief Command for deleting multiple MIDI pitch bend events at once
 */
class DeleteMultipleMidiPitchBendEventsCommand : public MidiEditCommand {
  public:
    DeleteMultipleMidiPitchBendEventsCommand(ClipId clipId, std::vector<size_t> eventIndices);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Delete Pitch Bend Events";
    }

  private:
    ClipId clipId_;
    std::vector<size_t> eventIndices_;
    std::vector<std::pair<size_t, MidiPitchBendData>> deleted_;
    bool executed_ = false;
};

// ============================================================================
// MIDI CC/PB Curve Shape Commands
// ============================================================================

/**
 * @brief Command for setting tension on a MIDI CC event
 */
class SetMidiCCEventTensionCommand : public MidiEditCommand {
  public:
    SetMidiCCEventTensionCommand(ClipId clipId, size_t eventIndex, double tension);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set CC Event Tension";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t eventIndex_;
    double oldTension_;
    double newTension_;
    bool executed_ = false;
};

/**
 * @brief Command for setting bezier handles on a MIDI CC event
 */
class SetMidiCCEventHandlesCommand : public MidiEditCommand {
  public:
    SetMidiCCEventHandlesCommand(ClipId clipId, size_t eventIndex, MidiCurveHandle inHandle,
                                 MidiCurveHandle outHandle);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set CC Event Handles";
    }

  private:
    ClipId clipId_;
    size_t eventIndex_;
    MidiCurveHandle oldInHandle_;
    MidiCurveHandle oldOutHandle_;
    MidiCurveHandle newInHandle_;
    MidiCurveHandle newOutHandle_;
    bool executed_ = false;
};

/**
 * @brief Command for setting tension on a MIDI pitch bend event
 */
class SetMidiPitchBendEventTensionCommand : public MidiEditCommand {
  public:
    SetMidiPitchBendEventTensionCommand(ClipId clipId, size_t eventIndex, double tension);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Pitch Bend Tension";
    }

    bool canMergeWith(const UndoableCommand* other) const override;
    void mergeFrom(const UndoableCommand* other) override;

  private:
    ClipId clipId_;
    size_t eventIndex_;
    double oldTension_;
    double newTension_;
    bool executed_ = false;
};

/**
 * @brief Command for setting bezier handles on a MIDI pitch bend event
 */
class SetMidiPitchBendEventHandlesCommand : public MidiEditCommand {
  public:
    SetMidiPitchBendEventHandlesCommand(ClipId clipId, size_t eventIndex, MidiCurveHandle inHandle,
                                        MidiCurveHandle outHandle);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Set Pitch Bend Handles";
    }

  private:
    ClipId clipId_;
    size_t eventIndex_;
    MidiCurveHandle oldInHandle_;
    MidiCurveHandle oldOutHandle_;
    MidiCurveHandle newInHandle_;
    MidiCurveHandle newOutHandle_;
    bool executed_ = false;
};

/**
 * @brief Command for setting chordGroup IDs on multiple notes (used by chord detection)
 */
class SetNoteChordGroupsCommand : public MidiEditCommand {
  public:
    SetNoteChordGroupsCommand(ClipId clipId, std::vector<std::pair<size_t, int>> noteGroups)
        : MidiEditCommand(clipId), clipId_(clipId), newGroups_(std::move(noteGroups)) {}

    void apply() override {
        auto* clip = ClipManager::getInstance().getClip(clipId_);
        if (!clip)
            return;

        oldGroups_.clear();
        oldGroups_.reserve(newGroups_.size());
        for (const auto& [idx, group] : newGroups_) {
            if (idx < clip->midiNotes.size()) {
                oldGroups_.emplace_back(idx, clip->midiNotes[idx].chordGroup);
                clip->midiNotes[idx].chordGroup = group;
            }
        }
        ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
    }

    void undo() override {
        auto* clip = ClipManager::getInstance().getClip(clipId_);
        if (!clip)
            return;

        for (const auto& [idx, group] : oldGroups_) {
            if (idx < clip->midiNotes.size())
                clip->midiNotes[idx].chordGroup = group;
        }
        ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
    }

    juce::String getDescription() const override {
        return "Set chord groups";
    }

  private:
    ClipId clipId_;
    std::vector<std::pair<size_t, int>> newGroups_;  // {noteIndex, newChordGroup}
    std::vector<std::pair<size_t, int>>
        oldGroups_;  // {noteIndex, oldChordGroup} captured on execute
};

/**
 * @brief Writes what a clip's time bend plays into its notes and turns the bend off; one step.
 */
class BakeClipTimeBendCommand : public ClipEditCommand {
  public:
    BakeClipTimeBendCommand(ClipId clipId, double beatsPerBar);

    void apply() override;
    void undo() override;
    juce::String getDescription() const override {
        return "Bake Time Bend";
    }

  private:
    ClipId clipId_;
    double beatsPerBar_;
    std::optional<MidiEventState> before_, after_;
    sdk::sequencer::TimeBend bendBefore_;
};

}  // namespace magda
