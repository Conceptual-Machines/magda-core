// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/ClipOperations.hpp"
#include "magda/daw/core/ExtensionLaneEdits.hpp"
#include "magda/daw/core/MidiClipEdit.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"
#include "magda/daw/ui/state/DrawerLaneExtensions.hpp"

// Extension drawer lanes and the data they keep in the clip (#3639).

using namespace magda;
using Catch::Approx;

namespace {

const juce::String kLane = "test.states";

ExtensionLaneEvent state(double beat, const juce::String& name) {
    return {beat, juce::var(name)};
}

ClipInfo midiClip(ClipId id, double startBeat, double lengthBeats) {
    ClipInfo clip;
    clip.id = id;
    clip.view = ClipView::Arrangement;
    clip.setMidiContent();
    clip.setPlacementBeats(startBeat, lengthBeats);
    MidiNote note;
    note.id = 1;
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;
    clip.midiNotes.push_back(note);
    clip.midi().nextEventId = 2;
    return clip;
}

struct Fixture {
    TrackId track;

    Fixture() {
        ClipManager::getInstance().clearAllClips();
        TrackManager::getInstance().clearAllTracks();
        UndoManager::getInstance().clearHistory();
        track = TrackManager::getInstance().createTrack("MIDI");
    }

    ~Fixture() {
        UndoManager::getInstance().clearHistory();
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

std::vector<juce::String> names(const std::vector<ExtensionLaneEvent>& events) {
    std::vector<juce::String> out;
    for (const auto& event : events)
        out.push_back(event.value.toString());
    return out;
}

}  // namespace

TEST_CASE("Lane and note data survive save and load, unknown lanes included",
          "[extensions][drawer-lanes]") {
    auto clip = midiClip(40, 0.0, 8.0);
    clip.extensionLanes[kLane] = {state(0.0, "Verse"), state(4.0, "Build")};
    clip.extensionLanes["nobody.installed"] = {state(2.0, "kept")};
    auto object = std::make_unique<juce::DynamicObject>();
    object->setProperty("role", "lead");
    clip.midiNotes[0].extensionData[kLane] = juce::var(object.release());

    ClipInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeClipInfo(ProjectSerializer::serializeClipInfo(clip), loaded));
    REQUIRE(loaded.extensionLanes.size() == 2);
    CHECK(names(loaded.extensionLanes[kLane]) == std::vector<juce::String>{"Verse", "Build"});
    CHECK(loaded.extensionLanes[kLane][1].beatPosition == Approx(4.0));
    CHECK(names(loaded.extensionLanes["nobody.installed"]) == std::vector<juce::String>{"kept"});
    REQUIRE(loaded.midiNotes.size() == 1);
    CHECK(loaded.midiNotes[0].extensionData[kLane]["role"].toString() == "lead");

    MidiEventState restored;
    REQUIRE(ProjectSerializer::deserializeMidiEventState(
        ProjectSerializer::serializeMidiEventState(clip.midiEventState()), restored));
    CHECK(names(restored.extensionLanes[kLane]) == std::vector<juce::String>{"Verse", "Build"});
}

TEST_CASE("A clip without extension data saves no extension keys", "[extensions][drawer-lanes]") {
    const auto json = ProjectSerializer::serializeClipInfo(midiClip(41, 0.0, 4.0));
    CHECK_FALSE(json.hasProperty("extensionLanes"));
    CHECK_FALSE(json["midiNotes"][0].hasProperty("extensionData"));
}

TEST_CASE("Lane edits are one undo step each, and values are copied",
          "[extensions][drawer-lanes]") {
    Fixture f;
    const auto id = f.place(midiClip(42, 0.0, 8.0));

    juce::var value(new juce::DynamicObject());
    value.getDynamicObject()->setProperty("name", "Drop");
    REQUIRE(
        extension_lanes::setEvents(id, kLane, {{3.0, value}, state(1.0, "Verse")}, "Set states"));
    // Sorted by beat, and the caller's object is not the stored one.
    REQUIRE(live(id).extensionLanes.at(kLane).size() == 2);
    CHECK(live(id).extensionLanes.at(kLane)[0].value.toString() == "Verse");
    value.getDynamicObject()->setProperty("name", "Changed");
    CHECK(live(id).extensionLanes.at(kLane)[1].value["name"].toString() == "Drop");

    REQUIRE(extension_lanes::setNoteData(id, 1, kLane, juce::var("accent"), "Tag note"));
    CHECK(live(id).midiNotes[0].extensionData.at(kLane).toString() == "accent");
    CHECK_FALSE(extension_lanes::setNoteData(id, 99, kLane, juce::var("x"), "Tag note"));

    UndoManager::getInstance().undo();
    CHECK(live(id).midiNotes[0].extensionData.empty());
    CHECK(live(id).extensionLanes.contains(kLane));
    UndoManager::getInstance().undo();
    CHECK(live(id).extensionLanes.empty());
    UndoManager::getInstance().redo();
    CHECK(live(id).extensionLanes.at(kLane).size() == 2);
}

TEST_CASE("A split keeps each piece's lane data in its own content", "[extensions][drawer-lanes]") {
    Fixture f;
    auto clip = midiClip(43, 0.0, 8.0);
    clip.extensionLanes[kLane] = {state(0.0, "Verse"), state(6.0, "Drop")};
    const auto id = f.place(clip);

    const auto right = ClipManager::getInstance().splitClipAtBeat(id, 4.0, 120.0);
    REQUIRE(right != INVALID_CLIP_ID);

    // The right piece starts at content beat 4, where "Verse" still holds.
    auto flat = live(right);
    ClipOperations::flattenMidiClip(flat);
    REQUIRE(flat.extensionLanes.at(kLane).size() == 2);
    CHECK(flat.extensionLanes.at(kLane)[0].value.toString() == "Verse");
    CHECK(flat.extensionLanes.at(kLane)[0].beatPosition == Approx(0.0));
    CHECK(flat.extensionLanes.at(kLane)[1].beatPosition == Approx(2.0));
}

TEST_CASE("A join keeps both clips' lane data where it played", "[extensions][drawer-lanes]") {
    Fixture f;
    auto left = midiClip(44, 0.0, 4.0);
    left.extensionLanes[kLane] = {state(0.0, "Verse")};
    auto right = midiClip(45, 4.0, 4.0);
    right.extensionLanes[kLane] = {state(1.0, "Drop")};
    right.extensionLanes["other.lane"] = {state(0.0, "x")};
    const auto leftId = f.place(left);
    const auto rightId = f.place(right);

    JoinClipsCommand join(leftId, rightId);
    join.execute();

    const auto& joined = live(leftId);
    REQUIRE(joined.extensionLanes.at(kLane).size() == 2);
    CHECK(joined.extensionLanes.at(kLane)[1].value.toString() == "Drop");
    CHECK(joined.extensionLanes.at(kLane)[1].beatPosition == Approx(5.0));
    CHECK(joined.extensionLanes.at("other.lane")[0].beatPosition == Approx(4.0));
}

TEST_CASE("Note data moves and copies with its note", "[extensions][drawer-lanes]") {
    auto clip = midiClip(46, 0.0, 4.0);
    clip.midiNotes[0].extensionData[kLane] = juce::var("accent");
    auto copy = clip;
    CHECK(copy.midiNotes[0].extensionData.at(kLane).toString() == "accent");

    MidiClipEdit::restore(clip, 0.0, 0.0, 0.0);
    ClipOperations::flattenMidiClip(clip);
    CHECK(clip.midiNotes[0].extensionData.at(kLane).toString() == "accent");
}

TEST_CASE("Registering a drawer lane adds, replaces in place and removes",
          "[extensions][drawer-lanes]") {
    auto& lanes = DrawerLaneExtensions::getInstance();
    lanes.addLane("a", {"States", {}, {}});
    lanes.addLane("b", {"Lyrics", {}, {}});
    lanes.addLane("a", {"Sections", {}, {}});
    REQUIRE(lanes.lanes().size() == 2);
    CHECK(lanes.lanes()[0].id == "a");
    CHECK(lanes.find("a")->name == "Sections");
    lanes.removeLane("a");
    lanes.removeLane("b");
    CHECK(lanes.lanes().empty());
}

TEST_CASE("A lane view maps content beats to the drawer's pixels", "[extensions][drawer-lanes]") {
    DrawerLaneView view;
    view.pixelsPerBeat = 20.0;
    view.leftPadding = 2;
    view.scrollOffsetX = 40;
    view.displayOffsetBeats = -1.0;
    CHECK(view.xForBeat(3.0) == Approx(2.0 * 20.0 + 2.0 - 40.0));
    CHECK(view.beatAtX(view.xForBeat(5.5)) == Approx(5.5));
    CHECK(view.visibleBeats(200).second == Approx(view.beatAtX(200.0)));
}
