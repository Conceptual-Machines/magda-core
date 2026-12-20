// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <utility>
#include <vector>

#include "../MidiClipTestAccess.hpp"
#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/ClipPropertyCommands.hpp"
#include "magda/daw/core/MidiClipEdit.hpp"
#include "magda/daw/core/MidiNoteCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"

/**
 * @file test_midi_clip_spec.cpp
 * @brief One test per rule of docs/specs/midi-clip-model.md, named by its rule ID.
 */

using namespace magda;
using Catch::Approx;

namespace {

constexpr double kBpm = 120.0;

/// A clip with one note per content beat, pitch 60 + beat, half a beat long.
ClipInfo noteEveryBeat(double startBeat, double lengthBeats, int notes = 12) {
    ClipInfo clip;
    clip.id = 700;
    clip.view = ClipView::Arrangement;
    clip.setMidiContent();
    clip.setPlacementBeats(startBeat, lengthBeats);
    for (int i = 0; i < notes; ++i) {
        MidiNote note;
        note.noteNumber = 60 + i;
        note.velocity = 100;
        note.startBeat = static_cast<double>(i);
        note.lengthBeats = 0.5;
        clip.midiNotes.push_back(note);
    }
    return clip;
}

/// (clip beat, content beat) of every note-on the clip plays.
std::vector<std::pair<double, double>> noteOns(const ClipInfo& clip) {
    std::vector<std::pair<double, double>> out;
    forEachPlayedRange(clip.midiFold(), clip.placement.lengthBeats,
                       [&](const MidiFoldPass& pass, double from, double to) {
                           for (const auto& note : clip.midiNotes)
                               if (note.startBeat >= from && note.startBeat < to)
                                   out.emplace_back(pass.timelineOfContentZero + note.startBeat,
                                                    note.startBeat);
                       });
    std::sort(out.begin(), out.end());
    return out;
}

/// The content beat of each note-on, in playing order.
std::vector<double> contentPlayed(const ClipInfo& clip) {
    std::vector<double> out;
    for (const auto& [at, content] : noteOns(clip))
        out.push_back(content);
    return out;
}

/// Timeline beats and pitches of every note-on, for comparing clips.
std::vector<std::pair<double, int>> timelineNoteOns(const ClipInfo& clip) {
    std::vector<std::pair<double, int>> out;
    forEachPlayedRange(clip.midiFold(), clip.placement.lengthBeats,
                       [&](const MidiFoldPass& pass, double from, double to) {
                           for (const auto& note : clip.midiNotes)
                               if (note.startBeat >= from && note.startBeat < to)
                                   out.emplace_back(clip.placement.startBeat +
                                                        pass.timelineOfContentZero + note.startBeat,
                                                    note.noteNumber);
                       });
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<double> loopReturns(const ClipInfo& clip) {
    std::vector<double> out;
    forEachLoopReturn(clip.midiFold(), clip.placement.lengthBeats,
                      [&](double at) { out.push_back(at); });
    return out;
}

void requireBeats(const std::vector<double>& actual, const std::vector<double>& expected) {
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i)
        REQUIRE(actual[i] == Approx(expected[i]));
}

void requireSameFold(const MidiFold& actual, const MidiFold& expected) {
    REQUIRE(actual.anchorBeats == Approx(expected.anchorBeats));
    REQUIRE(actual.loopStartBeats == Approx(expected.loopStartBeats));
    REQUIRE(actual.loopLengthBeats == Approx(expected.loopLengthBeats));
    REQUIRE(actual.loopEnabled == expected.loopEnabled);
}

void requireSameTimeline(const std::vector<std::pair<double, int>>& actual,
                         const std::vector<std::pair<double, int>>& expected) {
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i) {
        REQUIRE(actual[i].first == Approx(expected[i].first));
        REQUIRE(actual[i].second == expected[i].second);
    }
}

struct Fixture {
    TrackId track;

    Fixture() {
        ClipManager::getInstance().clearAllClips();
        TrackManager::getInstance().clearAllTracks();
        track = TrackManager::getInstance().createTrack("MIDI");
    }

    ~Fixture() {
        ClipManager::getInstance().clearAllClips();
        TrackManager::getInstance().clearAllTracks();
    }

    ClipId place(ClipInfo clip) {
        clip.trackId = track;
        ClipManager::getInstance().restoreClip(clip);
        return clip.id;
    }
};

const ClipInfo& live(ClipId id) {
    const auto* clip = ClipManager::getInstance().getClip(id);
    REQUIRE(clip != nullptr);
    return *clip;
}

}  // namespace

TEST_CASE("P1: loop off plays the content from the start", "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 4.0);
    MidiClipEdit::restore(clip, 2.0, 0.0, 2.0);
    requireBeats(contentPlayed(clip), {2.0, 3.0, 4.0, 5.0});
    REQUIRE(loopReturns(clip).empty());
}

TEST_CASE("P2: loop on repeats the region from the start", "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 6.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 1.0, 1.0, 2.0);
    requireBeats(contentPlayed(clip), {1.0, 2.0, 1.0, 2.0, 1.0, 2.0});
    requireBeats(loopReturns(clip), {2.0, 4.0});

    SECTION("A start inside the region plays the rest of it first") {
        MidiClipEdit::restore(clip, 2.0, 1.0, 2.0);
        requireBeats(contentPlayed(clip), {2.0, 1.0, 2.0, 1.0, 2.0, 1.0});
        requireBeats(loopReturns(clip), {1.0, 3.0, 5.0});
    }
}

TEST_CASE("P3: a start before the loop plays once into it", "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 8.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 2.0, 2.0);
    requireBeats(contentPlayed(clip), {0.0, 1.0, 2.0, 3.0, 2.0, 3.0, 2.0, 3.0});
    requireBeats(loopReturns(clip), {4.0, 6.0});
}

TEST_CASE("P4: while the loop is on, the start stays before the loop end", "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 8.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 0.0, 2.0);

    SECTION("A start moved past the loop end takes the region along") {
        MidiClipEdit::setStart(clip, 3.0);
        REQUIRE(clip.midiFold().anchorBeats == Approx(3.0));
        REQUIRE(clip.midiFold().loopStartBeats == Approx(3.0));
        REQUIRE(clip.midiFold().loopLengthBeats == Approx(2.0));
    }

    SECTION("A loop end moved to the start takes the start to the loop start") {
        MidiClipEdit::restore(clip, 3.0, 2.0, 2.0);
        MidiClipEdit::setLoopRegion(clip, 1.0, 2.0);
        REQUIRE(clip.midiFold().anchorBeats == Approx(1.0));
    }

    SECTION("Loop off, the start goes anywhere") {
        clip.loopEnabled = false;
        MidiClipEdit::setStart(clip, 5.0);
        REQUIRE(clip.midiFold().loopStartBeats == Approx(0.0));
    }

    SECTION("Loop on over a start past the region takes the region along") {
        clip.loopEnabled = false;
        MidiClipEdit::setStart(clip, 5.0);
        MidiClipEdit::setLoopEnabled(clip, true);
        REQUIRE(clip.midiFold().loopStartBeats == Approx(5.0));
        REQUIRE(clip.midiFold().loopLengthBeats == Approx(2.0));
    }
}

TEST_CASE("L1: loop on keeps the region, or covers what the clip shows", "[clip][midi][spec]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();

    SECTION("A clip with no region gets start .. clip length") {
        auto clip = noteEveryBeat(0.0, 4.0);
        MidiClipEdit::restore(clip, 2.0, 0.0, 0.0);
        const ClipId id = fixture.place(clip);
        const auto before = timelineNoteOns(live(id));
        cm.setClipLoopEnabled(id, true, kBpm);
        REQUIRE(live(id).midiFold().loopStartBeats == Approx(2.0));
        REQUIRE(live(id).midiFold().loopLengthBeats == Approx(4.0));
        requireSameTimeline(timelineNoteOns(live(id)), before);
    }

    SECTION("A set region stays") {
        auto clip = noteEveryBeat(0.0, 8.0);
        MidiClipEdit::restore(clip, 0.0, 1.0, 2.0);
        const ClipId id = fixture.place(clip);
        cm.setClipLoopEnabled(id, true, kBpm);
        REQUIRE(live(id).midiFold().anchorBeats == Approx(0.0));
        REQUIRE(live(id).midiFold().loopStartBeats == Approx(1.0));
        REQUIRE(live(id).midiFold().loopLengthBeats == Approx(2.0));
    }
}

TEST_CASE("L2, L3: loop off keeps the start, and toggling changes nothing", "[clip][midi][spec]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();
    auto clip = noteEveryBeat(4.0, 10.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 1.0, 2.0, 3.0);
    const ClipId id = fixture.place(clip);
    const auto fold = live(id).midiFold();
    const auto before = timelineNoteOns(live(id));

    cm.setClipLoopEnabled(id, false, kBpm);
    REQUIRE(live(id).midiFold().anchorBeats == Approx(1.0));
    requireBeats(contentPlayed(live(id)), {1, 2, 3, 4, 5, 6, 7, 8, 9, 10});

    cm.setClipLoopEnabled(id, true, kBpm);
    requireSameFold(live(id).midiFold(), fold);
    requireSameTimeline(timelineNoteOns(live(id)), before);
}

TEST_CASE("E1: the left edge keeps every note where it sounds", "[clip][midi][spec]") {
    SECTION("Trimming in and back out restores a looped clip") {
        auto clip = noteEveryBeat(8.0, 12.0);
        clip.loopEnabled = true;
        MidiClipEdit::restore(clip, 1.0, 0.0, 3.0);
        const auto fold = clip.midiFold(0.0);
        auto trimmed = clip;
        ClipOperations::resizeContainerFromLeftBeats(trimmed, 5.0, kBpm);
        REQUIRE(trimmed.placement.startBeat == Approx(15.0));
        ClipOperations::resizeContainerFromLeftBeats(trimmed, 12.0, kBpm);
        requireSameFold(trimmed.midiFold(0.0), fold);
        requireSameTimeline(timelineNoteOns(trimmed), timelineNoteOns(clip));
    }

    SECTION("Moved earlier with the loop off, the edge reads what came before") {
        auto clip = noteEveryBeat(8.0, 4.0);
        MidiClipEdit::restore(clip, 3.0, 0.0, 0.0);
        ClipOperations::resizeContainerFromLeftBeats(clip, 6.0, kBpm);
        REQUIRE(clip.midiFold().anchorBeats == Approx(1.0));
        requireBeats(contentPlayed(clip), {1, 2, 3, 4, 5, 6});
    }
}

TEST_CASE("E1: an edge resize at 125 BPM leaves the start exact", "[clip][midi][spec]") {
    // Through seconds, extending this clip by 8 beats left a start of 7.999999999999993,
    // just past the loop's first note.
    constexpr double bpm = 125.0;
    Fixture fixture;
    auto clip = noteEveryBeat(168.0, 32.0, 8);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 0.0, 8.0);
    const ClipId id = fixture.place(clip);

    ClipManager::getInstance().resizeClipBeats(id, 40.0, true, bpm);
    REQUIRE(live(id).placement.startBeat == 160.0);
    REQUIRE(live(id).placement.lengthBeats == 40.0);
    REQUIRE(live(id).midiFold().anchorBeats == 0.0);

    ClipManager::getInstance().resizeClipBeats(id, 36.0, true, bpm);
    REQUIRE(live(id).midiFold().anchorBeats == 4.0);
    ClipManager::getInstance().resizeClipBeats(id, 40.0, true, bpm);
    REQUIRE(live(id).midiFold().anchorBeats == 0.0);

    ClipManager::getInstance().resizeClipBeats(id, 33.0, false, bpm);
    REQUIRE(live(id).placement.lengthBeats == 33.0);
}

TEST_CASE("S1: a split at 125 BPM starts the right half exactly at the split",
          "[clip][midi][spec]") {
    constexpr double bpm = 125.0;
    Fixture fixture;
    auto clip = noteEveryBeat(152.0, 40.0, 8);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 0.0, 8.0);
    const ClipId id = fixture.place(clip);

    const ClipId right = ClipManager::getInstance().splitClipAtBeat(id, 160.0, bpm);
    REQUIRE(right != INVALID_CLIP_ID);
    REQUIRE(live(id).placement.lengthBeats == 8.0);
    REQUIRE(live(right).placement.startBeat == 160.0);
    REQUIRE(live(right).placement.lengthBeats == 32.0);
    REQUIRE(live(right).midiFold().anchorBeats == 0.0);
}

TEST_CASE("E2: the right edge changes the length only", "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 8.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 1.0, 0.0, 3.0);
    const auto fold = clip.midiFold(0.0);
    ClipOperations::resizeContainerFromRightBeats(clip, 3.0 * kBpm / 60.0, kBpm);
    REQUIRE(clip.placement.lengthBeats == Approx(6.0));
    requireSameFold(clip.midiFold(0.0), fold);
}

TEST_CASE("R1: the editor's loop region edit stores exact beats in one undo step",
          "[clip][midi][spec]") {
    Fixture fixture;
    auto clip = noteEveryBeat(160.0, 32.0, 8);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 0.0, 8.0);
    const ClipId id = fixture.place(clip);

    SetMidiClipLoopRegionBeatsCommand command(id, 2.0, 4.0);
    command.execute();
    REQUIRE(live(id).midiFold().loopStartBeats == 2.0);
    REQUIRE(live(id).midiFold().loopLengthBeats == 4.0);
    REQUIRE(live(id).placement.startBeat == 160.0);

    command.undo();
    REQUIRE(live(id).midiFold().loopStartBeats == 0.0);
    REQUIRE(live(id).midiFold().loopLengthBeats == 8.0);
}

TEST_CASE("R1: the loop region changes nothing else", "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 8.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 1.0, 0.0, 4.0);
    MidiClipEdit::setLoopRegion(clip, 2.0, 3.0);
    REQUIRE(clip.midiFold().anchorBeats == Approx(1.0));
    REQUIRE(clip.midiNotes.size() == 12);
}

TEST_CASE("S1: a split plays what the clip played and keeps every note", "[clip][midi][spec]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();
    auto clip = noteEveryBeat(4.0, 10.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 2.0, 2.0);
    const ClipId id = fixture.place(clip);
    const auto before = timelineNoteOns(live(id));

    const ClipId right = cm.splitClipAtBeat(id, 7.0, kBpm);
    REQUIRE(right != INVALID_CLIP_ID);
    auto after = timelineNoteOns(live(id));
    const auto rightOns = timelineNoteOns(live(right));
    after.insert(after.end(), rightOns.begin(), rightOns.end());
    std::sort(after.begin(), after.end());
    requireSameTimeline(after, before);

    REQUIRE(live(id).midiNotes.size() == 12);
    REQUIRE(live(right).midiNotes.size() == 12);
    REQUIRE(live(id).midiFold().anchorBeats == Approx(0.0));
    REQUIRE(live(right).midiFold().anchorBeats == Approx(3.0));
    REQUIRE(live(right).midiFold().loopStartBeats == Approx(2.0));
    REQUIRE(live(right).midiFold().loopLengthBeats == Approx(2.0));
    REQUIRE(live(right).loopEnabled);
}

TEST_CASE("F1: flatten writes what played, with no loop", "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 8.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 2.0, 2.0);
    const auto before = timelineNoteOns(clip);
    ClipOperations::flattenMidiClip(clip);
    REQUIRE_FALSE(clip.loopEnabled);
    requireSameFold(clip.midiFold(0.0), MidiFold{0.0, 0.0, false, 0.0, 0.0});
    requireSameTimeline(timelineNoteOns(clip), before);
}

TEST_CASE("J1: join plays both clips, with no loop", "[clip][midi][spec]") {
    Fixture fixture;
    auto left = noteEveryBeat(0.0, 4.0);
    left.loopEnabled = true;
    MidiClipEdit::restore(left, 1.0, 1.0, 2.0);
    auto right = noteEveryBeat(4.0, 2.0);
    right.id = 701;
    MidiClipEdit::restore(right, 5.0, 0.0, 0.0);
    const ClipId leftId = fixture.place(left);
    const ClipId rightId = fixture.place(right);

    auto expected = timelineNoteOns(live(leftId));
    const auto rightOns = timelineNoteOns(live(rightId));
    expected.insert(expected.end(), rightOns.begin(), rightOns.end());
    std::sort(expected.begin(), expected.end());

    JoinClipsCommand join(leftId, rightId, kBpm);
    REQUIRE(join.canExecute());
    join.execute();
    REQUIRE_FALSE(live(leftId).loopEnabled);
    REQUIRE(live(leftId).placement.lengthBeats == Approx(6.0));
    requireSameTimeline(timelineNoteOns(live(leftId)), expected);
}

TEST_CASE("P4: undo and redo of a merged loop drag replay what it made", "[clip][midi][spec]") {
    Fixture fixture;
    auto clip = noteEveryBeat(0.0, 16.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 6.0, 0.0, 8.0);
    const ClipId id = fixture.place(clip);

    // Shrinking past the start takes it to the loop start; growing back leaves it there.
    SetMidiClipLoopLengthBeatsCommand shrink(id, 4.0, kBpm);
    shrink.execute();
    REQUIRE(live(id).midiFold().anchorBeats == Approx(0.0));
    SetMidiClipLoopLengthBeatsCommand grow(id, 8.0, kBpm);
    grow.execute();
    REQUIRE(shrink.canMergeWith(&grow));
    shrink.mergeWith(&grow);

    shrink.undo();
    REQUIRE(live(id).midiFold().anchorBeats == Approx(6.0));
    shrink.execute();
    REQUIRE(live(id).midiFold().anchorBeats == Approx(0.0));
    REQUIRE(live(id).midiFold().loopLengthBeats == Approx(8.0));
}

TEST_CASE("A Session clip's notes play through its start and one loop, whatever its placement",
          "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 4.0);
    clip.view = ClipView::Session;
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 0.0, 0.0, 8.0);

    CHECK(ClipOperations::midiNotePlays(clip, clip.midiNotes[5]));
    CHECK(ClipOperations::midiNotePlays(clip, clip.midiNotes[7]));
    CHECK_FALSE(ClipOperations::midiNotePlays(clip, clip.midiNotes[8]));
}

TEST_CASE("Each half of a split flattens to only what it plays, as MIDI export writes it",
          "[clip][midi][spec]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();
    auto clip = noteEveryBeat(0.0, 8.0, 0);
    for (const double beat : {1.0, 5.0}) {
        MidiNote note;
        note.noteNumber = 60;
        note.velocity = 100;
        note.startBeat = beat;
        note.lengthBeats = 0.5;
        clip.midiNotes.push_back(note);
    }
    const ClipId id = fixture.place(clip);
    const ClipId right = cm.splitClipAtBeat(id, 4.0, kBpm);
    REQUIRE(right != INVALID_CLIP_ID);

    auto left = live(id);
    ClipOperations::flattenMidiClip(left);
    REQUIRE(left.midiNotes.size() == 1);
    CHECK(left.midiNotes[0].startBeat == Approx(1.0));

    auto second = live(right);
    ClipOperations::flattenMidiClip(second);
    REQUIRE(second.midiNotes.size() == 1);
    CHECK(second.midiNotes[0].startBeat == Approx(1.0));
}

TEST_CASE("F1: flatten starts with each controller where playback chases it",
          "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 4.0, 0);
    clip.midiProgramChangeData.push_back(MidiProgramChangeData{.program = 12, .beatPosition = 0.0});
    clip.midiCCData.push_back(MidiCCData{.controller = 7, .value = 20, .beatPosition = 0.0});
    clip.midiCCData.push_back(MidiCCData{.controller = 7, .value = 90, .beatPosition = 2.0});
    clip.midiCCData.push_back(MidiCCData{.controller = 7, .value = 50, .beatPosition = 5.0});
    MidiClipEdit::restore(clip, 4.0, 0.0, 0.0);

    auto flat = clip;
    ClipOperations::flattenMidiClip(flat);
    REQUIRE(flat.midiProgramChangeData.size() == 1);
    CHECK(flat.midiProgramChangeData[0].program == 12);
    CHECK(flat.midiProgramChangeData[0].beatPosition == Approx(0.0));
    REQUIRE(flat.midiCCData.size() == 2);
    CHECK(flat.midiCCData[0].value == 90);
    CHECK(flat.midiCCData[0].beatPosition == Approx(0.0));
    CHECK(flat.midiCCData[1].value == 50);
    CHECK(flat.midiCCData[1].beatPosition == Approx(1.0));

    // A loop wrap carries on from the pass before, so nothing is chased there.
    auto looped = noteEveryBeat(0.0, 8.0, 0);
    looped.midiCCData.push_back(MidiCCData{.controller = 7, .value = 20, .beatPosition = 0.0});
    looped.midiCCData.push_back(MidiCCData{.controller = 7, .value = 90, .beatPosition = 6.0});
    looped.loopEnabled = true;
    MidiClipEdit::restore(looped, 4.0, 4.0, 4.0);
    ClipOperations::flattenMidiClip(looped);
    REQUIRE(looped.midiCCData.size() == 3);
    CHECK(looped.midiCCData[0].value == 20);
    CHECK(looped.midiCCData[1].beatPosition == Approx(2.0));
    CHECK(looped.midiCCData[2].beatPosition == Approx(6.0));
}

TEST_CASE("B1: Set 1 Here moves beat 1 and nothing else, in one undo step", "[clip][midi][spec]") {
    Fixture fixture;
    auto clip = noteEveryBeat(4.0, 8.0);
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 1.0, 2.0, 4.0);
    const ClipId id = fixture.place(clip);
    const auto before = live(id);
    REQUIRE(ClipOperations::midiBeatOne(before) == Approx(0.0));

    SetClipPropertyCommand setBeatOne(id, "Set 1 Here", [](ClipManager& clips, ClipId clipId) {
        clips.setMidiBeatOne(clipId, 2.5);
    });
    setBeatOne.execute();
    REQUIRE(ClipOperations::midiBeatOne(live(id)) == Approx(2.5));
    requireSameFold(live(id).midiFold(), before.midiFold());
    REQUIRE(live(id).midiNotes.size() == before.midiNotes.size());
    for (size_t i = 0; i < before.midiNotes.size(); ++i) {
        REQUIRE(live(id).midiNotes[i].startBeat == Approx(before.midiNotes[i].startBeat));
        REQUIRE(live(id).midiNotes[i].noteNumber == before.midiNotes[i].noteNumber);
    }
    REQUIRE(live(id).placement.startBeat == Approx(before.placement.startBeat));
    requireSameTimeline(timelineNoteOns(live(id)), timelineNoteOns(before));

    setBeatOne.undo();
    REQUIRE_FALSE(live(id).midi().beatOneBeats.has_value());
}

TEST_CASE("B1: beat 1 not yet set counts from where the editor shows the clip starting",
          "[clip][midi][spec]") {
    auto clip = noteEveryBeat(0.0, 8.0);
    MidiClipEdit::restore(clip, 3.0, 0.0, 0.0);
    REQUIRE(ClipOperations::midiBeatOne(clip) == Approx(3.0));
    clip.loopEnabled = true;
    MidiClipEdit::restore(clip, 3.0, 2.0, 4.0);
    REQUIRE(ClipOperations::midiBeatOne(clip) == Approx(0.0));
}

TEST_CASE("B2: copies and split pieces keep beat 1; flatten moves it with the start",
          "[clip][midi][spec]") {
    Fixture fixture;
    auto& cm = ClipManager::getInstance();
    auto clip = noteEveryBeat(4.0, 10.0);
    MidiClipEdit::restore(clip, 2.0, 0.0, 0.0);
    clip.midi().beatOneBeats = 1.5;
    const ClipId id = fixture.place(clip);

    const ClipId right = cm.splitClipAtBeat(id, 7.0, kBpm);
    REQUIRE(right != INVALID_CLIP_ID);
    REQUIRE(live(right).midi().beatOneBeats.value_or(0.0) == Approx(1.5));

    const ClipId copy = cm.duplicateClip(id);
    REQUIRE(copy != INVALID_CLIP_ID);
    REQUIRE(live(copy).midi().beatOneBeats.value_or(0.0) == Approx(1.5));

    auto flat = live(id);
    ClipOperations::flattenMidiClip(flat);
    REQUIRE(flat.midi().beatOneBeats.value_or(0.0) == Approx(-0.5));
}

TEST_CASE("B1: quantize in the editor lands on the grid counted from beat 1",
          "[clip][midi][spec]") {
    Fixture fixture;
    auto clip = noteEveryBeat(0.0, 8.0, 0);
    MidiNote note;
    note.noteNumber = 60;
    note.velocity = 100;
    note.startBeat = 1.4;
    note.lengthBeats = 0.5;
    clip.midiNotes.push_back(note);
    const ClipId id = fixture.place(clip);

    QuantizeMidiNotesCommand quantize(id, {0}, 1.0, QuantizeMode::StartOnly, 0.5);
    quantize.execute();
    REQUIRE(live(id).midiNotes[0].startBeat == Approx(1.5));
}
