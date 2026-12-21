// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/MidiNoteCommands.hpp"

using namespace magda;

namespace {

MidiEventState threeNotes() {
    MidiEventState state;
    for (int i = 0; i < 3; ++i) {
        MidiNote note;
        note.noteNumber = 60 + i;
        note.startBeat = i;
        note.id = static_cast<EventId>(i + 1);
        state.notes.push_back(note);
    }
    return state;
}

}  // namespace

TEST_CASE("Muting notes", "[midi][mute][3771]") {
    auto state = threeNotes();

    SECTION("a partly muted selection is not all muted") {
        state.notes[0].muted = true;
        CHECK_FALSE(allMidiNotesMuted(state, {0, 1}));
        CHECK(allMidiNotesMuted(state, {0}));
        CHECK_FALSE(allMidiNotesMuted(state, {}));
        CHECK_FALSE(allMidiNotesMuted(state, {0, 7}));
    }

    SECTION("setting mute changes only the named notes") {
        const auto after = setMidiNotesMuted(state, {0, 2, 7}, true);
        REQUIRE(after.has_value());
        CHECK(after->notes[0].muted);
        CHECK_FALSE(after->notes[1].muted);
        CHECK(after->notes[2].muted);
    }

    SECTION("nothing to change gives no new state") {
        state.notes[1].muted = true;
        CHECK_FALSE(setMidiNotesMuted(state, {1}, true).has_value());
        CHECK_FALSE(setMidiNotesMuted(state, {7}, true).has_value());
        CHECK(setMidiNotesMuted(state, {1}, false).has_value());
    }
}
