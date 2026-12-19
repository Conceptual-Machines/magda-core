// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <map>
#include <vector>

#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipPropertyCommands.hpp"
#include "magda/daw/core/ClipStateCapture.hpp"
#include "magda/daw/core/MidiNoteCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

using namespace magda;

namespace {

void resetState() {
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
}

/// Every clip as the project file writes it, by id.
std::map<ClipId, juce::String> project() {
    std::map<ClipId, juce::String> out;
    for (const auto& clip : ClipManager::getInstance().getClips())
        out[clip.id] = juce::JSON::toString(ProjectSerializer::serializeClipInfo(clip), true);
    return out;
}

/// Runs clips.applyStates and clips.setMidiEvents operations the way their handlers do.
void apply(const std::vector<EditOperation>& operations) {
    for (const auto& operation : operations) {
        if (operation.method == "clips.setMidiEvents") {
            MidiEventState state;
            REQUIRE(
                ProjectSerializer::deserializeMidiEventState(operation.params["events"], state));
            REQUIRE(ClipManager::getInstance().replaceMidiEventState(
                static_cast<ClipId>(static_cast<int>(operation.params["clipId"])), state));
            continue;
        }
        REQUIRE(operation.method == "clips.applyStates");
        std::vector<ClipInfo> states;
        for (const auto& state : *operation.params["states"].getArray()) {
            ClipInfo clip;
            REQUIRE(ProjectSerializer::deserializeClipInfo(state, clip));
            states.push_back(std::move(clip));
        }
        std::vector<ClipId> remove;
        for (const auto& id : *operation.params["remove"].getArray())
            remove.push_back(static_cast<ClipId>(static_cast<int>(id)));
        applyClipStates(states, remove);
    }
}

/// The form reproduces the command from the state before it, and its inverse returns there.
void expectReplays(UndoableCommand& command, const std::map<ClipId, juce::String>& before,
                   std::size_t operations = 1) {
    const auto after = project();
    const auto form = command.editForm();
    REQUIRE(form.has_value());
    REQUIRE(form->forward.size() == operations);
    REQUIRE(form->inverse.size() == operations);

    command.undo();
    const auto undone = project();
    apply(form->forward);
    CHECK(project() == after);
    apply(form->inverse);
    CHECK(project() == undone);
    CHECK(project().size() == before.size());
}

TrackId midiTrack() {
    return TrackManager::getInstance().createTrack("Keys", TrackType::Media);
}

}  // namespace

TEST_CASE("A clip property edit is published as the clip's states (#3522)", "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    const auto clip = ClipManager::getInstance().createMidiClipBeats(track, 0.0, 4.0);
    const auto before = project();

    SetClipColourCommand command(clip, juce::Colours::red);
    command.execute();
    const auto form = command.editForm();
    REQUIRE(form.has_value());
    CHECK(form->forward[0].params["remove"].getArray()->isEmpty());
    CHECK(form->forward[0].params["states"].getArray()->size() == 1);
    expectReplays(command, before);
}

TEST_CASE("A split is published as the left clip's state and the new right clip (#3522)",
          "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    const auto clip = ClipManager::getInstance().createMidiClipBeats(track, 0.0, 4.0);
    const auto before = project();

    SplitClipCommand command(clip, BeatPosition{2.0}, 120.0);
    command.execute();
    REQUIRE(command.getRightClipId() != INVALID_CLIP_ID);
    CHECK(command.editForm()->forward[0].params["states"].getArray()->size() == 2);
    CHECK(command.editForm()->inverse[0].params["remove"].getArray()->size() == 1);
    expectReplays(command, before);
}

TEST_CASE("A move publishes the neighbours it trims, and merged moves publish one span (#3522)",
          "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    auto& clips = ClipManager::getInstance();
    const auto moving = clips.createMidiClipBeats(track, 0.0, 4.0);
    clips.createMidiClipBeats(track, 8.0, 4.0);
    const auto before = project();

    MoveClipCommand first(moving, BeatPosition{2.0}, 120.0);
    first.execute();
    MoveClipCommand second(moving, BeatPosition{6.0}, 120.0);
    second.execute();
    REQUIRE(first.canMergeWith(&second));
    first.mergeWith(&second);
    expectReplays(first, before);
}

TEST_CASE("A resize, a delete and a create replay from their states (#3522)", "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    auto& clips = ClipManager::getInstance();
    const auto clip = clips.createMidiClipBeats(track, 0.0, 4.0);

    SECTION("resize") {
        const auto before = project();
        ResizeClipCommand command(clip, BeatDuration{8.0}, false, 120.0);
        command.execute();
        expectReplays(command, before);
    }
    SECTION("delete") {
        const auto before = project();
        DeleteClipCommand command(clip);
        command.execute();
        REQUIRE(clips.getClip(clip) == nullptr);
        expectReplays(command, before);
    }
    SECTION("create") {
        const auto before = project();
        CreateClipCommand command(ClipType::MIDI, track, BeatPosition{8.0}, BeatDuration{4.0});
        command.execute();
        REQUIRE(command.getCreatedClipId() != INVALID_CLIP_ID);
        expectReplays(command, before);
    }
}

TEST_CASE("A command that did not run publishes no operations (#3522)", "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    const auto clip = ClipManager::getInstance().createMidiClipBeats(track, 0.0, 4.0);

    SplitClipCommand command(clip, BeatPosition{9.0}, 120.0);
    command.execute();
    const auto form = command.editForm();
    REQUIRE(form.has_value());
    CHECK(form->forward.empty());
    CHECK(form->inverse.empty());
}

TEST_CASE("Applying clip states is one undo step that restores what it replaced (#3522)",
          "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    auto& clips = ClipManager::getInstance();
    const auto kept = clips.createMidiClipBeats(track, 0.0, 4.0);
    const auto removed = clips.createMidiClipBeats(track, 8.0, 4.0);
    const auto before = project();

    auto changed = *clips.getClip(kept);
    changed.name = "Changed";
    auto created = changed;
    created.id = removed + 10;
    created.name = "Created";
    created.startBeats = 16.0;

    ApplyClipStatesCommand command({changed, created}, {removed});
    command.execute();
    CHECK(clips.getClip(kept)->name == "Changed");
    CHECK(clips.getClip(created.id) != nullptr);
    CHECK(clips.getClip(removed) == nullptr);

    command.undo();
    CHECK(project() == before);
    command.execute();
    CHECK(clips.getClip(created.id)->name == "Created");
}

TEST_CASE("A note edit publishes the clip's events with their ids (#3523)", "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    const auto clip = ClipManager::getInstance().createMidiClipBeats(track, 0.0, 4.0);
    const auto before = project();

    AddMidiNoteCommand command(clip, 1.0, 60, 1.0, 100);
    command.execute();
    const auto form = command.editForm();
    REQUIRE(form.has_value());
    REQUIRE(form->forward.size() == 1);
    CHECK(form->forward[0].method == "clips.setMidiEvents");
    const auto noteId = ClipManager::getInstance().getClip(clip)->midiNotes.at(0).id;
    CHECK(static_cast<int>(form->forward[0].params["events"]["notes"][0]["id"]) == noteId);
    expectReplays(command, before);
    CHECK(ClipManager::getInstance().getClip(clip)->midiEventState().nextEventId > noteId);
}

TEST_CASE("Merged note moves publish one span, and a move between clips sets both (#3523)",
          "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    auto& clips = ClipManager::getInstance();
    const auto source = clips.createMidiClipBeats(track, 0.0, 4.0);
    const auto destination = clips.createMidiClipBeats(track, 8.0, 4.0);
    AddMidiNoteCommand(source, 0.0, 60, 1.0, 100).execute();

    SECTION("merged moves") {
        const auto before = project();
        MoveMidiNoteCommand first(source, 0, 1.0, 62);
        first.execute();
        MoveMidiNoteCommand second(source, 0, 2.0, 64);
        second.execute();
        REQUIRE(first.canMergeWith(&second));
        first.mergeWith(&second);
        expectReplays(first, before);
    }
    SECTION("between clips") {
        const auto before = project();
        MoveMidiNoteBetweenClipsCommand command(source, 0, destination, 1.0, 60);
        command.execute();
        REQUIRE(clips.getClip(destination)->midiNotes.size() == 1);
        expectReplays(command, before, 2);
    }
}

TEST_CASE("A note edit that did not run publishes no operations (#3523)", "[clip][edits]") {
    resetState();
    const auto track = midiTrack();
    const auto clip = ClipManager::getInstance().createMidiClipBeats(track, 0.0, 4.0);

    MoveMidiNoteCommand command(clip, 3, 1.0, 60);
    command.execute();
    const auto form = command.editForm();
    REQUIRE(form.has_value());
    CHECK(form->forward.empty());
}

TEST_CASE("MIDI events round-trip through their wire form with ids (#3523)", "[clip][edits]") {
    MidiEventState state;
    MidiNote note;
    note.id = 7;
    note.noteNumber = 64;
    note.startBeat = 0.5;
    note.lengthBeats = 1.0;
    state.notes.push_back(note);
    MidiCCData cc;
    cc.id = 9;
    cc.controller = 74;
    cc.value = 90;
    cc.beatPosition = 1.0;
    state.cc.push_back(cc);
    state.nextEventId = 12;

    MidiEventState read;
    REQUIRE(ProjectSerializer::deserializeMidiEventState(
        ProjectSerializer::serializeMidiEventState(state), read));
    CHECK(read == state);
}
