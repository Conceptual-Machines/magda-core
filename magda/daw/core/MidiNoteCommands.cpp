// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MidiNoteCommands.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>

#include "ClipOperations.hpp"
#include "ClipTimeBend.hpp"

namespace magda {

namespace {

/// A note's expression lane cut at @p offset: the head keeps what is before it,
/// the tail what is from it on, moved to its own start.
template <typename Point>
void splitLane(const std::vector<Point>& lane, double offset, std::vector<Point>& head,
               std::vector<Point>& tail) {
    head.clear();
    tail.clear();
    for (auto point : lane) {
        if (point.beat < offset) {
            head.push_back(point);
        } else {
            point.beat -= offset;
            tail.push_back(point);
        }
    }
}

/// @p follower's lane, @p offset beats in, merged into @p lane.
template <typename Point>
void joinLane(std::vector<Point>& lane, const std::vector<Point>& follower, double offset) {
    for (auto point : follower) {
        point.beat += offset;
        lane.push_back(point);
    }
    std::ranges::sort(lane, {}, &Point::beat);
}

}  // namespace

SetMidiEventStateCommand::SetMidiEventStateCommand(ClipId clipId, MidiEventState before,
                                                   MidiEventState after, juce::String description)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      before_(std::move(before)),
      after_(std::move(after)),
      description_(std::move(description)) {}

void SetMidiEventStateCommand::apply() {
    executed_ = ClipManager::getInstance().replaceMidiEventState(clipId_, after_);
}

void SetMidiEventStateCommand::undo() {
    if (!executed_)
        return;
    // Ids stay allocated after an undo, as the note commands leave them (#3523).
    auto& clipManager = ClipManager::getInstance();
    auto restored = before_;
    if (const auto* clip = clipManager.getClip(clipId_))
        restored.nextEventId = std::max(restored.nextEventId, clip->midiEventState().nextEventId);
    clipManager.replaceMidiEventState(clipId_, restored);
    executed_ = false;
}

std::optional<MidiEventState> splitMidiNoteAt(const MidiEventState& state, size_t noteIndex,
                                              double splitBeat) {
    constexpr double kEpsilon = 1e-9;
    if (noteIndex >= state.notes.size())
        return std::nullopt;
    const auto& note = state.notes[noteIndex];
    const double offset = splitBeat - note.startBeat;
    if (offset <= kEpsilon || offset >= note.lengthBeats - kEpsilon)
        return std::nullopt;

    auto head = note;
    head.lengthBeats = offset;
    auto tail = note;
    tail.startBeat = splitBeat;
    tail.lengthBeats = note.lengthBeats - offset;
    tail.id = INVALID_EVENT_ID;
    splitLane(note.pitchExpression, offset, head.pitchExpression, tail.pitchExpression);
    splitLane(note.timbreExpression, offset, head.timbreExpression, tail.timbreExpression);
    splitLane(note.pressureExpression, offset, head.pressureExpression, tail.pressureExpression);

    auto after = state;
    tail.id = after.nextEventId++;
    after.notes[noteIndex] = head;
    after.notes.insert(after.notes.begin() + static_cast<std::ptrdiff_t>(noteIndex) + 1, tail);
    return after;
}

bool allMidiNotesMuted(const MidiEventState& state, const std::vector<size_t>& noteIndices) {
    return !noteIndices.empty() && std::ranges::all_of(noteIndices, [&](size_t i) {
        return i < state.notes.size() && state.notes[i].muted;
    });
}

std::optional<MidiEventState> setMidiNotesMuted(const MidiEventState& state,
                                                const std::vector<size_t>& noteIndices,
                                                bool muted) {
    auto after = state;
    bool changed = false;
    for (const auto index : noteIndices)
        if (index < after.notes.size() && after.notes[index].muted != muted) {
            after.notes[index].muted = muted;
            changed = true;
        }
    if (!changed)
        return std::nullopt;
    return after;
}

void setMidiNotesMutedWithUndo(ClipId clipId, const std::vector<size_t>& noteIndices, bool muted) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isMidi())
        return;
    auto before = clip->midiEventState();
    if (auto after = setMidiNotesMuted(before, noteIndices, muted))
        UndoManager::getInstance().executeCommand(std::make_unique<SetMidiEventStateCommand>(
            clipId, std::move(before), std::move(*after), muted ? "Mute Notes" : "Unmute Notes"));
}

std::optional<MidiEventState> setMidiNotesRackChannel(const MidiEventState& state,
                                                      const std::vector<size_t>& noteIndices,
                                                      int rackChannel) {
    auto after = state;
    bool changed = false;
    for (const auto index : noteIndices)
        if (index < after.notes.size() && after.notes[index].rackChannel != rackChannel) {
            after.notes[index].rackChannel = rackChannel;
            changed = true;
        }
    if (!changed)
        return std::nullopt;
    return after;
}

void setMidiNotesRackChannelWithUndo(ClipId clipId, const std::vector<size_t>& noteIndices,
                                     int rackChannel) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isMidi())
        return;
    auto before = clip->midiEventState();
    if (auto after = setMidiNotesRackChannel(before, noteIndices, rackChannel))
        UndoManager::getInstance().executeCommand(std::make_unique<SetMidiEventStateCommand>(
            clipId, std::move(before), std::move(*after), "Move Notes to Channel"));
}

std::vector<size_t> copyMidiNotesToRackChannelWithUndo(ClipId clipId,
                                                       const std::vector<size_t>& noteIndices,
                                                       int rackChannel) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isMidi())
        return {};
    std::vector<MidiNote> copies;
    for (const auto index : noteIndices)
        if (index < clip->midiNotes.size()) {
            auto& copy = copies.emplace_back(clip->midiNotes[index]);
            copy.id = INVALID_EVENT_ID;
            copy.rackChannel = rackChannel;
        }
    if (copies.empty())
        return {};
    auto command = std::make_unique<AddMultipleMidiNotesCommand>(clipId, std::move(copies),
                                                                 "Copy Notes to Channel");
    auto* added = command.get();
    UndoManager::getInstance().executeCommand(std::move(command));
    return added->getInsertedIndices();
}

MidiNote resizedMidiNote(MidiNote note, double lengthDelta, bool fromStart) {
    constexpr double kMinLengthBeats = ClipOperations::MIN_MIDI_NOTE_LENGTH_BEATS;
    const double endBeat = note.startBeat + note.lengthBeats;
    note.lengthBeats = std::max(kMinLengthBeats, note.lengthBeats + lengthDelta);
    if (fromStart) {
        note.startBeat = std::max(0.0, endBeat - note.lengthBeats);
        note.lengthBeats = std::max(kMinLengthBeats, endBeat - note.startBeat);
    }
    return note;
}

void resizeMidiNotesWithUndo(ClipId clipId, const std::vector<size_t>& noteIndices,
                             double lengthDelta, bool fromStart) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isMidi())
        return;
    auto before = clip->midiEventState();
    auto after = before;
    for (const auto index : noteIndices)
        if (index < after.notes.size())
            after.notes[index] = resizedMidiNote(before.notes[index], lengthDelta, fromStart);
    if (after == before)
        return;
    UndoManager::getInstance().executeCommand(std::make_unique<SetMidiEventStateCommand>(
        clipId, std::move(before), std::move(after), "Resize Notes"));
}

std::optional<MidiEventState> glueMidiNoteToNext(const MidiEventState& state, size_t noteIndex) {
    if (noteIndex >= state.notes.size())
        return std::nullopt;
    const auto& note = state.notes[noteIndex];

    std::optional<size_t> next;
    for (size_t i = 0; i < state.notes.size(); ++i) {
        const auto& other = state.notes[i];
        if (i == noteIndex || other.noteNumber != note.noteNumber ||
            other.rackChannel != note.rackChannel || other.startBeat < note.startBeat)
            continue;
        if (!next || other.startBeat < state.notes[*next].startBeat)
            next = i;
    }
    if (!next)
        return std::nullopt;

    const auto& follower = state.notes[*next];
    auto after = state;
    auto& joined = after.notes[noteIndex];
    const double offset = follower.startBeat - note.startBeat;
    joined.lengthBeats = std::max(note.lengthBeats, offset + follower.lengthBeats);
    joinLane(joined.pitchExpression, follower.pitchExpression, offset);
    joinLane(joined.timbreExpression, follower.timbreExpression, offset);
    joinLane(joined.pressureExpression, follower.pressureExpression, offset);
    after.notes.erase(after.notes.begin() + static_cast<std::ptrdiff_t>(*next));
    return after;
}

std::vector<std::pair<size_t, double>> computeLegatoNoteLengths(
    const ClipInfo& clip, const std::vector<size_t>& noteIndices) {
    constexpr double kEpsilon = 1e-9;
    std::vector<std::pair<size_t, double>> result;
    if (!clip.isMidi())
        return result;

    struct Entry {
        size_t index;
        double start;
        double length;
    };
    std::vector<Entry> notes;
    notes.reserve(noteIndices.size());
    for (size_t index : noteIndices) {
        if (index < clip.midiNotes.size())
            notes.push_back(
                {index, clip.midiNotes[index].startBeat, clip.midiNotes[index].lengthBeats});
    }
    if (notes.size() < 2)
        return result;

    // Distinct onsets, sorted, so each note can find the next note that starts
    // strictly after it (chord-mates on the same onset share the same target).
    std::vector<double> onsets;
    onsets.reserve(notes.size());
    for (const auto& n : notes)
        onsets.push_back(n.start);
    std::sort(onsets.begin(), onsets.end());
    onsets.erase(std::unique(onsets.begin(), onsets.end(),
                             [](double a, double b) { return std::abs(a - b) < kEpsilon; }),
                 onsets.end());

    for (const auto& n : notes) {
        auto next = std::upper_bound(onsets.begin(), onsets.end(), n.start + kEpsilon);
        if (next == onsets.end())
            continue;  // trailing note: nothing follows, leave its length alone
        const double newLength = *next - n.start;
        if (newLength > kEpsilon && std::abs(newLength - n.length) > kEpsilon)
            result.emplace_back(n.index, newLength);
    }
    return result;
}

// ============================================================================
// AddMidiNoteCommand
// ============================================================================

AddMidiNoteCommand::AddMidiNoteCommand(ClipId clipId, double startBeat, int noteNumber,
                                       double lengthBeats, int velocity)
    : MidiEditCommand(clipId), clipId_(clipId) {
    note_.startBeat = startBeat;
    note_.noteNumber = noteNumber;
    note_.lengthBeats = lengthBeats;
    note_.velocity = velocity;
}

AddMidiNoteCommand::AddMidiNoteCommand(ClipId clipId, MidiNote note)
    : MidiEditCommand(clipId), clipId_(clipId), note_(std::move(note)) {}

void AddMidiNoteCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip) {
        DBG("AddMidiNoteCommand: clip " + juce::String(clipId_) + " NOT FOUND - note dropped");
        return;
    }
    if (!clip->isMidi()) {
        DBG("AddMidiNoteCommand: clip " + juce::String(clipId_) +
            " type=" + juce::String(static_cast<int>(clip->getType())) + " != MIDI - note dropped");
        return;
    }

    size_t oldSize = clip->midiNotes.size();
    if (!clipManager.addMidiNote(clipId_, note_) || clip->midiNotes.size() <= oldSize)
        return;

    insertedIndex_ = oldSize;
    note_.id = clip->midiNotes[insertedIndex_].id;
    executed_ = true;
}

void AddMidiNoteCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    clipManager.removeMidiNote(clipId_, static_cast<int>(insertedIndex_));
}

// ============================================================================
// MoveMidiNoteCommand
// ============================================================================

MoveMidiNoteCommand::MoveMidiNoteCommand(ClipId clipId, size_t noteIndex, double newStartBeat,
                                         int newNoteNumber)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      noteIndex_(noteIndex),
      newStartBeat_(newStartBeat),
      newNoteNumber_(newNoteNumber) {
    // Capture old values
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && noteIndex_ < clip->midiNotes.size()) {
        oldStartBeat_ = clip->midiNotes[noteIndex_].startBeat;
        oldNoteNumber_ = clip->midiNotes[noteIndex_].noteNumber;
    }
}

void MoveMidiNoteCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size()) {
        return;
    }

    auto movedNote = clip->midiNotes[noteIndex_];
    movedNote.startBeat = newStartBeat_;
    movedNote.noteNumber = newNoteNumber_;
    ClipOperations::normaliseMidiNote(movedNote);

    clip->midiNotes[noteIndex_] = movedNote;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void MoveMidiNoteCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size()) {
        return;
    }

    clip->midiNotes[noteIndex_].startBeat = oldStartBeat_;
    clip->midiNotes[noteIndex_].noteNumber = oldNoteNumber_;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool MoveMidiNoteCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* otherMove = dynamic_cast<const MoveMidiNoteCommand*>(other);
    return otherMove && otherMove->clipId_ == clipId_ && otherMove->noteIndex_ == noteIndex_;
}

void MoveMidiNoteCommand::mergeFrom(const UndoableCommand* other) {
    const auto* otherMove = dynamic_cast<const MoveMidiNoteCommand*>(other);
    if (otherMove) {
        newStartBeat_ = otherMove->newStartBeat_;
        newNoteNumber_ = otherMove->newNoteNumber_;
    }
}

// ============================================================================
// ResizeMidiNoteCommand
// ============================================================================

ResizeMidiNoteCommand::ResizeMidiNoteCommand(ClipId clipId, size_t noteIndex, double newLengthBeats)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      noteIndex_(noteIndex),
      newLengthBeats_(newLengthBeats) {
    // Capture old value
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && noteIndex_ < clip->midiNotes.size()) {
        oldLengthBeats_ = clip->midiNotes[noteIndex_].lengthBeats;
    }
}

void ResizeMidiNoteCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size()) {
        return;
    }

    auto resizedNote = clip->midiNotes[noteIndex_];
    resizedNote.lengthBeats = newLengthBeats_;
    ClipOperations::normaliseMidiNote(resizedNote);

    clip->midiNotes[noteIndex_] = resizedNote;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void ResizeMidiNoteCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size()) {
        return;
    }

    clip->midiNotes[noteIndex_].lengthBeats = oldLengthBeats_;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool ResizeMidiNoteCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* otherResize = dynamic_cast<const ResizeMidiNoteCommand*>(other);
    return otherResize && otherResize->clipId_ == clipId_ && otherResize->noteIndex_ == noteIndex_;
}

void ResizeMidiNoteCommand::mergeFrom(const UndoableCommand* other) {
    const auto* otherResize = dynamic_cast<const ResizeMidiNoteCommand*>(other);
    if (otherResize) {
        newLengthBeats_ = otherResize->newLengthBeats_;
    }
}

// ============================================================================
// DeleteMidiNoteCommand
// ============================================================================

DeleteMidiNoteCommand::DeleteMidiNoteCommand(ClipId clipId, size_t noteIndex)
    : MidiEditCommand(clipId), clipId_(clipId), noteIndex_(noteIndex) {
    // Capture note data for undo
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && noteIndex_ < clip->midiNotes.size()) {
        deletedNote_ = clip->midiNotes[noteIndex_];
    }
}

void DeleteMidiNoteCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size()) {
        return;
    }

    deletedNote_ = clip->midiNotes[noteIndex_];
    const auto oldSize = clip->midiNotes.size();
    clipManager.removeMidiNote(clipId_, static_cast<int>(noteIndex_));
    executed_ = clip->midiNotes.size() + 1 == oldSize;
}

void DeleteMidiNoteCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Re-insert at original position (or at end if index is now out of range)
    size_t insertPos = std::min(noteIndex_, clip->midiNotes.size());
    clip->midiNotes.insert(clip->midiNotes.begin() + static_cast<std::ptrdiff_t>(insertPos),
                           deletedNote_);

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// SetMidiNoteVelocityCommand
// ============================================================================

SetMidiNoteVelocityCommand::SetMidiNoteVelocityCommand(ClipId clipId, size_t noteIndex,
                                                       int newVelocity)
    : MidiEditCommand(clipId), clipId_(clipId), noteIndex_(noteIndex), newVelocity_(newVelocity) {
    // Capture old value
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && noteIndex_ < clip->midiNotes.size()) {
        oldVelocity_ = clip->midiNotes[noteIndex_].velocity;
    }
}

void SetMidiNoteVelocityCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size()) {
        return;
    }

    clip->midiNotes[noteIndex_].velocity = newVelocity_;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void SetMidiNoteVelocityCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size()) {
        return;
    }

    clip->midiNotes[noteIndex_].velocity = oldVelocity_;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool SetMidiNoteVelocityCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* otherVelocity = dynamic_cast<const SetMidiNoteVelocityCommand*>(other);
    return otherVelocity && otherVelocity->clipId_ == clipId_ &&
           otherVelocity->noteIndex_ == noteIndex_;
}

void SetMidiNoteVelocityCommand::mergeFrom(const UndoableCommand* other) {
    const auto* otherVelocity = dynamic_cast<const SetMidiNoteVelocityCommand*>(other);
    if (otherVelocity) {
        newVelocity_ = otherVelocity->newVelocity_;
    }
}

// ============================================================================
// SetMultipleMidiNoteVelocitiesCommand
// ============================================================================

SetMultipleMidiNoteVelocitiesCommand::SetMultipleMidiNoteVelocitiesCommand(
    ClipId clipId, const std::vector<Entry>& entries)
    : MidiEditCommand(clipId), clipId_(clipId) {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    for (const auto& e : entries) {
        int oldVelocity = 100;
        if (clip && e.noteIndex < clip->midiNotes.size())
            oldVelocity = clip->midiNotes[e.noteIndex].velocity;
        entries_.push_back({e.noteIndex, oldVelocity, e.newVelocity});
    }
}

void SetMultipleMidiNoteVelocitiesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    for (const auto& e : entries_)
        if (e.noteIndex < clip->midiNotes.size())
            clip->midiNotes[e.noteIndex].velocity = e.newVelocity;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void SetMultipleMidiNoteVelocitiesCommand::undo() {
    if (!executed_)
        return;

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    for (const auto& e : entries_)
        if (e.noteIndex < clip->midiNotes.size())
            clip->midiNotes[e.noteIndex].velocity = e.oldVelocity;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool SetMultipleMidiNoteVelocitiesCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* o = dynamic_cast<const SetMultipleMidiNoteVelocitiesCommand*>(other);
    if (!o || o->clipId_ != clipId_ || o->entries_.size() != entries_.size())
        return false;
    // Same note set (same order, which the gesture builds deterministically).
    return std::ranges::equal(entries_, o->entries_, {}, &Applied::noteIndex, &Applied::noteIndex);
}

void SetMultipleMidiNoteVelocitiesCommand::mergeFrom(const UndoableCommand* other) {
    const auto* o = dynamic_cast<const SetMultipleMidiNoteVelocitiesCommand*>(other);
    if (!o || o->entries_.size() != entries_.size())
        return;
    // Keep our captured old velocities; adopt the newer target velocities.
    for (size_t i = 0; i < entries_.size(); ++i)
        entries_[i].newVelocity = o->entries_[i].newVelocity;
}

void adjustMidiNoteVelocities(ClipId clipId, const std::vector<size_t>& noteIndices, int delta) {
    if (noteIndices.empty() || delta == 0)
        return;
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (!clip || !clip->isMidi())
        return;

    std::vector<SetMultipleMidiNoteVelocitiesCommand::Entry> entries;
    for (size_t idx : noteIndices) {
        if (idx >= clip->midiNotes.size())
            continue;
        const int newVelocity = juce::jlimit(1, 127, clip->midiNotes[idx].velocity + delta);
        entries.push_back({idx, newVelocity});
    }
    if (entries.empty())
        return;

    UndoManager::getInstance().executeCommand(
        std::make_unique<SetMultipleMidiNoteVelocitiesCommand>(clipId, std::move(entries)));
}

// ============================================================================
// SetNotePitchExpressionCommand
// ============================================================================

SetNotePitchExpressionCommand::SetNotePitchExpressionCommand(
    ClipId clipId, size_t noteIndex, std::vector<MidiPitchExpressionPoint> newPoints)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      noteIndex_(noteIndex),
      newPoints_(std::move(newPoints)) {}

void SetNotePitchExpressionCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size())
        return;

    if (!executed_)
        oldPoints_ = clip->midiNotes[noteIndex_].pitchExpression;

    clipManager.setMidiNotePitchExpression(clipId_, noteIndex_, newPoints_);
    executed_ = true;
}

void SetNotePitchExpressionCommand::undo() {
    if (!executed_)
        return;

    ClipManager::getInstance().setMidiNotePitchExpression(clipId_, noteIndex_, oldPoints_);
}

// ============================================================================
// SetNoteExpressionCommand
// ============================================================================

SetNoteExpressionCommand::SetNoteExpressionCommand(ClipId clipId, size_t noteIndex,
                                                   NoteExpression dimension,
                                                   std::vector<MidiNoteExpressionPoint> newPoints)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      noteIndex_(noteIndex),
      dimension_(dimension),
      newPoints_(std::move(newPoints)) {}

void SetNoteExpressionCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || noteIndex_ >= clip->midiNotes.size())
        return;

    if (!executed_)
        oldPoints_ = expressionLane(clip->midiNotes[noteIndex_], dimension_);

    clipManager.setMidiNoteExpression(clipId_, noteIndex_, dimension_, newPoints_);
    executed_ = true;
}

void SetNoteExpressionCommand::undo() {
    if (!executed_)
        return;

    ClipManager::getInstance().setMidiNoteExpression(clipId_, noteIndex_, dimension_, oldPoints_);
}

// ============================================================================
// SetMultipleNoteVelocitiesCommand
// ============================================================================

SetMultipleNoteVelocitiesCommand::SetMultipleNoteVelocitiesCommand(
    ClipId clipId, std::vector<std::pair<size_t, int>> noteVelocities)
    : MidiEditCommand(clipId), clipId_(clipId), newVelocities_(std::move(noteVelocities)) {}

void SetMultipleNoteVelocitiesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Capture old velocities on first execute
    if (!executed_) {
        oldVelocities_.clear();
        oldVelocities_.reserve(newVelocities_.size());
        for (const auto& [index, newVel] : newVelocities_) {
            if (index < clip->midiNotes.size()) {
                oldVelocities_.emplace_back(index, clip->midiNotes[index].velocity);
            }
        }
    }

    // Apply new velocities
    for (const auto& [index, newVel] : newVelocities_) {
        if (index < clip->midiNotes.size()) {
            clip->midiNotes[index].velocity = newVel;
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void SetMultipleNoteVelocitiesCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Restore old velocities
    for (const auto& [index, oldVel] : oldVelocities_) {
        if (index < clip->midiNotes.size()) {
            clip->midiNotes[index].velocity = oldVel;
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// MoveMultipleMidiNotesCommand
// ============================================================================

MoveMultipleMidiNotesCommand::MoveMultipleMidiNotesCommand(ClipId clipId,
                                                           std::vector<NoteMove> moves)
    : MidiEditCommand(clipId), clipId_(clipId), moves_(std::move(moves)) {}

void MoveMultipleMidiNotesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Capture old values on first execute
    if (!executed_) {
        oldValues_.clear();
        oldValues_.reserve(moves_.size());
        for (const auto& move : moves_) {
            if (move.noteIndex < clip->midiNotes.size()) {
                oldValues_.push_back({move.noteIndex, clip->midiNotes[move.noteIndex].startBeat,
                                      clip->midiNotes[move.noteIndex].noteNumber});
            }
        }
    }

    // Apply moves
    for (const auto& move : moves_) {
        if (move.noteIndex < clip->midiNotes.size()) {
            auto movedNote = clip->midiNotes[move.noteIndex];
            movedNote.startBeat = move.newStartBeat;
            movedNote.noteNumber = move.newNoteNumber;
            ClipOperations::normaliseMidiNote(movedNote);
            clip->midiNotes[move.noteIndex] = movedNote;
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void MoveMultipleMidiNotesCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Restore old values
    for (const auto& oldValue : oldValues_) {
        size_t index = oldValue.noteIndex;
        if (index < clip->midiNotes.size()) {
            clip->midiNotes[index].startBeat = oldValue.startBeat;
            clip->midiNotes[index].noteNumber = oldValue.noteNumber;
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// ResizeMultipleMidiNotesCommand
// ============================================================================

ResizeMultipleMidiNotesCommand::ResizeMultipleMidiNotesCommand(
    ClipId clipId, std::vector<std::pair<size_t, double>> noteLengths)
    : MidiEditCommand(clipId), clipId_(clipId), newLengths_(std::move(noteLengths)) {}

void ResizeMultipleMidiNotesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Capture old lengths on first execute
    if (!executed_) {
        oldLengths_.clear();
        oldLengths_.reserve(newLengths_.size());
        for (const auto& [index, newLen] : newLengths_) {
            if (index < clip->midiNotes.size()) {
                oldLengths_.emplace_back(index, clip->midiNotes[index].lengthBeats);
            }
        }
    }

    // Apply new lengths
    for (const auto& [index, newLen] : newLengths_) {
        if (index < clip->midiNotes.size()) {
            auto resizedNote = clip->midiNotes[index];
            resizedNote.lengthBeats = newLen;
            ClipOperations::normaliseMidiNote(resizedNote);
            clip->midiNotes[index] = resizedNote;
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void ResizeMultipleMidiNotesCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Restore old lengths
    for (const auto& [index, oldLen] : oldLengths_) {
        if (index < clip->midiNotes.size()) {
            clip->midiNotes[index].lengthBeats = oldLen;
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// MoveMidiNoteBetweenClipsCommand
// ============================================================================

MoveMidiNoteBetweenClipsCommand::MoveMidiNoteBetweenClipsCommand(ClipId sourceClipId,
                                                                 size_t noteIndex,
                                                                 ClipId destClipId,
                                                                 double newStartBeat,
                                                                 int newNoteNumber)
    : MidiEditCommand(sourceClipId),
      sourceClipId_(sourceClipId),
      destClipId_(destClipId),
      sourceNoteIndex_(noteIndex),
      newStartBeat_(newStartBeat),
      newNoteNumber_(newNoteNumber) {
    events().watch(destClipId_);
    // Capture the note being moved
    const auto* sourceClip = ClipManager::getInstance().getClip(sourceClipId_);
    if (sourceClip && sourceNoteIndex_ < sourceClip->midiNotes.size()) {
        movedNote_ = sourceClip->midiNotes[sourceNoteIndex_];
    }
}

void MoveMidiNoteBetweenClipsCommand::apply() {
    auto& clipManager = ClipManager::getInstance();

    // Get source clip
    auto* sourceClip = clipManager.getClip(sourceClipId_);
    if (!sourceClip || !sourceClip->isMidi() || sourceNoteIndex_ >= sourceClip->midiNotes.size()) {
        DBG("MoveMidiNoteBetweenClipsCommand::execute() - validation failed");
        return;
    }

    // Get destination clip
    auto* destClip = clipManager.getClip(destClipId_);
    if (!destClip || !destClip->isMidi()) {
        DBG("MoveMidiNoteBetweenClipsCommand::execute() - dest clip validation failed");
        return;
    }

    DBG("MoveMidiNoteBetweenClipsCommand::execute() - moving note from clip "
        << sourceClipId_ << " (index " << sourceNoteIndex_ << ") to clip " << destClipId_);
    DBG("  Source clip has " << sourceClip->midiNotes.size() << " notes before removal");

    // Create new note for destination clip
    MidiNote newNote = movedNote_;
    newNote.startBeat = newStartBeat_;
    newNote.noteNumber = newNoteNumber_;
    ClipOperations::normaliseMidiNote(newNote);

    size_t oldDestSize = destClip->midiNotes.size();
    if (!clipManager.addMidiNote(destClipId_, newNote) || destClip->midiNotes.size() <= oldDestSize)
        return;
    destNoteIndex_ = destClip->midiNotes.size() - 1;
    DBG("  Dest clip now has " << destClip->midiNotes.size() << " notes");

    // Remove from source clip only after destination insertion succeeded.
    clipManager.removeMidiNote(sourceClipId_, static_cast<int>(sourceNoteIndex_));
    DBG("  Source clip has " << sourceClip->midiNotes.size() << " notes after removal");

    executed_ = true;
}

void MoveMidiNoteBetweenClipsCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();

    // Remove from destination clip
    clipManager.removeMidiNote(destClipId_, static_cast<int>(destNoteIndex_));

    // Re-add to source clip at original position
    auto* sourceClip = clipManager.getClip(sourceClipId_);
    if (!sourceClip || !sourceClip->isMidi()) {
        return;
    }

    size_t insertPos = std::min(sourceNoteIndex_, sourceClip->midiNotes.size());
    sourceClip->midiNotes.insert(
        sourceClip->midiNotes.begin() + static_cast<std::ptrdiff_t>(insertPos), movedNote_);

    clipManager.forceNotifyClipPropertyChanged(sourceClipId_);
}

// ============================================================================
// QuantizeMidiNotesCommand
// ============================================================================

QuantizeMidiNotesCommand::QuantizeMidiNotesCommand(ClipId clipId, std::vector<size_t> noteIndices,
                                                   double gridResolution, QuantizeMode mode,
                                                   double originBeats)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      noteIndices_(std::move(noteIndices)),
      gridResolution_(gridResolution),
      mode_(mode),
      originBeats_(originBeats) {}

void QuantizeMidiNotesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Capture old values on first execute
    if (!executed_) {
        oldValues_.clear();
        oldValues_.reserve(noteIndices_.size());
        for (size_t index : noteIndices_) {
            if (index < clip->midiNotes.size()) {
                oldValues_.push_back(
                    {index, clip->midiNotes[index].startBeat, clip->midiNotes[index].lengthBeats});
            }
        }
    }

    // Apply quantization
    for (size_t index : noteIndices_) {
        if (index >= clip->midiNotes.size()) {
            continue;
        }

        auto& note = clip->midiNotes[index];

        if (mode_ == QuantizeMode::StartOnly || mode_ == QuantizeMode::StartAndLength) {
            note.startBeat =
                originBeats_ +
                std::round((note.startBeat - originBeats_) / gridResolution_) * gridResolution_;
        }

        if (mode_ == QuantizeMode::LengthOnly || mode_ == QuantizeMode::StartAndLength) {
            double quantizedLength =
                std::round(note.lengthBeats / gridResolution_) * gridResolution_;
            note.lengthBeats = juce::jmax(gridResolution_, quantizedLength);
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void QuantizeMidiNotesCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Restore old values
    for (const auto& oldValue : oldValues_) {
        size_t index = oldValue.noteIndex;
        if (index < clip->midiNotes.size()) {
            clip->midiNotes[index].startBeat = oldValue.startBeat;
            clip->midiNotes[index].lengthBeats = oldValue.lengthBeats;
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// DeleteMultipleMidiNotesCommand
// ============================================================================

DeleteMultipleMidiNotesCommand::DeleteMultipleMidiNotesCommand(ClipId clipId,
                                                               std::vector<size_t> noteIndices)
    : MidiEditCommand(clipId), clipId_(clipId), noteIndices_(std::move(noteIndices)) {
    // Sort descending so we remove from the end first (avoids index shifting)
    std::sort(noteIndices_.begin(), noteIndices_.end(), std::greater<size_t>());

    // Capture note data for undo
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && clip->isMidi()) {
        for (size_t idx : noteIndices_) {
            if (idx < clip->midiNotes.size()) {
                deleted_.emplace_back(idx, clip->midiNotes[idx]);
            }
        }
    }
}

void DeleteMultipleMidiNotesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Remove in descending index order
    for (size_t idx : noteIndices_) {
        if (idx < clip->midiNotes.size()) {
            clip->midiNotes.erase(clip->midiNotes.begin() + static_cast<std::ptrdiff_t>(idx));
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void DeleteMultipleMidiNotesCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Re-insert in reverse order (ascending index) to restore original positions
    for (auto& it : std::views::reverse(deleted_)) {
        size_t insertPos = std::min(it.first, clip->midiNotes.size());
        clip->midiNotes.insert(clip->midiNotes.begin() + static_cast<std::ptrdiff_t>(insertPos),
                               it.second);
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// AddMultipleMidiNotesCommand
// ============================================================================

AddMultipleMidiNotesCommand::AddMultipleMidiNotesCommand(ClipId clipId, std::vector<MidiNote> notes,
                                                         juce::String description)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      notes_(std::move(notes)),
      description_(std::move(description)) {}

void AddMultipleMidiNotesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    insertedIndices_.clear();
    for (auto& note : notes_) {
        auto addedNote = note;
        ClipOperations::normaliseMidiNote(addedNote);

        if (addedNote.id == INVALID_EVENT_ID) {
            addedNote.id = clip->allocateMidiEventId();
            note.id = addedNote.id;
        }

        size_t idx = clip->midiNotes.size();
        clip->midiNotes.push_back(addedNote);
        insertedIndices_.push_back(idx);
    }

    if (insertedIndices_.empty())
        return;

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void AddMultipleMidiNotesCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Remove in descending index order
    std::vector<size_t> sorted = insertedIndices_;
    std::sort(sorted.begin(), sorted.end(), std::greater<size_t>());
    for (size_t idx : sorted) {
        if (idx < clip->midiNotes.size()) {
            clip->midiNotes.erase(clip->midiNotes.begin() + static_cast<std::ptrdiff_t>(idx));
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// SliceMidiNotesCommand
// ============================================================================

SliceMidiNotesCommand::SliceMidiNotesCommand(ClipId clipId, std::vector<size_t> noteIndices,
                                             int subdivisions)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      noteIndices_(std::move(noteIndices)),
      subdivisions_(std::max(2, subdivisions)) {}

void SliceMidiNotesCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || noteIndices_.empty()) {
        return;
    }

    if (!executed_)
        originalNotes_ = clip->midiNotes;

    std::sort(noteIndices_.begin(), noteIndices_.end());
    noteIndices_.erase(std::unique(noteIndices_.begin(), noteIndices_.end()), noteIndices_.end());

    std::vector<MidiNote> slicedNotes;
    slicedNotes.reserve(originalNotes_.size() * static_cast<size_t>(subdivisions_));
    slicedNoteIndices_.clear();
    slicedNoteIndices_.reserve(noteIndices_.size() * static_cast<size_t>(subdivisions_));

    for (size_t index = 0; index < originalNotes_.size(); ++index) {
        const auto& note = originalNotes_[index];
        if (!std::binary_search(noteIndices_.begin(), noteIndices_.end(), index) ||
            note.lengthBeats <= 0.0) {
            slicedNotes.push_back(note);
            continue;
        }

        const double sliceLength = note.lengthBeats / static_cast<double>(subdivisions_);
        for (int slice = 0; slice < subdivisions_; ++slice) {
            auto sliced = note;
            sliced.startBeat = note.startBeat + sliceLength * static_cast<double>(slice);
            sliced.lengthBeats = sliceLength;
            slicedNoteIndices_.push_back(slicedNotes.size());
            slicedNotes.push_back(sliced);
        }
    }

    clip->midiNotes = std::move(slicedNotes);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void SliceMidiNotesCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    clip->midiNotes = originalNotes_;
    slicedNoteIndices_.clear();
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// TransposeMidiClipCommand
// ============================================================================

TransposeMidiClipCommand::TransposeMidiClipCommand(ClipId clipId, int semitones)
    : MidiEditCommand(clipId), clipId_(clipId), semitones_(semitones) {}

void TransposeMidiClipCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi() || clip->midiNotes.empty()) {
        return;
    }

    // Capture old note numbers on first execute
    if (!executed_) {
        oldNoteNumbers_.clear();
        oldNoteNumbers_.reserve(clip->midiNotes.size());
        for (const auto& note : clip->midiNotes) {
            oldNoteNumbers_.push_back(note.noteNumber);
        }
    }

    // Apply transpose, clamping to MIDI range
    for (auto& note : clip->midiNotes) {
        note.noteNumber = juce::jlimit(0, 127, note.noteNumber + semitones_);
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void TransposeMidiClipCommand::undo() {
    if (!executed_) {
        return;
    }

    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);

    if (!clip || !clip->isMidi()) {
        return;
    }

    // Restore old note numbers
    for (size_t i = 0; i < oldNoteNumbers_.size() && i < clip->midiNotes.size(); ++i) {
        clip->midiNotes[i].noteNumber = oldNoteNumbers_[i];
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool TransposeMidiClipCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* otherTranspose = dynamic_cast<const TransposeMidiClipCommand*>(other);
    return otherTranspose && otherTranspose->clipId_ == clipId_;
}

void TransposeMidiClipCommand::mergeFrom(const UndoableCommand* other) {
    const auto* otherTranspose = dynamic_cast<const TransposeMidiClipCommand*>(other);
    if (otherTranspose) {
        semitones_ += otherTranspose->semitones_;
    }
}

// ============================================================================
// AddMidiCCEventCommand
// ============================================================================

AddMidiCCEventCommand::AddMidiCCEventCommand(ClipId clipId, MidiCCData event)
    : MidiEditCommand(clipId), clipId_(clipId), event_(event) {}

void AddMidiCCEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    if (event_.id == INVALID_EVENT_ID)
        event_.id = clip->allocateMidiEventId();
    clip->midiCCData.push_back(event_);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void AddMidiCCEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || clip->midiCCData.empty())
        return;

    clip->midiCCData.pop_back();
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// EditMidiCCEventCommand
// ============================================================================

EditMidiCCEventCommand::EditMidiCCEventCommand(ClipId clipId, size_t eventIndex, int newValue)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndex_(eventIndex), newValue_(newValue) {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && eventIndex_ < clip->midiCCData.size()) {
        oldValue_ = clip->midiCCData[eventIndex_].value;
    }
}

void EditMidiCCEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiCCData.size())
        return;

    clip->midiCCData[eventIndex_].value = newValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void EditMidiCCEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiCCData.size())
        return;

    clip->midiCCData[eventIndex_].value = oldValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool EditMidiCCEventCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* o = dynamic_cast<const EditMidiCCEventCommand*>(other);
    return o && o->clipId_ == clipId_ && o->eventIndex_ == eventIndex_;
}

void EditMidiCCEventCommand::mergeFrom(const UndoableCommand* other) {
    const auto* o = dynamic_cast<const EditMidiCCEventCommand*>(other);
    if (o)
        newValue_ = o->newValue_;
}

// ============================================================================
// DeleteMidiCCEventCommand
// ============================================================================

DeleteMidiCCEventCommand::DeleteMidiCCEventCommand(ClipId clipId, size_t eventIndex)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndex_(eventIndex) {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && eventIndex_ < clip->midiCCData.size()) {
        deletedEvent_ = clip->midiCCData[eventIndex_];
    }
}

void DeleteMidiCCEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiCCData.size())
        return;

    clip->midiCCData.erase(clip->midiCCData.begin() + static_cast<std::ptrdiff_t>(eventIndex_));
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void DeleteMidiCCEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    size_t insertPos = std::min(eventIndex_, clip->midiCCData.size());
    clip->midiCCData.insert(clip->midiCCData.begin() + static_cast<std::ptrdiff_t>(insertPos),
                            deletedEvent_);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// DrawMidiCCEventsCommand
// ============================================================================

DrawMidiCCEventsCommand::DrawMidiCCEventsCommand(ClipId clipId, std::vector<MidiCCData> events)
    : MidiEditCommand(clipId), clipId_(clipId), events_(std::move(events)) {}

void DrawMidiCCEventsCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    insertStartIndex_ = clip->midiCCData.size();
    for (auto& event : events_) {
        if (event.id == INVALID_EVENT_ID)
            event.id = clip->allocateMidiEventId();
        clip->midiCCData.push_back(event);
    }
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void DrawMidiCCEventsCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    if (insertStartIndex_ <= clip->midiCCData.size()) {
        clip->midiCCData.erase(clip->midiCCData.begin() +
                                   static_cast<std::ptrdiff_t>(insertStartIndex_),
                               clip->midiCCData.end());
    }
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// MoveMidiCCEventCommand
// ============================================================================

MoveMidiCCEventCommand::MoveMidiCCEventCommand(ClipId clipId, size_t eventIndex,
                                               double newBeatPosition, int newValue)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      eventIndex_(eventIndex),
      newBeatPosition_(newBeatPosition),
      newValue_(newValue) {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && eventIndex_ < clip->midiCCData.size()) {
        oldBeatPosition_ = clip->midiCCData[eventIndex_].beatPosition;
        oldValue_ = clip->midiCCData[eventIndex_].value;
    }
}

void MoveMidiCCEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiCCData.size())
        return;

    clip->midiCCData[eventIndex_].beatPosition = newBeatPosition_;
    clip->midiCCData[eventIndex_].value = newValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void MoveMidiCCEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiCCData.size())
        return;

    clip->midiCCData[eventIndex_].beatPosition = oldBeatPosition_;
    clip->midiCCData[eventIndex_].value = oldValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool MoveMidiCCEventCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* o = dynamic_cast<const MoveMidiCCEventCommand*>(other);
    return o && o->clipId_ == clipId_ && o->eventIndex_ == eventIndex_;
}

void MoveMidiCCEventCommand::mergeFrom(const UndoableCommand* other) {
    const auto* o = dynamic_cast<const MoveMidiCCEventCommand*>(other);
    if (o) {
        newBeatPosition_ = o->newBeatPosition_;
        newValue_ = o->newValue_;
    }
}

// ============================================================================
// MoveMidiPitchBendEventCommand
// ============================================================================

MoveMidiPitchBendEventCommand::MoveMidiPitchBendEventCommand(ClipId clipId, size_t eventIndex,
                                                             double newBeatPosition, int newValue)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      eventIndex_(eventIndex),
      newBeatPosition_(newBeatPosition),
      newValue_(newValue) {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && eventIndex_ < clip->midiPitchBendData.size()) {
        oldBeatPosition_ = clip->midiPitchBendData[eventIndex_].beatPosition;
        oldValue_ = clip->midiPitchBendData[eventIndex_].value;
    }
}

void MoveMidiPitchBendEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiPitchBendData.size())
        return;

    clip->midiPitchBendData[eventIndex_].beatPosition = newBeatPosition_;
    clip->midiPitchBendData[eventIndex_].value = newValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void MoveMidiPitchBendEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiPitchBendData.size())
        return;

    clip->midiPitchBendData[eventIndex_].beatPosition = oldBeatPosition_;
    clip->midiPitchBendData[eventIndex_].value = oldValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool MoveMidiPitchBendEventCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* o = dynamic_cast<const MoveMidiPitchBendEventCommand*>(other);
    return o && o->clipId_ == clipId_ && o->eventIndex_ == eventIndex_;
}

void MoveMidiPitchBendEventCommand::mergeFrom(const UndoableCommand* other) {
    const auto* o = dynamic_cast<const MoveMidiPitchBendEventCommand*>(other);
    if (o) {
        newBeatPosition_ = o->newBeatPosition_;
        newValue_ = o->newValue_;
    }
}

// ============================================================================
// DeleteMultipleMidiCCEventsCommand
// ============================================================================

DeleteMultipleMidiCCEventsCommand::DeleteMultipleMidiCCEventsCommand(
    ClipId clipId, std::vector<size_t> eventIndices)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndices_(std::move(eventIndices)) {
    // Sort descending so we remove from the end first
    std::sort(eventIndices_.begin(), eventIndices_.end(), std::greater<size_t>());

    // Capture event data for undo
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && clip->isMidi()) {
        for (size_t idx : eventIndices_) {
            if (idx < clip->midiCCData.size()) {
                deleted_.emplace_back(idx, clip->midiCCData[idx]);
            }
        }
    }
}

void DeleteMultipleMidiCCEventsCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    for (size_t idx : eventIndices_) {
        if (idx < clip->midiCCData.size()) {
            clip->midiCCData.erase(clip->midiCCData.begin() + static_cast<std::ptrdiff_t>(idx));
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void DeleteMultipleMidiCCEventsCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    // Re-insert in reverse order (ascending index) to restore original positions
    for (auto& it : std::views::reverse(deleted_)) {
        size_t insertPos = std::min(it.first, clip->midiCCData.size());
        clip->midiCCData.insert(clip->midiCCData.begin() + static_cast<std::ptrdiff_t>(insertPos),
                                it.second);
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// AddMidiPitchBendEventCommand
// ============================================================================

AddMidiPitchBendEventCommand::AddMidiPitchBendEventCommand(ClipId clipId, MidiPitchBendData event)
    : MidiEditCommand(clipId), clipId_(clipId), event_(event) {}

void AddMidiPitchBendEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    if (event_.id == INVALID_EVENT_ID)
        event_.id = clip->allocateMidiEventId();
    clip->midiPitchBendData.push_back(event_);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void AddMidiPitchBendEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || clip->midiPitchBendData.empty())
        return;

    clip->midiPitchBendData.pop_back();
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// EditMidiPitchBendEventCommand
// ============================================================================

EditMidiPitchBendEventCommand::EditMidiPitchBendEventCommand(ClipId clipId, size_t eventIndex,
                                                             int newValue)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndex_(eventIndex), newValue_(newValue) {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && eventIndex_ < clip->midiPitchBendData.size()) {
        oldValue_ = clip->midiPitchBendData[eventIndex_].value;
    }
}

void EditMidiPitchBendEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiPitchBendData.size())
        return;

    clip->midiPitchBendData[eventIndex_].value = newValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void EditMidiPitchBendEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiPitchBendData.size())
        return;

    clip->midiPitchBendData[eventIndex_].value = oldValue_;
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

bool EditMidiPitchBendEventCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* o = dynamic_cast<const EditMidiPitchBendEventCommand*>(other);
    return o && o->clipId_ == clipId_ && o->eventIndex_ == eventIndex_;
}

void EditMidiPitchBendEventCommand::mergeFrom(const UndoableCommand* other) {
    const auto* o = dynamic_cast<const EditMidiPitchBendEventCommand*>(other);
    if (o)
        newValue_ = o->newValue_;
}

// ============================================================================
// DeleteMidiPitchBendEventCommand
// ============================================================================

DeleteMidiPitchBendEventCommand::DeleteMidiPitchBendEventCommand(ClipId clipId, size_t eventIndex)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndex_(eventIndex) {
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && eventIndex_ < clip->midiPitchBendData.size()) {
        deletedEvent_ = clip->midiPitchBendData[eventIndex_];
    }
}

void DeleteMidiPitchBendEventCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi() || eventIndex_ >= clip->midiPitchBendData.size())
        return;

    clip->midiPitchBendData.erase(clip->midiPitchBendData.begin() +
                                  static_cast<std::ptrdiff_t>(eventIndex_));
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void DeleteMidiPitchBendEventCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    size_t insertPos = std::min(eventIndex_, clip->midiPitchBendData.size());
    clip->midiPitchBendData.insert(
        clip->midiPitchBendData.begin() + static_cast<std::ptrdiff_t>(insertPos), deletedEvent_);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// DrawMidiPitchBendEventsCommand
// ============================================================================

DrawMidiPitchBendEventsCommand::DrawMidiPitchBendEventsCommand(
    ClipId clipId, std::vector<MidiPitchBendData> events)
    : MidiEditCommand(clipId), clipId_(clipId), events_(std::move(events)) {}

void DrawMidiPitchBendEventsCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    insertStartIndex_ = clip->midiPitchBendData.size();
    for (auto& event : events_) {
        if (event.id == INVALID_EVENT_ID)
            event.id = clip->allocateMidiEventId();
        clip->midiPitchBendData.push_back(event);
    }
    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void DrawMidiPitchBendEventsCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    if (insertStartIndex_ <= clip->midiPitchBendData.size()) {
        clip->midiPitchBendData.erase(clip->midiPitchBendData.begin() +
                                          static_cast<std::ptrdiff_t>(insertStartIndex_),
                                      clip->midiPitchBendData.end());
    }
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// DeleteMultipleMidiPitchBendEventsCommand
// ============================================================================

DeleteMultipleMidiPitchBendEventsCommand::DeleteMultipleMidiPitchBendEventsCommand(
    ClipId clipId, std::vector<size_t> eventIndices)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndices_(std::move(eventIndices)) {
    // Sort descending so we remove from the end first
    std::sort(eventIndices_.begin(), eventIndices_.end(), std::greater<size_t>());

    // Capture event data for undo
    const auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (clip && clip->isMidi()) {
        for (size_t idx : eventIndices_) {
            if (idx < clip->midiPitchBendData.size()) {
                deleted_.emplace_back(idx, clip->midiPitchBendData[idx]);
            }
        }
    }
}

void DeleteMultipleMidiPitchBendEventsCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    for (size_t idx : eventIndices_) {
        if (idx < clip->midiPitchBendData.size()) {
            clip->midiPitchBendData.erase(clip->midiPitchBendData.begin() +
                                          static_cast<std::ptrdiff_t>(idx));
        }
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
    executed_ = true;
}

void DeleteMultipleMidiPitchBendEventsCommand::undo() {
    if (!executed_)
        return;
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (!clip || !clip->isMidi())
        return;

    // Re-insert in reverse order (ascending index) to restore original positions
    for (auto& it : std::views::reverse(deleted_)) {
        size_t insertPos = std::min(it.first, clip->midiPitchBendData.size());
        clip->midiPitchBendData.insert(
            clip->midiPitchBendData.begin() + static_cast<std::ptrdiff_t>(insertPos), it.second);
    }

    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// SetMidiCCEventTensionCommand
// ============================================================================

SetMidiCCEventTensionCommand::SetMidiCCEventTensionCommand(ClipId clipId, size_t eventIndex,
                                                           double tension)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndex_(eventIndex), newTension_(tension) {}

void SetMidiCCEventTensionCommand::apply() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiCCData.size())
        return;
    if (!executed_)
        oldTension_ = clip->midiCCData[eventIndex_].tension;
    clip->midiCCData[eventIndex_].tension = newTension_;
    executed_ = true;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

void SetMidiCCEventTensionCommand::undo() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiCCData.size())
        return;
    clip->midiCCData[eventIndex_].tension = oldTension_;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

bool SetMidiCCEventTensionCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* o = dynamic_cast<const SetMidiCCEventTensionCommand*>(other);
    return o && o->clipId_ == clipId_ && o->eventIndex_ == eventIndex_;
}

void SetMidiCCEventTensionCommand::mergeFrom(const UndoableCommand* other) {
    const auto* o = dynamic_cast<const SetMidiCCEventTensionCommand*>(other);
    if (o)
        newTension_ = o->newTension_;
}

// ============================================================================
// SetMidiCCEventHandlesCommand
// ============================================================================

SetMidiCCEventHandlesCommand::SetMidiCCEventHandlesCommand(ClipId clipId, size_t eventIndex,
                                                           MidiCurveHandle inHandle,
                                                           MidiCurveHandle outHandle)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      eventIndex_(eventIndex),
      newInHandle_(inHandle),
      newOutHandle_(outHandle) {}

void SetMidiCCEventHandlesCommand::apply() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiCCData.size())
        return;
    if (!executed_) {
        oldInHandle_ = clip->midiCCData[eventIndex_].inHandle;
        oldOutHandle_ = clip->midiCCData[eventIndex_].outHandle;
    }
    clip->midiCCData[eventIndex_].inHandle = newInHandle_;
    clip->midiCCData[eventIndex_].outHandle = newOutHandle_;
    executed_ = true;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

void SetMidiCCEventHandlesCommand::undo() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiCCData.size())
        return;
    clip->midiCCData[eventIndex_].inHandle = oldInHandle_;
    clip->midiCCData[eventIndex_].outHandle = oldOutHandle_;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// SetMidiPitchBendEventTensionCommand
// ============================================================================

SetMidiPitchBendEventTensionCommand::SetMidiPitchBendEventTensionCommand(ClipId clipId,
                                                                         size_t eventIndex,
                                                                         double tension)
    : MidiEditCommand(clipId), clipId_(clipId), eventIndex_(eventIndex), newTension_(tension) {}

void SetMidiPitchBendEventTensionCommand::apply() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiPitchBendData.size())
        return;
    if (!executed_)
        oldTension_ = clip->midiPitchBendData[eventIndex_].tension;
    clip->midiPitchBendData[eventIndex_].tension = newTension_;
    executed_ = true;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

void SetMidiPitchBendEventTensionCommand::undo() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiPitchBendData.size())
        return;
    clip->midiPitchBendData[eventIndex_].tension = oldTension_;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

bool SetMidiPitchBendEventTensionCommand::canMergeWith(const UndoableCommand* other) const {
    const auto* o = dynamic_cast<const SetMidiPitchBendEventTensionCommand*>(other);
    return o && o->clipId_ == clipId_ && o->eventIndex_ == eventIndex_;
}

void SetMidiPitchBendEventTensionCommand::mergeFrom(const UndoableCommand* other) {
    const auto* o = dynamic_cast<const SetMidiPitchBendEventTensionCommand*>(other);
    if (o)
        newTension_ = o->newTension_;
}

// ============================================================================
// SetMidiPitchBendEventHandlesCommand
// ============================================================================

SetMidiPitchBendEventHandlesCommand::SetMidiPitchBendEventHandlesCommand(ClipId clipId,
                                                                         size_t eventIndex,
                                                                         MidiCurveHandle inHandle,
                                                                         MidiCurveHandle outHandle)
    : MidiEditCommand(clipId),
      clipId_(clipId),
      eventIndex_(eventIndex),
      newInHandle_(inHandle),
      newOutHandle_(outHandle) {}

void SetMidiPitchBendEventHandlesCommand::apply() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiPitchBendData.size())
        return;
    if (!executed_) {
        oldInHandle_ = clip->midiPitchBendData[eventIndex_].inHandle;
        oldOutHandle_ = clip->midiPitchBendData[eventIndex_].outHandle;
    }
    clip->midiPitchBendData[eventIndex_].inHandle = newInHandle_;
    clip->midiPitchBendData[eventIndex_].outHandle = newOutHandle_;
    executed_ = true;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

void SetMidiPitchBendEventHandlesCommand::undo() {
    auto* clip = ClipManager::getInstance().getClip(clipId_);
    if (!clip || eventIndex_ >= clip->midiPitchBendData.size())
        return;
    clip->midiPitchBendData[eventIndex_].inHandle = oldInHandle_;
    clip->midiPitchBendData[eventIndex_].outHandle = oldOutHandle_;
    ClipManager::getInstance().forceNotifyClipPropertyChanged(clipId_);
}

// ============================================================================
// BakeClipTimeBendCommand
// ============================================================================

BakeClipTimeBendCommand::BakeClipTimeBendCommand(ClipId clipId, double beatsPerBar)
    : ClipEditCommand(clipId), clipId_(clipId), beatsPerBar_(beatsPerBar) {}

void BakeClipTimeBendCommand::apply() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (clip == nullptr || !clip->isMidi())
        return;

    // Computed once, so redo writes what the first bake wrote.
    if (!after_) {
        before_ = clip->midiEventState();
        bendBefore_ = clip->timeBend;
        after_ = bakeTimeBend(*clip, beatsPerBar_);
        if (!after_)
            return;
    }

    clip->setMidiEventState(*after_);
    auto off = bendBefore_;
    off.on = false;
    clipManager.setTimeBend(clipId_, off);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

void BakeClipTimeBendCommand::undo() {
    auto& clipManager = ClipManager::getInstance();
    auto* clip = clipManager.getClip(clipId_);
    if (clip == nullptr || !clip->isMidi() || !before_ || !after_)
        return;

    clip->setMidiEventState(*before_);
    clipManager.setTimeBend(clipId_, bendBefore_);
    clipManager.forceNotifyClipPropertyChanged(clipId_);
}

}  // namespace magda
