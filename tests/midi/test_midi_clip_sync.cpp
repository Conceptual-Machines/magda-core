// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../MidiClipTestAccess.hpp"
#include "magda/daw/core/ClipInfo.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/ClipTimeBend.hpp"
#include "magda/daw/core/MidiNoteCommands.hpp"
#include "magda/daw/core/UndoManager.hpp"

/**
 * Tests for MIDI clip synchronization and note-clip relationship
 *
 * These tests verify:
 * - Notes are stored clip-relative (beat 0 = clip start)
 * - Clip position changes don't affect note positions
 * - Clip length changes preserve note positions
 * - Notes beyond clip boundary are handled correctly
 */

namespace {
constexpr double kTestBpm = 120.0;
}  // namespace

TEST_CASE("MidiNote - Clip-relative storage", "[midi][clip][storage]") {
    using namespace magda;

    SECTION("Notes are stored relative to clip start") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(8.0, 16.0);

        MidiNote note;
        note.startBeat = 0.0;  // Relative to clip start
        note.lengthBeats = 1.0;
        note.noteNumber = 60;
        note.velocity = 100;

        clip.midiNotes.push_back(note);

        // Note position is clip-relative, NOT absolute
        REQUIRE(clip.midiNotes[0].startBeat == 0.0);

        // Absolute position is clipStart + noteStart = beat 8 (4 s), but the note stores 0
        REQUIRE(clip.placement.startBeat == Catch::Approx(8.0));
        REQUIRE(clip.getTimelineStart(kTestBpm) == Catch::Approx(4.0));
        REQUIRE(clip.midiNotes[0].startBeat != clip.placement.startBeat);
    }

    SECTION("Multiple notes at different clip-relative positions") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 16.0);

        // Add notes at beats 0, 1, 2, 3 (clip-relative)
        for (int i = 0; i < 4; i++) {
            MidiNote note;
            note.startBeat = static_cast<double>(i);
            note.lengthBeats = 1.0;
            note.noteNumber = 60;
            note.velocity = 100;
            clip.midiNotes.push_back(note);
        }

        REQUIRE(clip.midiNotes.size() == 4);
        REQUIRE(clip.midiNotes[0].startBeat == 0.0);
        REQUIRE(clip.midiNotes[1].startBeat == 1.0);
        REQUIRE(clip.midiNotes[2].startBeat == 2.0);
        REQUIRE(clip.midiNotes[3].startBeat == 3.0);
    }
}

TEST_CASE("MidiClip - Position changes don't affect notes", "[midi][clip][position]") {
    using namespace magda;

    SECTION("Moving clip preserves note positions") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 16.0);

        MidiNote note;
        note.startBeat = 2.0;  // Note at beat 2 within clip
        note.lengthBeats = 1.0;
        note.noteNumber = 60;
        note.velocity = 100;
        clip.midiNotes.push_back(note);

        double originalNoteBeat = clip.midiNotes[0].startBeat;

        // Move clip to a different timeline position
        clip.setPlacementBeats(20.0, clip.placement.lengthBeats);

        // Note position within clip should be unchanged
        REQUIRE(clip.midiNotes[0].startBeat == originalNoteBeat);
        REQUIRE(clip.midiNotes[0].startBeat == 2.0);
    }

    SECTION("Moving clip multiple times preserves notes") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 8.0);

        MidiNote note;
        note.startBeat = 1.5;
        note.lengthBeats = 0.5;
        note.noteNumber = 64;
        note.velocity = 80;
        clip.midiNotes.push_back(note);

        // Move clip multiple times
        clip.setPlacementBeats(4.0, clip.placement.lengthBeats);
        REQUIRE(clip.midiNotes[0].startBeat == 1.5);

        clip.setPlacementBeats(16.0, clip.placement.lengthBeats);
        REQUIRE(clip.midiNotes[0].startBeat == 1.5);

        clip.setPlacementBeats(0.0, clip.placement.lengthBeats);
        REQUIRE(clip.midiNotes[0].startBeat == 1.5);
    }
}

TEST_CASE("MidiClip - Length changes preserve note positions", "[midi][clip][length]") {
    using namespace magda;

    SECTION("Shortening clip from end preserves notes at start") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 32.0);

        // Add 4 notes at beats 0, 1, 2, 3
        for (int i = 0; i < 4; i++) {
            MidiNote note;
            note.startBeat = static_cast<double>(i);
            note.lengthBeats = 1.0;
            note.noteNumber = 60;
            note.velocity = 100;
            clip.midiNotes.push_back(note);
        }

        // Shorten clip to 2 bars
        clip.setPlacementBeats(clip.placement.startBeat, 8.0);

        // ALL notes should still have same positions
        REQUIRE(clip.midiNotes[0].startBeat == 0.0);
        REQUIRE(clip.midiNotes[1].startBeat == 1.0);
        REQUIRE(clip.midiNotes[2].startBeat == 2.0);
        REQUIRE(clip.midiNotes[3].startBeat == 3.0);

        // Notes are within new clip length, so they should all play
        double clipLengthInBeats = clip.placement.lengthBeats;
        for (const auto& note : clip.midiNotes) {
            REQUIRE(note.startBeat < clipLengthInBeats);
        }
    }

    SECTION("Extending clip doesn't shift existing notes") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(4.0, 4.0);

        MidiNote note;
        note.startBeat = 0.5;
        note.lengthBeats = 0.25;
        note.noteNumber = 72;
        note.velocity = 90;
        clip.midiNotes.push_back(note);

        double originalBeat = clip.midiNotes[0].startBeat;

        // Extend clip to 4 bars
        clip.setPlacementBeats(clip.placement.startBeat, 16.0);

        // Note position unchanged
        REQUIRE(clip.midiNotes[0].startBeat == originalBeat);
        REQUIRE(clip.midiNotes[0].startBeat == 0.5);
    }
}

TEST_CASE("MidiClip - Notes beyond clip boundary", "[midi][clip][boundary]") {
    using namespace magda;

    SECTION("Identify notes within clip length") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 8.0);

        // Add notes at various positions
        MidiNote note1;
        note1.startBeat = 0.0;  // Within boundary
        note1.lengthBeats = 1.0;
        note1.noteNumber = 60;
        clip.midiNotes.push_back(note1);

        MidiNote note2;
        note2.startBeat = 3.0;  // Within boundary
        note2.lengthBeats = 0.5;
        note2.noteNumber = 64;
        clip.midiNotes.push_back(note2);

        MidiNote note3;
        note3.startBeat = 7.0;  // Within boundary (7 < 8 beats)
        note3.lengthBeats = 1.0;
        note3.noteNumber = 67;
        clip.midiNotes.push_back(note3);

        double clipLengthInBeats = clip.placement.lengthBeats;

        // Check which notes are within boundary
        REQUIRE(clip.midiNotes[0].startBeat < clipLengthInBeats);  // note1: YES
        REQUIRE(clip.midiNotes[1].startBeat < clipLengthInBeats);  // note2: YES
        REQUIRE(clip.midiNotes[2].startBeat < clipLengthInBeats);  // note3: YES (7 < 8)
    }

    SECTION("Notes at clip boundaries") {
        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 4.0);

        MidiNote noteAtStart;
        noteAtStart.startBeat = 0.0;  // Exactly at start
        noteAtStart.lengthBeats = 1.0;
        noteAtStart.noteNumber = 60;
        clip.midiNotes.push_back(noteAtStart);

        MidiNote noteAtEnd;
        noteAtEnd.startBeat = 3.9;  // Just before end
        noteAtEnd.lengthBeats = 0.1;
        noteAtEnd.noteNumber = 64;
        clip.midiNotes.push_back(noteAtEnd);

        double clipLengthInBeats = clip.placement.lengthBeats;

        REQUIRE(clip.midiNotes[0].startBeat == 0.0);
        REQUIRE(clip.midiNotes[0].startBeat < clipLengthInBeats);
        REQUIRE(clip.midiNotes[1].startBeat < clipLengthInBeats);
    }
}

TEST_CASE("MidiNoteCommands - Observer pattern", "[midi][commands][observer]") {
    using namespace magda;

    SECTION("Commands trigger ClipManager notifications") {
        // Reset ClipManager state
        ClipManager::getInstance().shutdown();

        // Create a clip
        ClipId clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 16.0);
        REQUIRE(clipId != INVALID_CLIP_ID);

        // Add note via command
        auto cmd = std::make_unique<AddMidiNoteCommand>(clipId, 0.0, 60, 1.0, 100);
        UndoManager::getInstance().executeCommand(std::move(cmd));

        // Verify note was added
        const auto* clip = ClipManager::getInstance().getClip(clipId);
        REQUIRE(clip != nullptr);
        REQUIRE(clip->midiNotes.size() == 1);
        REQUIRE(clip->midiNotes[0].startBeat == 0.0);

        // Undo
        UndoManager::getInstance().undo();
        REQUIRE(clip->midiNotes.size() == 0);

        // Redo
        UndoManager::getInstance().redo();
        REQUIRE(clip->midiNotes.size() == 1);
    }
}

TEST_CASE("Editing a note's slide or pressure is one undo step", "[midi][commands][1571]") {
    using namespace magda;

    ClipManager::getInstance().shutdown();
    const auto clipId = ClipManager::getInstance().createMidiClipBeats(1, 0.0, 16.0);
    UndoManager::getInstance().executeCommand(
        std::make_unique<AddMidiNoteCommand>(clipId, 0.0, 60, 2.0, 100));

    const auto* clip = ClipManager::getInstance().getClip(clipId);
    REQUIRE(clip != nullptr);
    const auto& note = clip->midiNotes.front();

    const std::vector<MidiNoteExpressionPoint> swell{{0.0, 0.0}, {1.0, 0.8, 1.5}};
    UndoManager::getInstance().executeCommand(
        std::make_unique<SetNoteExpressionCommand>(clipId, 0, NoteExpression::Pressure, swell));
    CHECK(note.pressureExpression == swell);
    CHECK(note.timbreExpression.empty());

    UndoManager::getInstance().undo();
    CHECK(note.pressureExpression.empty());

    UndoManager::getInstance().redo();
    CHECK(note.pressureExpression == swell);
}

TEST_CASE("MidiClip - Real-world scenario", "[midi][clip][integration]") {
    using namespace magda;

    SECTION("Create clip at bar 1, resize from bar 5 to bar 4") {
        // This reproduces the exact bug that was fixed:
        // - Create clip bar 1-5 (4 bars)
        // - Add notes at beats 0,1,2,3
        // - Resize to bar 1-4 (3 bars)
        // - Notes should still play

        ClipInfo clip;
        clip.setMidiContent();
        clip.setPlacementBeats(0.0, 16.0);

        // Add 4 notes at start
        for (int i = 0; i < 4; i++) {
            MidiNote note;
            note.startBeat = static_cast<double>(i);
            note.lengthBeats = 1.0;
            note.noteNumber = 60;
            note.velocity = 100;
            clip.midiNotes.push_back(note);
        }

        // Verify initial state
        REQUIRE(clip.midiNotes.size() == 4);
        REQUIRE(clip.placement.startBeat == Catch::Approx(0.0));
        REQUIRE(clip.placement.lengthBeats == Catch::Approx(16.0));

        // Resize from bar 5 to bar 4
        clip.setPlacementBeats(clip.placement.startBeat, 12.0);

        // CRITICAL: Note positions must be unchanged
        REQUIRE(clip.midiNotes[0].startBeat == 0.0);
        REQUIRE(clip.midiNotes[1].startBeat == 1.0);
        REQUIRE(clip.midiNotes[2].startBeat == 2.0);
        REQUIRE(clip.midiNotes[3].startBeat == 3.0);

        // All notes still within the shortened clip (12 beats)
        double clipLengthInBeats = clip.placement.lengthBeats;
        for (const auto& note : clip.midiNotes) {
            REQUIRE(note.startBeat < clipLengthInBeats);
        }

        // Clip start unchanged
        REQUIRE(clip.placement.startBeat == Catch::Approx(0.0));
    }
}

TEST_CASE("A note keeps its place and length whatever the clip's span", "[midi][clip][boundary]") {
    using namespace magda;

    MidiNote past{60, 100, 6.0, 3.0};
    ClipOperations::normaliseMidiNote(past);
    CHECK(past.startBeat == Catch::Approx(6.0));
    CHECK(past.lengthBeats == Catch::Approx(3.0));

    MidiNote early{60, 100, -1.0, 0.001};
    ClipOperations::normaliseMidiNote(early);
    CHECK(early.startBeat == Catch::Approx(0.0));
    CHECK(early.lengthBeats == Catch::Approx(ClipOperations::MIN_MIDI_NOTE_LENGTH_BEATS));
}

TEST_CASE("Adding, moving and resizing a note ignore the clip's span",
          "[midi][clip][boundary][manager]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 4.0);
    REQUIRE(clipId != INVALID_CLIP_ID);
    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);

    SECTION("a note past the end is added whole") {
        REQUIRE(cm.addMidiNote(clipId, MidiNote{60, 100, 4.0, 1.0}));
        REQUIRE(cm.addMidiNote(clipId, MidiNote{62, 100, 3.5, 1.0}));
        REQUIRE(clip->midiNotes.size() == 2);
        CHECK(clip->midiNotes[0].startBeat == Catch::Approx(4.0));
        CHECK(clip->midiNotes[1].lengthBeats == Catch::Approx(1.0));
    }

    SECTION("a note moved and stretched past the end keeps both") {
        REQUIRE(cm.addMidiNote(clipId, MidiNote{60, 100, 1.0, 0.5}));
        MoveMidiNoteCommand move(clipId, 0, 6.0, 64);
        move.execute();
        ResizeMidiNoteCommand resize(clipId, 0, 3.0);
        resize.execute();
        CHECK(clip->midiNotes[0].startBeat == Catch::Approx(6.0));
        CHECK(clip->midiNotes[0].lengthBeats == Catch::Approx(3.0));

        resize.undo();
        move.undo();
        CHECK(clip->midiNotes[0].startBeat == Catch::Approx(1.0));
        CHECK(clip->midiNotes[0].lengthBeats == Catch::Approx(0.5));
    }

    SECTION("a trimmed clip takes a note before its start") {
        magda::test::setMidiStart(*clip, 2.0);
        REQUIRE(cm.addMidiNote(clipId, MidiNote{60, 100, 3.0, 0.5}));
        MoveMidiNoteCommand move(clipId, 0, 0.5, 60);
        move.execute();
        CHECK(clip->midiNotes[0].startBeat == Catch::Approx(0.5));
    }
}

TEST_CASE("MIDI note commands ignore invalid delete indices on undo", "[midi][undo][commands]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 4.0);
    REQUIRE(clipId != INVALID_CLIP_ID);

    MidiNote note{60, 100, 1.0, 0.5};
    REQUIRE(cm.addMidiNote(clipId, note));

    DeleteMidiNoteCommand cmd(clipId, 99);
    cmd.execute();
    cmd.undo();

    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->midiNotes.size() == 1);
    REQUIRE(clip->midiNotes[0].noteNumber == 60);
    REQUIRE(clip->midiNotes[0].startBeat == Catch::Approx(1.0));
}

TEST_CASE("MIDI batch move undo restores valid notes when invalid indices are skipped",
          "[midi][undo][commands]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 8.0);
    REQUIRE(clipId != INVALID_CLIP_ID);

    REQUIRE(cm.addMidiNote(clipId, {60, 100, 0.0, 0.5}));
    REQUIRE(cm.addMidiNote(clipId, {61, 100, 1.0, 0.5}));
    REQUIRE(cm.addMidiNote(clipId, {62, 100, 2.0, 0.5}));

    std::vector<MoveMultipleMidiNotesCommand::NoteMove> moves{
        {99, 6.0, 80},
        {1, 3.0, 70},
    };
    MoveMultipleMidiNotesCommand cmd(clipId, std::move(moves));
    cmd.execute();

    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->midiNotes[1].startBeat == Catch::Approx(3.0));
    REQUIRE(clip->midiNotes[1].noteNumber == 70);

    cmd.undo();

    REQUIRE(clip->midiNotes[1].startBeat == Catch::Approx(1.0));
    REQUIRE(clip->midiNotes[1].noteNumber == 61);
}

TEST_CASE("MIDI quantize undo restores valid notes when invalid indices are skipped",
          "[midi][undo][commands]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 8.0);
    REQUIRE(clipId != INVALID_CLIP_ID);

    REQUIRE(cm.addMidiNote(clipId, {60, 100, 0.0, 0.5}));
    REQUIRE(cm.addMidiNote(clipId, {61, 100, 1.2, 0.7}));

    QuantizeMidiNotesCommand cmd(clipId, {99, 1}, 1.0, QuantizeMode::StartAndLength);
    cmd.execute();

    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->midiNotes[1].startBeat == Catch::Approx(1.0));
    REQUIRE(clip->midiNotes[1].lengthBeats == Catch::Approx(1.0));

    cmd.undo();

    REQUIRE(clip->midiNotes[1].startBeat == Catch::Approx(1.2));
    REQUIRE(clip->midiNotes[1].lengthBeats == Catch::Approx(0.7));
}

TEST_CASE("A bend that reads backwards plays the bar's notes in reverse", "[midi][timebend]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 4.0);
    for (int i = 0; i < 4; ++i)
        REQUIRE(cm.addMidiNote(clipId, {60 + i, 100, static_cast<double>(i), 0.5}));

    auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::Backwards);
    bend.on = true;
    cm.setTimeBend(clipId, bend);

    // The bar's first beat waits for the next bar's downbeat, so three strikes are played.
    const auto played = playedNotes(*cm.getClip(clipId), 4.0);
    REQUIRE(played.size() == 3);
    CHECK(played[0].noteIndex == 3);
    CHECK(played[0].startBeat == Catch::Approx(1.0));
    CHECK(played[1].noteIndex == 2);
    CHECK(played[2].noteIndex == 1);

    // The notes themselves are where they were written.
    for (int i = 0; i < 4; ++i)
        CHECK(cm.getClip(clipId)->midiNotes[static_cast<size_t>(i)].startBeat == Catch::Approx(i));
}

TEST_CASE("A bend that goes there and back plays a note twice", "[midi][timebend]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 4.0);
    REQUIRE(cm.addMidiNote(clipId, {64, 100, 1.0, 0.25}));

    auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::ThereAndBack);
    bend.on = true;
    cm.setTimeBend(clipId, bend);

    const auto played = playedNotes(*cm.getClip(clipId), 4.0);
    REQUIRE(played.size() == 2);
    CHECK(played[0].startBeat == Catch::Approx(0.5).margin(1e-6));
    CHECK(played[1].startBeat == Catch::Approx(3.5).margin(1e-6));
}

TEST_CASE("Without a bend every note plays where it is written", "[midi][timebend]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 4.0);
    REQUIRE(cm.addMidiNote(clipId, {60, 100, 0.5, 0.5}));

    const auto played = playedNotes(*cm.getClip(clipId), 4.0);
    REQUIRE(played.size() == 1);
    CHECK(played[0].startBeat == 0.5);
}

TEST_CASE("A note's strikes are its first and the ones after it", "[midi][timebend]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    const ClipId clipId = cm.createMidiClipBeats(1, 0.0, 4.0);
    REQUIRE(cm.addMidiNote(clipId, {64, 100, 1.0, 0.25}));

    auto strikes = noteStrikes(*cm.getClip(clipId), 4.0);
    REQUIRE(strikes.first.size() == 1);
    CHECK(strikes.first[0] == 1.0);
    CHECK(strikes.repeats.empty());

    auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::ThereAndBack);
    bend.on = true;
    cm.setTimeBend(clipId, bend);
    strikes = noteStrikes(*cm.getClip(clipId), 4.0);
    REQUIRE(strikes.first[0].has_value());
    CHECK(*strikes.first[0] == Catch::Approx(0.5).margin(1e-6));
    REQUIRE(strikes.repeats.size() == 1);
    CHECK(strikes.repeats[0].noteIndex == 0);
    CHECK(strikes.repeats[0].startBeat == Catch::Approx(3.5).margin(1e-6));

    // Asked for one beat, the answer is the same, on a cycle's edge and past the clip too.
    for (const auto shape :
         {sdk::sequencer::TimeBendShape::ThereAndBack, sdk::sequencer::TimeBendShape::Backwards,
          sdk::sequencer::TimeBendShape::HoldThenCatchUp}) {
        auto shaped = sdk::sequencer::makeTimeBend(shape);
        shaped.on = true;
        shaped.cycles = 2;
        cm.setTimeBend(clipId, shaped);
        for (const double beat : {0.0, 0.3, 1.0, 2.0, 2.7, 3.9, 5.0}) {
            auto probe = *cm.getClip(clipId);
            probe.midiNotes[0].startBeat = beat;
            const auto expected = playedNotes(probe, 4.0);
            const auto actual = strikesAt(probe, beat, 4.0);
            CAPTURE(beat);
            REQUIRE(actual.size() == expected.size());
            for (size_t i = 0; i < actual.size(); ++i)
                CHECK(actual[i] == Catch::Approx(expected[i].startBeat).margin(1e-6));
        }
    }

    // A curve that starts halfway up never reaches the note.
    bend.setCurve(std::vector<sdk::CurvePointData>{{.phase = 0.0f, .value = 0.5f},
                                                   {.phase = 1.0f, .value = 1.0f}});
    cm.setTimeBend(clipId, bend);
    CHECK_FALSE(noteStrikes(*cm.getClip(clipId), 4.0).first[0].has_value());
}

TEST_CASE("Baking writes what the bend plays, turns it off, and undoes exactly",
          "[midi][commands][timebend]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 4.0);
    REQUIRE(cm.addMidiNote(clipId, {64, 100, 1.0, 0.25}));

    auto bend = sdk::sequencer::makeTimeBend(sdk::sequencer::TimeBendShape::ThereAndBack);
    bend.on = true;
    cm.setTimeBend(clipId, bend);

    BakeClipTimeBendCommand cmd(clipId, 4.0);
    cmd.execute();

    const auto* clip = cm.getClip(clipId);
    CHECK_FALSE(clip->timeBend.on);
    REQUIRE(clip->midiNotes.size() == 2);
    CHECK(clip->midiNotes[0].startBeat == Catch::Approx(0.5).margin(1e-6));
    CHECK(clip->midiNotes[1].startBeat == Catch::Approx(3.5).margin(1e-6));
    CHECK(clip->midiNotes[0].id != clip->midiNotes[1].id);

    cmd.undo();

    CHECK(clip->timeBend.on);
    REQUIRE(clip->midiNotes.size() == 1);
    CHECK(clip->midiNotes[0].startBeat == Catch::Approx(1.0));
}

TEST_CASE("SliceMidiNotesCommand reports every new slice index", "[midi][commands][slice]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId clipId = cm.createMidiClipBeats(1, 0.0, 8.0);
    REQUIRE(clipId != INVALID_CLIP_ID);

    REQUIRE(cm.addMidiNote(clipId, {60, 100, 0.0, 1.0}));
    REQUIRE(cm.addMidiNote(clipId, {61, 100, 2.0, 1.0}));
    REQUIRE(cm.addMidiNote(clipId, {62, 100, 4.0, 1.0}));

    SliceMidiNotesCommand cmd(clipId, {0, 2}, 4);
    cmd.execute();

    const auto& sliced = cmd.getSlicedNoteIndices();
    REQUIRE(sliced == std::vector<size_t>{0, 1, 2, 3, 5, 6, 7, 8});

    auto* clip = cm.getClip(clipId);
    REQUIRE(clip != nullptr);
    REQUIRE(clip->midiNotes.size() == 9);
    REQUIRE(clip->midiNotes[4].noteNumber == 61);

    cmd.undo();
    REQUIRE(cmd.getSlicedNoteIndices().empty());
    REQUIRE(clip->midiNotes.size() == 3);
}

TEST_CASE("MoveMidiNoteBetweenClipsCommand keeps source note when destination insert cannot run",
          "[midi][undo][commands]") {
    using namespace magda;

    auto& cm = ClipManager::getInstance();
    cm.clearAllClips();
    ClipId sourceId = cm.createMidiClipBeats(1, 0.0, 4.0);
    ClipId destId = cm.createMidiClipBeats(1, 4.0, 4.0);
    REQUIRE(sourceId != INVALID_CLIP_ID);
    REQUIRE(destId != INVALID_CLIP_ID);

    REQUIRE(cm.addMidiNote(sourceId, {60, 100, 1.0, 0.5}));
    auto* dest = cm.getClip(destId);
    REQUIRE(dest != nullptr);
    dest->setPlacementBeats(4.0, 0.0);

    MoveMidiNoteBetweenClipsCommand cmd(sourceId, 0, destId, 0.0, 62);
    cmd.execute();
    cmd.undo();

    auto* source = cm.getClip(sourceId);
    REQUIRE(source != nullptr);
    REQUIRE(source->midiNotes.size() == 1);
    REQUIRE(source->midiNotes[0].noteNumber == 60);
    REQUIRE(dest->midiNotes.empty());
}

// Flatten unrolls a looped clip's notes across its whole length. It has to turn
// looping off with them: while the flag stayed on, TE kept looping the first
// cycle and getMidiVisibleRange clipped the note list to one loop length, so a
// flattened clip played only its first loop however many cycles were written.
TEST_CASE("flattenMidiClip - unrolled loops stop looping", "[midi][clip][flatten]") {
    using namespace magda;

    ClipInfo clip;
    clip.setMidiContent();
    clip.setPlacementBeats(0.0, 16.0);
    clip.loopEnabled = true;
    magda::test::setMidiLoopLength(clip, 4.0);

    MidiNote note;
    note.noteNumber = 60;
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;
    note.velocity = 100;
    clip.midiNotes.push_back(note);

    ClipOperations::flattenMidiClip(clip);

    SECTION("every cycle is written out") {
        REQUIRE(clip.midiNotes.size() == 4);
        CHECK(clip.midiNotes[0].startBeat == Catch::Approx(0.0));
        CHECK(clip.midiNotes[1].startBeat == Catch::Approx(4.0));
        CHECK(clip.midiNotes[2].startBeat == Catch::Approx(8.0));
        CHECK(clip.midiNotes[3].startBeat == Catch::Approx(12.0));
    }

    SECTION("the clip stops looping, so all of it reaches the engine") {
        CHECK_FALSE(clip.loopEnabled);
        CHECK(clip.midiFold().anchorBeats == Catch::Approx(0.0));

        // The editors frame the whole clip now, not one loop.
        const auto range = ClipOperations::getMidiVisibleRange(clip);
        CHECK(range.startBeat == Catch::Approx(0.0));
        CHECK(range.lengthBeats == Catch::Approx(16.0));
    }
}

TEST_CASE("A loop shorter than the clip keeps every note in the editor", "[midi][clip][loop]") {
    using namespace magda;

    ClipInfo clip;
    clip.setMidiContent();
    clip.setPlacementBeats(0.0, 16.0);
    clip.loopEnabled = true;
    magda::test::setMidiLoopStart(clip, 4.0);
    magda::test::setMidiLoopLength(clip, 8.0);

    CHECK(ClipOperations::getMidiVisibleRange(clip).startBeat == Catch::Approx(0.0));
    CHECK(ClipOperations::getMidiVisibleRange(clip).endBeat() == Catch::Approx(16.0));

    SECTION("a loop past the clip end widens the window to the loop end") {
        clip.setPlacementBeats(0.0, 4.0);
        const auto range = ClipOperations::getMidiVisibleRange(clip);
        CHECK(range.startBeat == Catch::Approx(0.0));
        CHECK(range.endBeat() == Catch::Approx(12.0));
    }
}
