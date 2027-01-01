// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "magda/daw/core/ClipCommands.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/MidiFileWriter.hpp"
#include "magda/daw/core/MidiNoteCommands.hpp"
#include "magda/daw/core/NoteTagMessage.hpp"
#include "magda/daw/core/RackChannels.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

// Multichannel racks in the model: a chain's number, and the notes that name it (#3938).

using namespace magda;

namespace {

MidiNote noteOn(int channel, int pitch = 60, double beat = 0.0) {
    MidiNote note;
    note.noteNumber = pitch;
    note.startBeat = beat;
    note.lengthBeats = 1.0;
    note.rackChannel = channel;
    return note;
}

std::vector<int> channelsOf(const std::vector<MidiNote>& notes) {
    std::vector<int> channels;
    for (const auto& note : notes)
        channels.push_back(note.rackChannel);
    return channels;
}

std::vector<int> numbersOf(const RackInfo& rack) {
    std::vector<int> numbers;
    for (const auto& chain : rack.chains)
        numbers.push_back(chain.channel);
    return numbers;
}

/// A track with one multichannel rack of two chains, "Left" and "Right", and a clip of 8 beats.
struct Fixture {
    TrackManager& tracks = TrackManager::getInstance();
    ClipManager& clips = ClipManager::getInstance();
    UndoManager& undo = UndoManager::getInstance();
    TrackId trackId = INVALID_TRACK_ID;
    ChainNodePath rackPath;
    ClipId clipId = INVALID_CLIP_ID;

    Fixture() {
        clear();
        trackId = tracks.createTrack("Keys", TrackType::Media);
        rackPath = ChainNodePath::rack(trackId, tracks.addRackToTrack(trackId, "Hands"));
        tracks.addChainToRack(rackPath, "Right");
        tracks.setChainName(rackPath.withChain(rack().chains.front().id), "Left");
        REQUIRE(tracks.setRackMultichannel(rackPath, true));
        clipId = clips.createMidiClipBeats(trackId, 0.0, 8.0);
    }
    ~Fixture() {
        clear();
    }

    void clear() {
        undo.clearHistory();
        clips.clearAllClips();
        tracks.clearAllTracks();
    }
    const TrackInfo& track() const {
        return *tracks.getTrack(trackId);
    }
    const RackInfo& rack() const {
        return *tracks.getRackByPath(rackPath);
    }
    std::vector<MidiNote>& notes() {
        return clips.getClip(clipId)->midiNotes;
    }
};

}  // namespace

TEST_CASE("Chains are numbered once and a deleted one's number is not used again",
          "[rack][channels][3938]") {
    RackInfo rack;
    rack.chains.resize(2);
    numberChannels(rack);
    CHECK(numbersOf(rack) == std::vector{0, 0});

    rack.multichannel = true;
    numberChannels(rack);
    CHECK(numbersOf(rack) == std::vector{1, 2});

    rack.chains.pop_back();
    rack.chains.emplace_back();
    numberChannels(rack);
    CHECK(numbersOf(rack) == std::vector{1, 3});

    // Two chains with one number: the first keeps it.
    rack.chains[1].channel = 1;
    numberChannels(rack);
    CHECK(numbersOf(rack) == std::vector{1, 4});

    rack.lastChannel = kMaxRackChannelNumber;
    rack.chains.emplace_back();
    numberChannels(rack);
    CHECK(numbersOf(rack) == std::vector{1, 4, 2});
}

TEST_CASE("One rack at the top of a track can be multichannel", "[rack][channels][3938]") {
    Fixture fixture;
    auto& tracks = fixture.tracks;
    CHECK(numbersOf(fixture.rack()) == std::vector{1, 2});
    CHECK(fixture.rack().liveChannel == 1);
    CHECK(rackChannelsOf(fixture.track()) == std::vector{1, 2});

    const auto second =
        ChainNodePath::rack(fixture.trackId, tracks.addRackToTrack(fixture.trackId, "Second"));
    CHECK_FALSE(tracks.setRackMultichannel(second, true));
    const auto chain = fixture.rackPath.withChain(fixture.rack().chains.front().id);
    const auto nested = chain.withRack(tracks.addRackToChainByPath(chain, "Nested"));
    CHECK_FALSE(tracks.setRackMultichannel(nested, true));

    REQUIRE(tracks.setRackMultichannel(fixture.rackPath, false));
    CHECK(multichannelRackOf(fixture.track()) == nullptr);
    CHECK_FALSE(tracks.setRackMultichannel(nested, true));
    CHECK(tracks.setRackMultichannel(second, true));
}

TEST_CASE("A multichannel rack takes 64 chains", "[rack][channels][3938]") {
    Fixture fixture;
    while (fixture.rack().chains.size() < static_cast<std::size_t>(kMaxRackChannels))
        REQUIRE(fixture.tracks.addChainToRack(fixture.rackPath, "") != INVALID_CHAIN_ID);
    CHECK_FALSE(hasRoomForChannel(fixture.rack()));
    CHECK(fixture.tracks.addChainToRack(fixture.rackPath, "") == INVALID_CHAIN_ID);
    CHECK(fixture.rack().chains.size() == static_cast<std::size_t>(kMaxRackChannels));
}

TEST_CASE("Renaming and moving a chain keep its notes", "[rack][channels][3938]") {
    Fixture fixture;
    const auto right = fixture.rack().chains.back().id;
    fixture.tracks.setChainName(fixture.rackPath.withChain(right), "Solo");
    const auto* chain = findChannel(fixture.rack(), 2);
    REQUIRE(chain != nullptr);
    CHECK(chain->id == right);
    CHECK(channelName(*chain) == "Solo");

    auto moved = fixture.rack();
    std::ranges::reverse(moved.chains);
    numberChannels(moved);
    CHECK(numbersOf(moved) == std::vector{2, 1});
}

TEST_CASE("Deleting a chain leaves its notes, and undo brings the chain back to them",
          "[rack][channels][undo][3938]") {
    Fixture fixture;
    fixture.notes() = {noteOn(1), noteOn(2)};
    const auto right = fixture.rackPath.withChain(fixture.rack().chains.back().id);

    fixture.undo.executeCommand(std::make_unique<RemoveChainByPathCommand>(right));
    REQUIRE(fixture.rack().chains.size() == 1);
    CHECK(channelsOf(fixture.notes()) == std::vector{1, 2});
    CHECK(findChannel(fixture.rack(), 2) == nullptr);
    CHECK(playedChannel(fixture.rack(), 2) == 1);

    fixture.undo.undo();
    REQUIRE(findChannel(fixture.rack(), 2) != nullptr);
    CHECK(findChannel(fixture.rack(), 2)->name == "Right");
}

TEST_CASE("The switch and the live channel undo", "[rack][channels][undo][3938]") {
    Fixture fixture;
    RackPropertyPatch patch;
    patch.multichannel = false;
    fixture.undo.executeCommand(
        std::make_unique<SetRackPropertiesByPathCommand>(fixture.rackPath, patch));
    CHECK_FALSE(fixture.rack().multichannel);
    fixture.undo.undo();
    CHECK(fixture.rack().multichannel);
    CHECK(numbersOf(fixture.rack()) == std::vector{1, 2});

    RackPropertyPatch live;
    live.liveChannel = 2;
    live.liveByMidiChannel = true;
    fixture.undo.executeCommand(
        std::make_unique<SetRackPropertiesByPathCommand>(fixture.rackPath, live));
    CHECK(fixture.rack().liveChannel == 2);
    CHECK(playedLiveChannel(fixture.rack(), 1) == 1);
    CHECK(playedLiveChannel(fixture.rack(), 2) == 2);
    CHECK(playedLiveChannel(fixture.rack(), 9) == 1);
    fixture.undo.undo();
    CHECK(fixture.rack().liveChannel == 1);
    CHECK_FALSE(fixture.rack().liveByMidiChannel);
}

TEST_CASE("Notes are moved and copied to a channel in one undo step",
          "[midi][channels][undo][3938]") {
    Fixture fixture;
    fixture.notes() = {noteOn(1, 60), noteOn(1, 64), noteOn(2, 67)};

    setMidiNotesRackChannelWithUndo(fixture.clipId, {0, 1, 9}, 2);
    CHECK(channelsOf(fixture.notes()) == std::vector{2, 2, 2});
    fixture.undo.undo();
    CHECK(channelsOf(fixture.notes()) == std::vector{1, 1, 2});

    const auto copies = copyMidiNotesToRackChannelWithUndo(fixture.clipId, {0, 1}, 2);
    REQUIRE(copies.size() == 2);
    REQUIRE(fixture.notes().size() == 5);
    for (const auto index : copies)
        CHECK(fixture.notes()[index].rackChannel == 2);
    CHECK(fixture.notes()[copies[1]].noteNumber == 64);
    CHECK(fixture.notes()[copies[0]].id != fixture.notes()[0].id);
    fixture.undo.undo();
    CHECK(channelsOf(fixture.notes()) == std::vector{1, 1, 2});
}

TEST_CASE("Glue joins notes of one channel only", "[midi][glue][channels][3938]") {
    MidiEventState state;
    state.notes = {noteOn(1, 60, 0.0), noteOn(2, 60, 2.0), noteOn(1, 60, 4.0)};
    for (std::size_t i = 0; i < state.notes.size(); ++i)
        state.notes[i].id = static_cast<EventId>(i + 1);
    const auto glued = glueMidiNoteToNext(state, 0);
    REQUIRE(glued.has_value());
    REQUIRE(glued->notes.size() == 2);
    const auto joined = std::ranges::find(glued->notes, EventId{1}, &MidiNote::id);
    REQUIRE(joined != glued->notes.end());
    CHECK(joined->lengthBeats == Catch::Approx(5.0));

    const auto split = splitMidiNoteAt(state, 1, 2.5);
    REQUIRE(split.has_value());
    CHECK(std::ranges::count(split->notes, 2, &MidiNote::rackChannel) == 2);
}

TEST_CASE("Splitting, duplicating, joining and saving a clip keep each note's channel",
          "[midi][clip][channels][3938]") {
    Fixture fixture;
    fixture.notes() = {noteOn(1, 60, 0.0), noteOn(2, 60, 5.0), noteOn(0, 62, 6.0)};
    const auto expected = std::vector{1, 2, 0};

    const auto copy = fixture.clips.duplicateClip(fixture.clipId);
    REQUIRE(copy != INVALID_CLIP_ID);
    CHECK(channelsOf(fixture.clips.getClip(copy)->midiNotes) == expected);
    fixture.clips.deleteClip(copy);

    const auto right = fixture.clips.splitClipAtBeat(fixture.clipId, 4.0, 120.0);
    REQUIRE(right != INVALID_CLIP_ID);
    CHECK(channelsOf(fixture.notes()) == expected);
    CHECK(channelsOf(fixture.clips.getClip(right)->midiNotes) == expected);

    fixture.undo.executeCommand(std::make_unique<JoinClipsCommand>(fixture.clipId, right));
    for (const auto& note : fixture.notes())
        CHECK(note.rackChannel == (note.noteNumber == 62 ? 0 : note.startBeat < 4.0 ? 1 : 2));

    ClipInfo loaded;
    REQUIRE(ProjectSerializer::deserializeClipInfo(
        ProjectSerializer::serializeClipInfo(*fixture.clips.getClip(fixture.clipId)), loaded));
    CHECK(channelsOf(loaded.midiNotes) == channelsOf(fixture.notes()));
}

TEST_CASE("A multichannel rack survives a save and load", "[project][rack][channels][3938]") {
    RackInfo rack;
    rack.id = 4;
    rack.multichannel = true;
    rack.chains.resize(3);
    for (int i = 0; i < 3; ++i)
        rack.chains[static_cast<std::size_t>(i)].id = i;
    numberChannels(rack);
    rack.chains.erase(rack.chains.begin());
    rack.chains[0].colour = 0xff336699;
    rack.chains.pop_back();
    rack.liveChannel = 2;
    rack.liveByMidiChannel = true;

    RackInfo loaded;
    REQUIRE(
        ProjectSerializer::deserializeRackInfo(ProjectSerializer::serializeRackInfo(rack), loaded));
    CHECK(loaded.multichannel);
    CHECK(loaded.liveChannel == 2);
    CHECK(loaded.liveByMidiChannel);
    CHECK(loaded.lastChannel == 3);
    REQUIRE(loaded.chains.size() == 1);
    CHECK(loaded.chains[0].channel == 2);
    CHECK(loaded.chains[0].colour == 0xff336699);
}

TEST_CASE("Pasted notes of one channel go to the live one, several keep theirs",
          "[midi][channels][paste][3938]") {
    Fixture fixture;
    fixture.tracks.setRackLiveChannel(fixture.rackPath, 2);
    CHECK(channelForNewNotes(fixture.track()) == 2);

    std::vector one{noteOn(1), noteOn(1)};
    pasteIntoLiveChannel(fixture.track(), one);
    CHECK(channelsOf(one) == std::vector{2, 2});

    std::vector several{noteOn(1), noteOn(2)};
    pasteIntoLiveChannel(fixture.track(), several);
    CHECK(channelsOf(several) == std::vector{1, 2});

    fixture.tracks.setRackMultichannel(fixture.rackPath, false);
    std::vector plain{noteOn(1)};
    pasteIntoLiveChannel(fixture.track(), plain);
    CHECK(channelsOf(plain) == std::vector{1});
    CHECK(channelForNewNotes(fixture.track()) == 0);
}

TEST_CASE("Played notes name a channel the rack has, and none without such a rack",
          "[rack][channels][3938]") {
    Fixture fixture;
    std::vector notes{noteOn(0), noteOn(2), noteOn(9)};
    auto played = notes;
    playedRackChannels(fixture.track(), played);
    CHECK(channelsOf(played) == std::vector{1, 2, 1});

    fixture.tracks.setRackMultichannel(fixture.rackPath, false);
    played = notes;
    playedRackChannels(fixture.track(), played);
    CHECK(channelsOf(played) == std::vector{0, 0, 0});
}

TEST_CASE("A MIDI file gets a track for each channel with notes",
          "[midi][export][channels][3938]") {
    Fixture fixture;
    fixture.tracks.addChainToRack(fixture.rackPath, "Silent");
    daw::MidiExportTrack track;
    track.name = "Keys";
    daw::MidiExportClip clip;
    clip.notes = {noteOn(2, 60), noteOn(0, 62), noteOn(1, 64), noteOn(9, 65)};
    clip.cc.resize(1);
    track.clips = {clip};

    const auto split = daw::exportTracksPerChannel(track, fixture.track());
    REQUIRE(split.size() == 2);
    CHECK(split[0].name == "Left");
    CHECK(split[1].name == "Right");
    REQUIRE(split[0].clips.size() == 1);
    // A note without a channel, and one whose chain is gone, play the first.
    CHECK(split[0].clips[0].notes.size() == 3);
    REQUIRE(split[1].clips[0].notes.size() == 1);
    CHECK(split[1].clips[0].notes[0].noteNumber == 60);
    for (const auto& each : split)
        CHECK(each.clips[0].cc.size() == 1);

    fixture.tracks.setRackMultichannel(fixture.rackPath, false);
    const auto whole = daw::exportTracksPerChannel(track, fixture.track());
    REQUIRE(whole.size() == 1);
    CHECK(whole[0].name == "Keys");
    CHECK(whole[0].clips[0].notes.size() == 4);
}

TEST_CASE("A note's tag reads back, and no other message reads as one", "[midi][channels][3938]") {
    const NoteTagMessage tag{NoteTagMessage::Kind::RackChannel, 16, 127, 64};
    const auto bytes = tag.bytes();
    const auto read = NoteTagMessage::parse(bytes.data(), static_cast<int>(bytes.size()));
    REQUIRE(read.has_value());
    CHECK(read->isFor(16, 127));
    CHECK(read->value == 64);
    CHECK(isAppOnlyMessage(bytes.data(), static_cast<int>(bytes.size())));

    const auto select = StateSelectMessage{3, 2}.bytes();
    CHECK_FALSE(NoteTagMessage::parse(select.data(), static_cast<int>(select.size())));
    const std::array<std::uint8_t, 3> noteOnBytes{0x90, 60, 100};
    CHECK_FALSE(isAppOnlyMessage(noteOnBytes.data(), 3));
}
