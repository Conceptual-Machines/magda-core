// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../MidiClipTestAccess.hpp"
#include "magda/daw/core/ArticulationModulator.hpp"
#include "magda/daw/core/ArticulationSet.hpp"
#include "magda/daw/core/ClipArticulations.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/MidiEventGenerators.hpp"
#include "magda/daw/core/NamedDeviceStates.hpp"
#include "magda/daw/core/StateSelectMessage.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Articulation sets, the lane that picks them and what playback sends (#3885).

using namespace magda;
using Catch::Approx;

namespace {

ArticulationSet strings() {
    return {"Violin",
            {{"Legato", ArticulationSwitch::KeySwitch, 24, 100},
             {"Staccato", ArticulationSwitch::KeySwitch, 25, 90},
             {"Tremolo", ArticulationSwitch::Controller, 32, 64},
             {"Pizzicato", ArticulationSwitch::Program, 12, 100}}};
}

ExtensionLaneEvent held(double beat, const juce::String& name) {
    return {beat, juce::var(name)};
}

MidiNote noteAt(EventId id, double beat, const juce::String& own = {}) {
    MidiNote note;
    note.id = id;
    note.startBeat = beat;
    note.lengthBeats = 1.0;
    if (own.isNotEmpty())
        note.extensionData[articulations::kLaneId] = juce::var(own);
    return note;
}

ClipInfo midiClip(ClipId id, double startBeat, double lengthBeats) {
    ClipInfo clip;
    clip.id = id;
    clip.view = ClipView::Arrangement;
    clip.setMidiContent();
    clip.setPlacementBeats(startBeat, lengthBeats);
    clip.midi().nextEventId = 100;
    return clip;
}

TrackInfo trackWithSet() {
    TrackInfo track;
    track.id = 1;
    track.articulationSet = strings();
    return track;
}

std::vector<std::pair<double, juce::String>> laneOf(ClipId id) {
    const auto* clip = ClipManager::getInstance().getClip(id);
    REQUIRE(clip != nullptr);
    std::vector<std::pair<double, juce::String>> out;
    if (const auto lane = clip->extensionLanes.find(articulations::kLaneId);
        lane != clip->extensionLanes.end())
        for (const auto& event : lane->second)
            out.emplace_back(event.beatPosition, event.value.toString());
    return out;
}

using Lane = std::vector<std::pair<double, juce::String>>;

struct Fixture {
    TrackId track;

    Fixture() {
        reset();
        track = TrackManager::getInstance().createTrack("Strings");
        TrackManager::getInstance().setTrackArticulations(track, strings(), INVALID_DEVICE_ID);
    }
    ~Fixture() {
        reset();
    }
    static void reset() {
        NamedDeviceStates::getInstance().remove("test");
        UndoManager::getInstance().clearHistory();
        ClipManager::getInstance().clearAllClips();
        TrackManager::getInstance().clearAllTracks();
    }

    ClipId place(ClipInfo clip) const {
        clip.trackId = track;
        ClipManager::getInstance().restoreClip(clip);
        return clip.id;
    }
    const TrackInfo& live() const {
        return *TrackManager::getInstance().getTrack(track);
    }
    /// Adds a device that publishes the states Clean (0) and Lead (5).
    DeviceId addStateDevice() const {
        DeviceInfo device;
        device.name = "Morph";
        device.pluginId = "test.morph";
        const auto id = TrackManager::getInstance().addDeviceToTrack(track, device);
        NamedDeviceStates::getInstance().add("test", [](const DeviceInfo& candidate) {
            return candidate.name == "Morph"
                       ? std::vector<NamedDeviceState>{{"Clean", 0}, {"Lead", 5}}
                       : std::vector<NamedDeviceState>{};
        });
        return id;
    }
};

}  // namespace

TEST_CASE("An articulation set survives a file", "[articulations][3885]") {
    const auto file = juce::File::createTempFile(ArticulationSet::kFileExtension);
    REQUIRE(strings().save(file));
    CHECK(ArticulationSet::load(file) == strings());

    file.replaceWithText("{\"name\": \"not a set\"}");
    CHECK_FALSE(ArticulationSet::load(file).has_value());
    file.replaceWithText("not json");
    CHECK_FALSE(ArticulationSet::load(file).has_value());
    file.deleteFile();
}

TEST_CASE("Reading a set drops entries it cannot use", "[articulations][3885]") {
    const auto set = ArticulationSet::fromVar(juce::JSON::parse(R"({"articulations": [
        {"name": "", "kind": "key", "number": 1},
        {"name": "Later", "kind": "something new", "number": 1},
        {"name": "Kept", "kind": "key", "number": 900}]})"));
    REQUIRE(set.has_value());
    REQUIRE(set->articulations.size() == 1);
    CHECK(set->articulations[0].name == "Kept");
    CHECK(set->articulations[0].number == 127);
}

TEST_CASE("Keys are read and shown with middle C as C3", "[articulations][3885]") {
    CHECK(parseKeyName("C3") == 60);
    CHECK(parseKeyName(" c#0 ") == 25);
    CHECK(parseKeyName("Db0") == 25);
    CHECK(parseKeyName("C-2") == 0);
    CHECK(parseKeyName("G8") == 127);
    CHECK(parseKeyName("36") == 36);
    for (const auto* bad : {"", "H2", "C", "G#8", "128", "C#x", "C--1"})
        CHECK_FALSE(parseKeyName(bad).has_value());
    for (int key = 0; key < 128; ++key)
        CHECK(parseKeyName(articulationSwitchLabel({"", ArticulationSwitch::KeySwitch, key})) ==
              key);
}

TEST_CASE("The lane sends each articulation's own switch", "[articulations][3885]") {
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(2.0, "Tremolo"),
                                                   held(4.0, "Pizzicato"), held(6.0, "Staccato")};
    const auto events = articulations::playbackEvents(clip, trackWithSet());
    REQUIRE(events.size() == 4);

    // A key switch is held until the next articulation, or the clip's end.
    CHECK(events[0].status == 0x90);
    CHECK(events[0].data1 == 24);
    CHECK(events[0].data2 == 100);
    CHECK(events[0].lengthBeats == Approx(2.0));
    CHECK(events[1].status == 0xb0);
    CHECK(events[1].data1 == 32);
    CHECK(events[1].data2 == 64);
    CHECK(events[2].status == 0xc0);
    CHECK(events[2].data1 == 12);
    CHECK(events[3].beat == Approx(6.0));
    CHECK(events[3].lengthBeats == Approx(2.0));
}

TEST_CASE("A note's own articulation wins, and the lane's returns after it",
          "[articulations][3885]") {
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato")};
    clip.midiNotes = {noteAt(1, 0.0), noteAt(2, 1.0, "Staccato"), noteAt(3, 2.0, "Staccato"),
                      noteAt(4, 3.0)};
    const auto events = articulations::playbackEvents(clip, trackWithSet());

    REQUIRE(events.size() == 3);
    CHECK(events[0].data1 == 24);
    CHECK(events[1].data1 == 25);
    CHECK(events[1].beat == Approx(1.0));
    CHECK(events[1].lengthBeats == Approx(2.0));
    CHECK(events[2].data1 == 24);
    CHECK(events[2].beat == Approx(3.0));
}

TEST_CASE("A muted note and a name the track does not know send nothing", "[articulations][3885]") {
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(4.0, "Flautando")};
    clip.midiNotes = {noteAt(1, 1.0, "Staccato"), noteAt(2, 2.0, "Col legno")};
    clip.midiNotes[0].muted = true;
    const auto events = articulations::playbackEvents(clip, trackWithSet());
    REQUIRE(events.size() == 1);
    CHECK(events[0].data1 == 24);
    CHECK(events[0].lengthBeats == Approx(8.0));

    CHECK(articulations::playbackEvents(clip, TrackInfo{}).empty());
}

TEST_CASE("What a trim hides still sets the articulation the clip starts on",
          "[articulations][3885]") {
    auto clip = midiClip(1, 0.0, 4.0);
    test::setMidiStart(clip, 4.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(2.0, "Staccato"),
                                                   held(6.0, "Legato")};
    const auto events = articulations::playbackEvents(clip, trackWithSet());
    REQUIRE(events.size() == 2);
    CHECK(events[0].data1 == 25);
    CHECK(events[0].beat == Approx(4.0));
    CHECK(events[0].lengthBeats == Approx(2.0));
    CHECK(events[1].lengthBeats == Approx(2.0));
}

TEST_CASE("Playback asks the clip's own track what a name means", "[articulations][3885]") {
    const Fixture f;
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato")};
    const auto id = f.place(clip);
    const auto events =
        MidiEventGenerators::getInstance().generate(*ClipManager::getInstance().getClip(id));
    REQUIRE(events.size() == 1);
    CHECK(events[0].data1 == 24);
}

TEST_CASE("Painting holds a name over its beats only", "[articulations][3885]") {
    const Fixture f;
    const auto id = f.place(midiClip(1, 0.0, 8.0));

    REQUIRE(articulations::paint(id, 0.0, 8.0, "Legato"));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}});

    REQUIRE(articulations::paint(id, 2.0, 4.0, "Staccato"));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {4.0, "Legato"}});

    // Over a boundary: what was held at the end goes on, and a repeat is not written twice.
    REQUIRE(articulations::paint(id, 3.0, 6.0, "Staccato"));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {6.0, "Legato"}});

    REQUIRE(articulations::paint(id, 1.0, 8.0, "Tremolo"));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {1.0, "Tremolo"}});

    UndoManager::getInstance().undo();
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {6.0, "Legato"}});
    CHECK_FALSE(articulations::paint(id, 2.0, 2.0, "Legato"));
}

TEST_CASE("Painting to a trimmed clip's end keeps what the trim hides", "[articulations][3885]") {
    const Fixture f;
    auto clip = midiClip(1, 0.0, 4.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(4.0, "Tremolo"),
                                                   held(6.0, "Legato")};
    const auto id = f.place(clip);
    REQUIRE(articulations::paint(id, 2.0, 4.0, "Staccato"));
    CHECK(laneOf(id) ==
          Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {4.0, "Tremolo"}, {6.0, "Legato"}});
}

TEST_CASE("An articulation is moved and removed", "[articulations][3885]") {
    const Fixture f;
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(2.0, "Staccato"),
                                                   held(4.0, "Legato")};
    const auto id = f.place(clip);

    REQUIRE(articulations::moveEvent(id, 2.0, 3.0));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {3.0, "Staccato"}, {4.0, "Legato"}});
    REQUIRE(articulations::moveEvent(id, 3.0, std::nullopt));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}});
    CHECK_FALSE(articulations::moveEvent(id, 5.0, std::nullopt));
}

TEST_CASE("An articulation's right end is moved", "[articulations]") {
    const Fixture f;
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(2.0, "Staccato")};
    const auto id = f.place(clip);

    REQUIRE(articulations::moveEnd(id, 2.0, 5.0));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {5.0, ""}});
    REQUIRE(articulations::moveEnd(id, 2.0, 6.0));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {6.0, ""}});

    // Painting after the end leaves the space on both sides.
    REQUIRE(articulations::paint(id, 6.5, 7.0, "Tremolo"));
    CHECK(laneOf(id) ==
          Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {6.0, ""}, {6.5, "Tremolo"}, {7.0, ""}});

    // Up to the next one closes the space; to the clip's end holds it on.
    REQUIRE(articulations::moveEnd(id, 2.0, 6.5));
    REQUIRE(articulations::moveEnd(id, 6.5, 8.0));
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {6.5, "Tremolo"}});

    CHECK_FALSE(articulations::moveEnd(id, 2.0, 2.0));
    CHECK_FALSE(articulations::moveEnd(id, 3.0, 4.0));
    UndoManager::getInstance().undo();
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {2.0, "Staccato"}, {6.5, "Tremolo"}, {7.0, ""}});
}

TEST_CASE("Removing the only articulation removes its end", "[articulations]") {
    const Fixture f;
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(1.0, "Legato"), held(4.0, "")};
    const auto id = f.place(clip);
    REQUIRE(articulations::moveEvent(id, 1.0, std::nullopt));
    CHECK(laneOf(id).empty());
}

TEST_CASE("A key switch is let go where its articulation ends", "[articulations]") {
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(3.0, ""),
                                                   held(6.0, "Legato")};
    clip.midiNotes = {noteAt(1, 0.0), noteAt(2, 4.0)};
    const auto events = articulations::playbackEvents(clip, trackWithSet());
    REQUIRE(events.size() == 2);
    CHECK(events[0].beat == Approx(0.0));
    CHECK(events[0].lengthBeats == Approx(3.0));
    // Struck again, since the key was up in between.
    CHECK(events[1].beat == Approx(6.0));
    CHECK(events[1].lengthBeats == Approx(2.0));
}

TEST_CASE("A note keeps its own key switch past the lane's end", "[articulations]") {
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(3.0, "")};
    clip.midiNotes = {noteAt(1, 0.0), noteAt(2, 1.0, "Staccato"), noteAt(3, 2.0, "Staccato")};
    clip.midiNotes[2].lengthBeats = 3.0;
    const auto events = articulations::playbackEvents(clip, trackWithSet());
    REQUIRE(events.size() == 2);
    CHECK(events[1].data1 == 25);
    CHECK(events[1].beat == Approx(1.0));
    CHECK(events[1].lengthBeats == Approx(4.0));
}

TEST_CASE("Notes get an articulation of their own in one undo step", "[articulations][3885]") {
    const Fixture f;
    auto clip = midiClip(1, 0.0, 8.0);
    clip.midiNotes = {noteAt(1, 0.0), noteAt(2, 1.0)};
    const auto id = f.place(clip);
    const auto own = [&](std::size_t index) {
        return articulations::ofNote(ClipManager::getInstance().getClip(id)->midiNotes[index]);
    };

    REQUIRE(articulations::setNotes(id, {1, 2}, "Staccato"));
    CHECK(own(0) == "Staccato");
    CHECK(own(1) == "Staccato");
    REQUIRE(articulations::setNotes(id, {2}, {}));
    CHECK(own(1).isEmpty());

    UndoManager::getInstance().undo();
    UndoManager::getInstance().undo();
    CHECK(own(0).isEmpty());
    CHECK(own(1).isEmpty());
}

TEST_CASE("Renaming an articulation renames it in the track's clips", "[articulations][3885]") {
    const Fixture f;
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Legato"), held(4.0, "Staccato")};
    clip.midiNotes = {noteAt(1, 0.0, "Staccato")};
    const auto id = f.place(clip);

    // Swapped, which a rename one after the other would get wrong.
    auto set = strings();
    std::swap(set.articulations[0].name, set.articulations[1].name);
    REQUIRE(
        articulations::setTrackSet(f.track, set, {{"Legato", "Staccato"}, {"Staccato", "Legato"}}));
    CHECK(f.live().articulationSet == set);
    CHECK(laneOf(id) == Lane{{0.0, "Staccato"}, {4.0, "Legato"}});
    CHECK(articulations::ofNote(ClipManager::getInstance().getClip(id)->midiNotes[0]) == "Legato");

    UndoManager::getInstance().undo();
    CHECK(f.live().articulationSet == strings());
    CHECK(laneOf(id) == Lane{{0.0, "Legato"}, {4.0, "Staccato"}});
}

TEST_CASE("The lane selects the states of the device it is pointed at", "[articulations][3885]") {
    const Fixture f;
    const auto device = f.addStateDevice();
    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Clean"), held(4.0, "Lead"),
                                                   held(6.0, "Legato")};

    // The set is the source until the track is told otherwise.
    REQUIRE(articulations::stateSources(f.live()).size() == 1);
    CHECK(articulations::choicesFor(f.live()).size() == 4);
    CHECK(articulations::playbackEvents(clip, f.live()).size() == 1);

    REQUIRE(articulations::setTrackSource(f.track, {.device = device}));
    REQUIRE(articulations::choicesFor(f.live()).size() == 2);
    CHECK(articulations::choicesFor(f.live())[1].name == "Lead");
    const auto events = articulations::playbackEvents(clip, f.live());
    REQUIRE(events.size() == 2);
    CHECK(events[1].status == GeneratedMidiEvent::kStateSelect);
    CHECK(events[1].stateDevice == device);
    CHECK(events[1].data1 == 5);
    CHECK(events[1].lengthBeats == 0.0);

    // Without its publisher the lane is back on the set.
    NamedDeviceStates::getInstance().remove("test");
    CHECK_FALSE(articulations::sourceOf(f.live()).has_value());
    CHECK(articulations::choicesFor(f.live()).size() == 4);
}

TEST_CASE("A project keeps a track's articulations", "[articulations][project][3885]") {
    const Fixture f;
    const auto device = f.addStateDevice();
    REQUIRE(articulations::setTrackSource(f.track, {.device = device}));

    const auto json = ProjectSerializer::serializeProject(ProjectInfo{});
    TrackManager::getInstance().clearAllTracks();
    ProjectInfo info;
    REQUIRE(ProjectSerializer::deserializeProject(json, info));
    const auto* loaded = TrackManager::getInstance().getTrack(f.track);
    REQUIRE(loaded != nullptr);
    CHECK(loaded->articulationSet == strings());
    CHECK(loaded->articulationDevice == device);
}

TEST_CASE("A duplicated track points at its own copy of the device", "[articulations][3885]") {
    const Fixture f;
    const auto device = f.addStateDevice();
    REQUIRE(articulations::setTrackSource(f.track, {.device = device}));

    const auto copyId = TrackManager::getInstance().duplicateTrack(f.track);
    const auto* copy = TrackManager::getInstance().getTrack(copyId);
    REQUIRE(copy != nullptr);
    CHECK(copy->articulationSet == strings());
    CHECK(copy->articulationDevice != device);
    CHECK(articulations::sourceOf(*copy)->device == copy->articulationDevice);
}

TEST_CASE("The lane picks the states of a rack's or the track's Articulations modulator",
          "[articulations][3922]") {
    const Fixture f;
    auto& tracks = TrackManager::getInstance();
    const auto rackId = tracks.addRackToTrack(f.track, "Strings");
    const auto add = [&](const ChainNodePath& path, const char* first) {
        tracks.addMod(path, 0, ModType::Extension, LFOWaveform::Sine,
                      articulation_modulator::kTypeId);
        tracks.setModExtensionState(path, 0,
                                    articulation_modulator::States{24, {first, "Short"}}.toVar());
    };
    add(ChainNodePath::trackLevel(f.track), "Soft");
    add(ChainNodePath::rack(f.track, rackId), "Dark");

    const auto sources = articulations::stateSources(f.live());
    REQUIRE(sources.size() == 2);
    CHECK(sources[1].name == "Strings: Articulations 1");
    const std::array expected{
        std::pair{juce::String("Soft"), StateSelectMessage::trackModulators(f.track)},
        std::pair{juce::String("Dark"), StateSelectMessage::rackModulators(rackId)}};

    for (std::size_t i = 0; i < sources.size(); ++i) {
        REQUIRE(articulations::setTrackSource(f.track, sources[i]));
        const auto choices = articulations::choicesFor(f.live());
        REQUIRE(choices.size() == 2);
        CHECK(choices.front().name == expected[i].first);

        auto clip = midiClip(static_cast<ClipId>(i) + 1, 0.0, 4.0);
        clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Short")};
        const auto events =
            articulations::playbackEvents(*ClipManager::getInstance().getClip(f.place(clip)));
        REQUIRE(events.size() == 1);
        CHECK(events.front().data1 == 1);
        CHECK(events.front().stateDevice == expected[i].second);
    }

    const auto* copy = tracks.getTrack(tracks.duplicateTrack(f.track));
    REQUIRE(copy != nullptr);
    CHECK(articulations::sourceOf(*copy)->modulators);
    CHECK(copy->articulationRack != rackId);

    TrackInfo loaded;
    REQUIRE(ProjectSerializer::deserializeTrackInfo(ProjectSerializer::serializeTrackInfo(f.live()),
                                                    loaded));
    CHECK(loaded.articulationModulators);
}

TEST_CASE("The lane picks the variations of the rack it is pointed at", "[articulations][3921]") {
    const Fixture f;
    auto& tracks = TrackManager::getInstance();
    const auto rackId = tracks.addRackToTrack(f.track, "Strings");
    const auto rackPath = ChainNodePath::rack(f.track, rackId);
    tracks.addChainToRack(rackPath, "");
    while (tracks.getRackByPath(rackPath)->chains.size() < 4)
        tracks.addChainToRack(rackPath, "");
    const auto chain = [&](std::size_t index) {
        return rackPath.withChain(tracks.getRackByPath(rackPath)->chains[index].id);
    };
    const std::array<std::pair<const char*, int>, 4> chains{
        {{"Spiccato", 3}, {"Legato", 1}, {"Room", 0}, {"Legato", 2}}};
    const auto nameChain = [&](std::size_t index, const juce::String& name) {
        ChainPropertyPatch patch;
        patch.name = name;
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetChainPropertiesByPathCommand>(chain(index), patch));
    };
    CHECK(articulations::stateSources(f.live()).empty());
    for (std::size_t i = 0; i < chains.size(); ++i) {
        nameChain(i, chains[i].first);
        tracks.setChainVariation(chain(i), chains[i].second);
    }

    const auto names = [&] {
        std::vector<juce::String> all;
        for (const auto& choice : articulations::choicesFor(f.live()))
            all.push_back(choice.name);
        return all;
    };
    using Names = std::vector<juce::String>;
    const auto sources = articulations::stateSources(f.live());
    REQUIRE(sources.size() == 1);
    CHECK(sources.front().rack == rackId);
    REQUIRE(articulations::setTrackSource(f.track, sources.front()));
    CHECK(names() == Names{"Legato", "Legato 2", "Spiccato"});

    auto clip = midiClip(1, 0.0, 8.0);
    clip.extensionLanes[articulations::kLaneId] = {held(0.0, "Spiccato"), held(4.0, "Legato 2")};
    const auto id = f.place(clip);
    const auto played = [&] {
        std::vector<int> states;
        for (const auto& event :
             articulations::playbackEvents(*ClipManager::getInstance().getClip(id))) {
            CHECK(event.stateDevice == StateSelectMessage::rackTarget(rackId));
            states.push_back(event.data1);
        }
        return states;
    };
    CHECK(played() == std::vector{2, 1});

    SECTION("a renamed chain renames it in the clips, in one step") {
        nameChain(0, "Staccato");
        CHECK(laneOf(id) == Lane{{0.0, "Staccato"}, {4.0, "Legato 2"}});
        CHECK(played() == std::vector{2, 1});
        UndoManager::getInstance().undo();
        CHECK(names() == Names{"Legato", "Legato 2", "Spiccato"});
        CHECK(laneOf(id) == Lane{{0.0, "Spiccato"}, {4.0, "Legato 2"}});
        UndoManager::getInstance().redo();
        CHECK(laneOf(id) == Lane{{0.0, "Staccato"}, {4.0, "Legato 2"}});
    }
    SECTION("a copy of the track points at its own rack") {
        const auto* copy = tracks.getTrack(tracks.duplicateTrack(f.track));
        REQUIRE(copy != nullptr);
        CHECK(copy->articulationRack != rackId);
        CHECK(articulations::sourceOf(*copy)->rack == copy->articulationRack);
    }
    SECTION("a project keeps it") {
        const auto json = ProjectSerializer::serializeProject(ProjectInfo{});
        tracks.clearAllTracks();
        ProjectInfo info;
        REQUIRE(ProjectSerializer::deserializeProject(json, info));
        CHECK(articulations::sourceOf(f.live())->rack == rackId);
    }
    SECTION("without variations the lane is back on the set") {
        for (std::size_t i = 0; i < chains.size(); ++i)
            tracks.setChainVariation(chain(i), 0);
        CHECK_FALSE(articulations::sourceOf(f.live()).has_value());
        CHECK(articulations::choicesFor(f.live()).size() == 4);
    }
}

TEST_CASE("Playback hears of a change to a rack's variations", "[articulations][3921]") {
    const juce::ScopedJuceInitialiser_GUI gui;  // change messages need the message manager
    const Fixture f;
    articulations::followRacks();
    struct Counter : juce::ChangeListener {
        int changes = 0;
        void changeListenerCallback(juce::ChangeBroadcaster*) override {
            ++changes;
        }
    } counter;
    auto& states = NamedDeviceStates::getInstance();
    states.addChangeListener(&counter);
    const auto changes = [&] {
        states.dispatchPendingMessages();
        return std::exchange(counter.changes, 0);
    };
    auto& tracks = TrackManager::getInstance();
    const auto rackPath = ChainNodePath::rack(f.track, tracks.addRackToTrack(f.track, "Strings"));
    if (tracks.getRackByPath(rackPath)->chains.empty())
        tracks.addChainToRack(rackPath, "Chain 1");
    const auto chain = rackPath.withChain(tracks.getRackByPath(rackPath)->chains.front().id);
    changes();

    tracks.setChainVolume(chain, -3.0f);
    CHECK(changes() == 0);
    tracks.setChainVariation(chain, 2);
    CHECK(changes() == 1);
    tracks.setChainName(chain, "Pizzicato");
    CHECK(changes() == 1);
    tracks.setChainVolume(chain, 0.0f);
    CHECK(changes() == 0);
    states.removeChangeListener(&counter);
}

TEST_CASE("A state select message carries any device id", "[articulations][3885]") {
    for (const DeviceId device : {0, 127, 128, 70000, StateSelectMessage::kMaxDevice}) {
        const auto bytes = StateSelectMessage{device, 99}.bytes();
        const auto parsed = StateSelectMessage::parse(bytes.data(), static_cast<int>(bytes.size()));
        REQUIRE(parsed.has_value());
        CHECK(parsed->device == device);
        CHECK(parsed->state == 99);
        for (std::size_t i = 1; i + 1 < bytes.size(); ++i)
            CHECK(bytes[i] < 0x80);
    }
    const std::uint8_t other[] = {0xf0, 0x7e, 0, 0, 0, 1, 2, 0xf7};
    CHECK_FALSE(StateSelectMessage::parse(other, 8).has_value());
}
