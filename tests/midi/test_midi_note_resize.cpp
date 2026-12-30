// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/MidiNoteCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

using namespace magda;
using Catch::Approx;

namespace {

MidiNote noteAt(double startBeat, double lengthBeats) {
    MidiNote note;
    note.startBeat = startBeat;
    note.lengthBeats = lengthBeats;
    return note;
}

}  // namespace

TEST_CASE("A note resized from either edge", "[midi][resize]") {
    SECTION("the right edge moves the end") {
        const auto note = resizedMidiNote(noteAt(2.0, 1.0), 0.5, false);
        CHECK(note.startBeat == Approx(2.0));
        CHECK(note.lengthBeats == Approx(1.5));
    }

    SECTION("the left edge moves the start and keeps the end") {
        const auto note = resizedMidiNote(noteAt(2.0, 1.0), -0.25, true);
        CHECK(note.startBeat == Approx(2.25));
        CHECK(note.lengthBeats == Approx(0.75));
    }

    SECTION("a left trim past the shortest length still keeps the end") {
        const auto note = resizedMidiNote(noteAt(2.0, 0.25), -1.0, true);
        CHECK(note.lengthBeats == Approx(1.0 / 16.0));
        CHECK(note.startBeat + note.lengthBeats == Approx(2.25));
    }

    SECTION("a left extension stops at beat 0 and keeps the end") {
        const auto note = resizedMidiNote(noteAt(0.5, 1.0), 1.0, true);
        CHECK(note.startBeat == Approx(0.0));
        CHECK(note.lengthBeats == Approx(1.5));
    }
}

TEST_CASE("Resizing several notes is one undo step", "[midi][resize]") {
    auto& clipManager = ClipManager::getInstance();
    auto& undo = UndoManager::getInstance();
    clipManager.clearAllClips();
    TrackManager::getInstance().clearAllTracks();
    undo.clearHistory();

    const auto clipId = clipManager.createMidiClipBeats(
        TrackManager::getInstance().createTrack("T", TrackType::Media), 0.0, 16.0,
        ClipView::Arrangement);
    auto& notes = clipManager.getClip(clipId)->midiNotes;
    notes = {noteAt(1.0, 1.0), noteAt(4.0, 2.0), noteAt(8.0, 1.0)};

    resizeMidiNotesWithUndo(clipId, {0, 1, 7}, -0.5, true);
    CHECK(notes[0].startBeat == Approx(1.5));
    CHECK(notes[0].lengthBeats == Approx(0.5));
    CHECK(notes[1].startBeat == Approx(4.5));
    CHECK(notes[1].lengthBeats == Approx(1.5));
    CHECK(notes[2].startBeat == Approx(8.0));
    CHECK(notes[2].lengthBeats == Approx(1.0));

    REQUIRE(undo.undo());
    CHECK(notes[0].startBeat == Approx(1.0));
    CHECK(notes[0].lengthBeats == Approx(1.0));
    CHECK(notes[1].startBeat == Approx(4.0));
    CHECK(notes[1].lengthBeats == Approx(2.0));
    CHECK_FALSE(undo.canUndo());
}
