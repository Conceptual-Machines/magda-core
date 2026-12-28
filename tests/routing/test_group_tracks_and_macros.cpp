// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "../../magda/daw/core/AutomationInfo.hpp"
#include "../../magda/daw/core/Config.hpp"
#include "../../magda/daw/core/MacroInfo.hpp"
#include "../../magda/daw/core/MixerStripOrder.hpp"
#include "../../magda/daw/core/ModInfo.hpp"
#include "../../magda/daw/core/RackInfo.hpp"
#include "../../magda/daw/core/TrackCommands.hpp"
#include "../../magda/daw/core/TrackManager.hpp"
#include "../../magda/daw/core/TrackShade.hpp"
#include "../../magda/daw/core/UndoManager.hpp"
#include "../../magda/daw/project/serialization/ProjectSerializer.hpp"

using namespace magda;

namespace {

ControlTarget testPluginParam(DeviceId deviceId, int paramIndex, TrackId trackId = 1) {
    return ControlTarget::pluginParam(ChainNodePath::topLevelDevice(trackId, deviceId), paramIndex);
}

}  // namespace

// ============================================================================
// Test Fixture
// ============================================================================

class GroupMacroTestFixture {
  public:
    GroupMacroTestFixture() {
        TrackManager::getInstance().clearAllTracks();
        UndoManager::getInstance().clearHistory();
    }

    ~GroupMacroTestFixture() {
        UndoManager::getInstance().clearHistory();
        TrackManager::getInstance().clearAllTracks();
    }

    TrackManager& tm() {
        return TrackManager::getInstance();
    }
};

// ============================================================================
// Listener Spy for macroValueChanged notifications
// ============================================================================

class MacroListenerSpy : public TrackManagerListener {
  public:
    void tracksChanged() override {}

    void macroValueChanged(TrackId trackId, ChainScope scope, int ownerId, int macroIndex,
                           float value) override {
        callCount++;
        lastTrackId = trackId;
        lastScope = scope;
        lastId = ownerId;
        lastMacroIndex = macroIndex;
        lastValue = value;
    }

    void deviceModifiersChanged(TrackId trackId) override {
        modifiersChangedCount++;
        lastModifiersTrackId = trackId;
    }

    void trackDevicesChanged(TrackId trackId) override {
        devicesChangedCount++;
        lastDevicesTrackId = trackId;
    }

    int callCount = 0;
    TrackId lastTrackId = INVALID_TRACK_ID;
    ChainScope lastScope = ChainScope::Track;
    int lastId = -1;
    int lastMacroIndex = -1;
    float lastValue = -1.0f;

    int modifiersChangedCount = 0;
    TrackId lastModifiersTrackId = INVALID_TRACK_ID;

    int devicesChangedCount = 0;
    TrackId lastDevicesTrackId = INVALID_TRACK_ID;
};

TEST_CASE("Aux returns get role-specific default names", "[aux][track][naming]") {
    GroupMacroTestFixture fixture;

    const auto firstId = fixture.tm().createTrack({}, TrackType::Aux);
    const auto mediaId = fixture.tm().createTrack();
    const auto namedId = fixture.tm().createTrack("Plate", TrackType::Aux);
    const auto secondId = fixture.tm().createTrack({}, TrackType::Aux);

    REQUIRE(fixture.tm().getTrack(firstId) != nullptr);
    REQUIRE(fixture.tm().getTrack(mediaId) != nullptr);
    REQUIRE(fixture.tm().getTrack(namedId) != nullptr);
    REQUIRE(fixture.tm().getTrack(secondId) != nullptr);

    CHECK(fixture.tm().getTrack(firstId)->name == "Aux 1");
    CHECK(fixture.tm().getTrack(firstId)->auxBusIndex == 0);
    CHECK(fixture.tm().getTrack(mediaId)->name == "2 Track");
    CHECK(fixture.tm().getTrack(namedId)->name == "Plate");
    CHECK(fixture.tm().getTrack(namedId)->auxBusIndex == 1);
    CHECK(fixture.tm().getTrack(secondId)->name == "Aux 3");
    CHECK(fixture.tm().getTrack(secondId)->auxBusIndex == 2);
}

// ============================================================================
// Group Track: Instrument Restriction
// ============================================================================

TEST_CASE("The chord track leads what is on screen and the track list keeps its order",
          "[track][placement]") {
    GroupMacroTestFixture fixture;
    auto& tm = TrackManager::getInstance();
    const auto first = tm.createTrack("First", TrackType::Media);
    const auto chord = tm.createTrack("", TrackType::Chord);
    const auto second = tm.createTrack("Second", TrackType::Media);

    const std::vector<TrackId> onScreen{chord, first, second};
    CHECK(tm.getVisibleTracks(ViewMode::Arrange) == onScreen);
    CHECK(tm.getVisibleTopLevelTracks(ViewMode::Arrange) == onScreen);

    // Agents and scripts address tracks by their index in this one.
    REQUIRE(tm.getTracks().size() == 3);
    CHECK(tm.getTracks()[0].id == first);
    CHECK(tm.getTracks()[1].id == chord);
    CHECK(tm.getTracks()[2].id == second);
}

TEST_CASE("The chord track and separators stay out of groups", "[track][placement]") {
    GroupMacroTestFixture fixture;
    auto& tm = TrackManager::getInstance();
    const auto group = tm.createGroupTrack("Group");
    const auto chord = tm.createTrack("", TrackType::Chord);
    const auto separator = tm.createTrack("", TrackType::Separator);
    const auto media = tm.createTrack("Media", TrackType::Media);

    tm.addTrackToGroup(chord, group);
    tm.addTrackToGroup(separator, group);
    CHECK_FALSE(tm.getTrack(chord)->hasParent());
    CHECK_FALSE(tm.getTrack(separator)->hasParent());

    // Grouping a selection takes what it can and leaves the rest where it is.
    const auto media2 = tm.createTrack("Media 2", TrackType::Media);
    const auto made = tm.groupTracks({chord, separator, media, media2}, "Made");
    REQUIRE(made != INVALID_TRACK_ID);
    CHECK(tm.getTrack(made)->childIds == std::vector<TrackId>{media, media2});
    CHECK_FALSE(tm.getTrack(chord)->hasParent());
    CHECK_FALSE(tm.getTrack(separator)->hasParent());
}

TEST_CASE("Adding a chord track adds a separator right after it, one undo step",
          "[track][separator][placement]") {
    GroupMacroTestFixture fixture;
    auto& tm = TrackManager::getInstance();
    auto& config = Config::getInstance();
    const bool oldPreference = config.getSeparatorAfterChordTrack();

    const auto first = tm.createTrack("First", TrackType::Media);
    const auto second = tm.createTrack("Second", TrackType::Media);

    config.setSeparatorAfterChordTrack(true);
    addChordTrackFromMenu();

    const auto rows = tm.getVisibleTracks(ViewMode::Arrange);
    REQUIRE(rows.size() == 4);
    CHECK(rows[0] == tm.getChordTrackId());
    CHECK(tm.getTrack(rows[1])->isSeparator());
    CHECK(rows[2] == first);
    CHECK(rows[3] == second);

    UndoManager::getInstance().undo();
    CHECK(tm.getTracks().size() == 2);
    CHECK_FALSE(tm.hasChordTrack());

    // Off: the chord track alone.
    config.setSeparatorAfterChordTrack(false);
    addChordTrackFromMenu();
    CHECK(tm.getTracks().size() == 3);
    CHECK(tm.getVisibleTracks(ViewMode::Arrange)[1] == first);

    config.setSeparatorAfterChordTrack(oldPreference);
}

TEST_CASE("A folded chord track keeps its place in the order", "[track][placement]") {
    GroupMacroTestFixture fixture;
    auto& tm = TrackManager::getInstance();
    const auto media = tm.createTrack("Media", TrackType::Media);
    const auto chord = tm.createTrack("", TrackType::Chord);

    tm.setTrackCollapsed(chord, true);
    CHECK(tm.getTrack(chord)->isCollapsedIn(ViewMode::Live));
    CHECK(tm.getTrack(chord)->isCollapsedIn(ViewMode::Mix));

    // Folding changes how it is drawn, not what a control surface reaches.
    CHECK(mixerStripOrder(tm.getTracks(), ViewMode::Mix) == std::vector<TrackId>{chord, media});
    CHECK(mixerStripAtPosition(tm.getTracks(), ViewMode::Mix, 1) == chord);
}

TEST_CASE("Tracks move into, within and out of a group as one undo step", "[track][placement]") {
    GroupMacroTestFixture fixture;
    auto& tm = TrackManager::getInstance();
    const auto group = tm.createGroupTrack("Group");
    const auto a = tm.createTrack("A", TrackType::Media);
    const auto b = tm.createTrack("B", TrackType::Media);
    const auto c = tm.createTrack("C", TrackType::Media);

    // Into it: the end, then in front of a child.
    moveTracksToPlace({a}, group, INVALID_TRACK_ID);
    CHECK(tm.getTrack(group)->childIds == std::vector<TrackId>{a});
    moveTracksToPlace({b}, group, a);
    CHECK(tm.getTrack(group)->childIds == std::vector<TrackId>{b, a});

    // Joining and moving in one gesture is one undo.
    UndoManager::getInstance().undo();
    CHECK(tm.getTrack(group)->childIds == std::vector<TrackId>{a});
    CHECK_FALSE(tm.getTrack(b)->hasParent());

    // Within it.
    moveTracksToPlace({b}, group, a);
    moveTracksToPlace({b}, group, INVALID_TRACK_ID);
    CHECK(tm.getTrack(group)->childIds == std::vector<TrackId>{a, b});

    // Out of it, to a place in the top level, routed back to the master.
    moveTracksToPlace({a}, INVALID_TRACK_ID, c);
    CHECK_FALSE(tm.getTrack(a)->hasParent());
    CHECK(tm.getTrack(a)->audioOutputDevice == "master");
    CHECK(tm.getTrackIndex(a) == tm.getTrackIndex(c) - 1);

    // Several keep their order, whichever way they travel in the list.
    moveTracksToPlace({a, c}, INVALID_TRACK_ID, group);
    CHECK(tm.getTrackIndex(a) == 0);
    CHECK(tm.getTrackIndex(c) == 1);
    CHECK(tm.getTrackIndex(group) == 2);
    moveTracksToPlace({a, c}, INVALID_TRACK_ID, INVALID_TRACK_ID);
    CHECK(tm.getTrackIndex(c) == tm.getNumTracks() - 1);
    CHECK(tm.getTrackIndex(a) == tm.getNumTracks() - 2);
}

TEST_CASE("A group goes darker than its tracks, and neighbours of one colour alternate",
          "[track][placement]") {
    GroupMacroTestFixture fixture;
    auto& tm = TrackManager::getInstance();
    const juce::Colour red(0xFFAA3333);
    const juce::Colour blue(0xFF3355AA);
    const auto make = [&tm](juce::Colour colour) {
        const auto id = tm.createTrack("Track", TrackType::Media);
        tm.setTrackColour(id, colour);
        return id;
    };

    // A run alternates, and a different colour starts over.
    const auto a = make(red);
    const auto b = make(red);
    const auto c = make(red);
    const auto d = make(blue);
    const auto e = make(red);
    CHECK(trackShades({a, b, c, d, e}) == TrackShades{{b, kNeighbourShade}});

    // A gap or a separator ends a run, so neither side needs to differ.
    CHECK(trackShades({a, INVALID_TRACK_ID, b}).empty());
    const auto separator = tm.createTrack("", TrackType::Separator);
    CHECK(trackShades({a, separator, b}).empty());

    // The group darkens, not its first track, which then starts the tracks' own run.
    const auto group = tm.createGroupTrack("Group");
    tm.setTrackColour(group, red);
    const auto first = make(red);
    const auto second = make(red);
    const auto third = make(red);
    tm.addTrackToGroup(first, group);
    tm.addTrackToGroup(second, group);
    tm.addTrackToGroup(third, group);
    CHECK(trackShades({group, first, second, third}) ==
          TrackShades{{group, kGroupShade}, {second, kNeighbourShade}});

    // Only for a child it is shown with: collapsed, it is an ordinary neighbour.
    CHECK(trackShades({group}).empty());

    // No child shares its colour, so the group has nothing to stand apart from.
    const auto blueGroup = tm.createGroupTrack("Blue group");
    tm.setTrackColour(blueGroup, blue);
    const auto inside = make(red);
    tm.addTrackToGroup(inside, blueGroup);
    CHECK(trackShades({blueGroup, inside}).empty());
}

TEST_CASE("A separator starts unnamed and takes no devices", "[track][separator]") {
    GroupMacroTestFixture fixture;
    auto& tm = TrackManager::getInstance();
    const auto separator = tm.createTrack("", TrackType::Separator);
    CHECK(tm.getTrack(separator)->name.isEmpty());

    tm.setTrackName(separator, "Drums");
    CHECK(tm.getTrack(separator)->name == "Drums");

    DeviceInfo effect;
    effect.name = "EQ";
    effect.pluginId = "eq";
    CHECK(tm.addDeviceToTrack(separator, effect) == INVALID_DEVICE_ID);
    CHECK(tm.addRackToTrack(separator) == INVALID_RACK_ID);
    CHECK(tm.addDeviceToPostFx(separator, effect) == INVALID_DEVICE_ID);
    CHECK(tm.addDeviceToMixerAnalysis(separator, effect) == INVALID_DEVICE_ID);
}

TEST_CASE("Group track rejects instrument plugins", "[group_track][instrument]") {
    GroupMacroTestFixture fixture;

    auto groupId = fixture.tm().createGroupTrack("My Group");
    REQUIRE(groupId != INVALID_TRACK_ID);

    auto* group = fixture.tm().getTrack(groupId);
    REQUIRE(group != nullptr);
    REQUIRE(group->type == TrackType::Group);

    DeviceInfo instrument;
    instrument.name = "Synth";
    instrument.format = PluginFormat::Internal;
    instrument.pluginId = "4osc";
    instrument.isInstrument = true;

    DeviceInfo effect;
    effect.name = "Delay";
    effect.format = PluginFormat::Internal;
    effect.pluginId = "delay";
    effect.isInstrument = false;

    SECTION("addDeviceToTrack rejects instrument") {
        auto id = fixture.tm().addDeviceToTrack(groupId, instrument);
        REQUIRE(id == INVALID_DEVICE_ID);

        group = fixture.tm().getTrack(groupId);
        REQUIRE(group->chain.fxChainElements.empty());
    }

    SECTION("addDeviceToTrack with index rejects instrument") {
        // Add an effect first so we have a valid insert index
        auto effectId = fixture.tm().addDeviceToTrack(groupId, effect);
        REQUIRE(effectId != INVALID_DEVICE_ID);

        auto id = fixture.tm().addDeviceToTrack(groupId, instrument, 0);
        REQUIRE(id == INVALID_DEVICE_ID);

        group = fixture.tm().getTrack(groupId);
        REQUIRE(group->chain.fxChainElements.size() == 1);  // Only the effect
    }

    SECTION("addDeviceToTrack allows effects on group track") {
        auto id = fixture.tm().addDeviceToTrack(groupId, effect);
        REQUIRE(id != INVALID_DEVICE_ID);

        group = fixture.tm().getTrack(groupId);
        REQUIRE(group->chain.fxChainElements.size() == 1);
    }
}

TEST_CASE("Group track takes no external input", "[group_track][input]") {
    GroupMacroTestFixture fixture;

    auto groupId = fixture.tm().createGroupTrack("Bus");
    REQUIRE(groupId != INVALID_TRACK_ID);
    auto* group = fixture.tm().getTrack(groupId);
    REQUIRE(group != nullptr);
    REQUIRE(group->type == TrackType::Group);

    SECTION("is not seeded with a MIDI input") {
        REQUIRE(group->midiInputDevice.isEmpty());
    }

    SECTION("cannot be record-armed") {
        REQUIRE_FALSE(group->recordArmed);
        fixture.tm().setTrackRecordArmed(groupId, true);
        REQUIRE_FALSE(fixture.tm().getTrack(groupId)->recordArmed);
    }

    SECTION("rejects MIDI input assignment") {
        fixture.tm().setTrackMidiInput(groupId, "all");
        REQUIRE(fixture.tm().getTrack(groupId)->midiInputDevice.isEmpty());
    }

    SECTION("rejects audio input assignment") {
        fixture.tm().setTrackAudioInput(groupId, "some-device");
        REQUIRE(fixture.tm().getTrack(groupId)->audioInputDevice.isEmpty());
    }

    SECTION("rejects input monitoring") {
        fixture.tm().setTrackInputMonitor(groupId, InputMonitorMode::In);
        REQUIRE(fixture.tm().getTrack(groupId)->inputMonitor == InputMonitorMode::Off);
    }
}

TEST_CASE("Restoring a group track sanitizes stale input state", "[group_track][input]") {
    GroupMacroTestFixture fixture;

    // Simulate a project saved before the no-input invariant: a group carrying
    // MIDI/audio input, monitoring, and record-arm.
    TrackInfo info;
    info.id = 100;
    info.name = "Old Bus";
    info.type = TrackType::Group;
    info.midiInputDevice = "all";
    info.audioInputDevice = "some-device";
    info.inputMonitor = InputMonitorMode::In;
    info.recordArmed = true;

    fixture.tm().restoreTrack(info);

    auto* g = fixture.tm().getTrack(100);
    REQUIRE(g != nullptr);
    REQUIRE(g->type == TrackType::Group);
    REQUIRE(g->midiInputDevice.isEmpty());
    REQUIRE(g->audioInputDevice.isEmpty());
    REQUIRE(g->inputMonitor == InputMonitorMode::Off);
    REQUIRE_FALSE(g->recordArmed);
}

TEST_CASE("Group track rejects instruments inside rack chains", "[group_track][instrument][rack]") {
    GroupMacroTestFixture fixture;

    auto groupId = fixture.tm().createGroupTrack("My Group");
    auto rackId = fixture.tm().addRackToTrack(groupId, "FX Rack");

    auto* rack = fixture.tm().getRack(groupId, rackId);
    REQUIRE(rack != nullptr);
    auto chainId = rack->chains[0].id;

    DeviceInfo instrument;
    instrument.name = "Synth";
    instrument.format = PluginFormat::Internal;
    instrument.pluginId = "4osc";
    instrument.isInstrument = true;

    DeviceInfo effect;
    effect.name = "Delay";
    effect.format = PluginFormat::Internal;
    effect.pluginId = "delay";
    effect.isInstrument = false;

    SECTION("addDeviceToChain rejects instrument") {
        auto id = fixture.tm().addDeviceToChain(groupId, rackId, chainId, instrument);
        REQUIRE(id == INVALID_DEVICE_ID);
    }

    SECTION("addDeviceToChainByPath rejects instrument") {
        auto chainPath = ChainNodePath::chain(groupId, rackId, chainId);
        auto id = fixture.tm().addDeviceToChainByPath(chainPath, instrument);
        REQUIRE(id == INVALID_DEVICE_ID);
    }

    SECTION("addDeviceToChainByPath with index rejects instrument") {
        auto chainPath = ChainNodePath::chain(groupId, rackId, chainId);
        auto id = fixture.tm().addDeviceToChainByPath(chainPath, instrument, 0);
        REQUIRE(id == INVALID_DEVICE_ID);
    }

    SECTION("addDeviceToChainByPath allows effects") {
        auto chainPath = ChainNodePath::chain(groupId, rackId, chainId);
        auto id = fixture.tm().addDeviceToChainByPath(chainPath, effect);
        REQUIRE(id != INVALID_DEVICE_ID);
    }
}

TEST_CASE("Group selected tracks creates group before selected tracks",
          "[group_track][selection]") {
    GroupMacroTestFixture fixture;

    auto firstId = fixture.tm().createTrack("Drums", TrackType::Media);
    auto secondId = fixture.tm().createTrack("Bass", TrackType::Media);
    auto thirdId = fixture.tm().createTrack("Lead", TrackType::Media);

    auto groupId = fixture.tm().groupTracks({thirdId, firstId, secondId}, "Selected Group");

    REQUIRE(groupId != INVALID_TRACK_ID);

    const auto* group = fixture.tm().getTrack(groupId);
    REQUIRE(group != nullptr);
    REQUIRE(group->isGroup());
    REQUIRE(group->name == "Selected Group");
    REQUIRE(group->childIds == std::vector<TrackId>{firstId, secondId, thirdId});

    REQUIRE(fixture.tm().getTrackIndex(groupId) == 0);
    REQUIRE(fixture.tm().getTrack(firstId)->parentId == groupId);
    REQUIRE(fixture.tm().getTrack(secondId)->parentId == groupId);
    REQUIRE(fixture.tm().getTrack(thirdId)->parentId == groupId);
}

TEST_CASE("Ungroup track restores children and deletes empty group", "[group_track][selection]") {
    GroupMacroTestFixture fixture;

    auto firstId = fixture.tm().createTrack("Drums", TrackType::Media);
    auto secondId = fixture.tm().createTrack("Bass", TrackType::Media);
    auto groupId = fixture.tm().groupTracks({firstId, secondId}, "Selected Group");

    auto childIds = fixture.tm().ungroupTrack(groupId);

    REQUIRE(childIds == std::vector<TrackId>{firstId, secondId});
    REQUIRE(fixture.tm().getTrack(groupId) == nullptr);
    REQUIRE(fixture.tm().getTrack(firstId)->parentId == INVALID_TRACK_ID);
    REQUIRE(fixture.tm().getTrack(secondId)->parentId == INVALID_TRACK_ID);
    REQUIRE(fixture.tm().getTrackIndex(firstId) == 0);
    REQUIRE(fixture.tm().getTrackIndex(secondId) == 1);
}

TEST_CASE("Group selected child tracks creates nested group inside parent",
          "[group_track][selection]") {
    GroupMacroTestFixture fixture;

    auto parentId = fixture.tm().createGroupTrack("Parent");
    auto firstId = fixture.tm().createTrackInGroup(parentId, "Drums", TrackType::Media);
    auto secondId = fixture.tm().createTrackInGroup(parentId, "Bass", TrackType::Media);
    auto thirdId = fixture.tm().createTrackInGroup(parentId, "Lead", TrackType::Media);

    auto nestedGroupId = fixture.tm().groupTracks({secondId, firstId}, "Nested Group");

    REQUIRE(nestedGroupId != INVALID_TRACK_ID);

    const auto* parent = fixture.tm().getTrack(parentId);
    REQUIRE(parent != nullptr);
    REQUIRE(parent->childIds == std::vector<TrackId>{nestedGroupId, thirdId});

    const auto* nestedGroup = fixture.tm().getTrack(nestedGroupId);
    REQUIRE(nestedGroup != nullptr);
    REQUIRE(nestedGroup->isGroup());
    REQUIRE(nestedGroup->parentId == parentId);
    REQUIRE(nestedGroup->childIds == std::vector<TrackId>{firstId, secondId});

    REQUIRE(fixture.tm().getTrack(firstId)->parentId == nestedGroupId);
    REQUIRE(fixture.tm().getTrack(secondId)->parentId == nestedGroupId);
    REQUIRE(fixture.tm().getTrack(thirdId)->parentId == parentId);
}

TEST_CASE("Audio and Instrument tracks accept instruments", "[group_track][instrument]") {
    GroupMacroTestFixture fixture;

    DeviceInfo instrument;
    instrument.name = "Synth";
    instrument.format = PluginFormat::Internal;
    instrument.pluginId = "4osc";
    instrument.isInstrument = true;

    SECTION("Audio track accepts instrument") {
        auto trackId = fixture.tm().createTrack("Audio", TrackType::Media);
        auto id = fixture.tm().addDeviceToTrack(trackId, instrument);
        REQUIRE(id != INVALID_DEVICE_ID);
    }

    SECTION("Instrument track accepts instrument") {
        auto trackId = fixture.tm().createTrack("Inst", TrackType::Media);
        auto id = fixture.tm().addDeviceToTrack(trackId, instrument);
        REQUIRE(id != INVALID_DEVICE_ID);
    }

    SECTION("Aux track rejects instrument") {
        auto trackId = fixture.tm().createTrack("Aux", TrackType::Aux);
        auto id = fixture.tm().addDeviceToTrack(trackId, instrument);
        REQUIRE(id == INVALID_DEVICE_ID);
    }

    SECTION("Aux track rejects instrument in a rack chain") {
        auto trackId = fixture.tm().createTrack("Aux", TrackType::Aux);
        auto rackId = fixture.tm().addRackToTrack(trackId, "FX Rack");
        auto* rack = fixture.tm().getRack(trackId, rackId);
        REQUIRE(rack != nullptr);
        auto chainId = rack->chains[0].id;
        REQUIRE(fixture.tm().addDeviceToChain(trackId, rackId, chainId, instrument) ==
                INVALID_DEVICE_ID);
    }
}

// ============================================================================
// Macro Value Changed Notifications
// ============================================================================

TEST_CASE("Rack macro value change fires notification", "[macro][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    // Reset spy after track/rack creation notifications
    spy.callCount = 0;

    SECTION("setMacroValue fires macroValueChanged") {
        fixture.tm().setMacroValue(rackPath, 0, 0.75f);

        REQUIRE(spy.callCount == 1);
        REQUIRE(spy.lastTrackId == trackId);
        REQUIRE(spy.lastScope == ChainScope::Rack);
        REQUIRE(spy.lastId == rackId);
        REQUIRE(spy.lastMacroIndex == 0);
        REQUIRE(spy.lastValue == Catch::Approx(0.75f));
    }

    SECTION("setMacroValue clamps value") {
        fixture.tm().setMacroValue(rackPath, 0, 1.5f);

        REQUIRE(spy.callCount == 1);
        REQUIRE(spy.lastValue == Catch::Approx(1.0f));

        auto* rack = fixture.tm().getRackByPath(rackPath);
        REQUIRE(rack->macros[0].value == Catch::Approx(1.0f));
    }

    SECTION("setMacroValue with invalid index does nothing") {
        fixture.tm().setMacroValue(rackPath, 99, 0.5f);
        REQUIRE(spy.callCount == 0);
    }

    SECTION("Multiple macro value changes fire separately") {
        fixture.tm().setMacroValue(rackPath, 0, 0.1f);
        fixture.tm().setMacroValue(rackPath, 1, 0.9f);

        REQUIRE(spy.callCount == 2);
        REQUIRE(spy.lastMacroIndex == 1);
        REQUIRE(spy.lastValue == Catch::Approx(0.9f));
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Device macro value change fires notification", "[macro][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    REQUIRE(deviceId != INVALID_DEVICE_ID);

    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    // Reset spy after creation notifications
    spy.callCount = 0;

    SECTION("setMacroValue fires macroValueChanged") {
        fixture.tm().setMacroValue(devicePath, 0, 0.3f);

        REQUIRE(spy.callCount == 1);
        REQUIRE(spy.lastTrackId == trackId);
        REQUIRE(spy.lastScope == ChainScope::Device);
        REQUIRE(spy.lastId == deviceId);
        REQUIRE(spy.lastMacroIndex == 0);
        REQUIRE(spy.lastValue == Catch::Approx(0.3f));
    }

    SECTION("setMacroValue clamps value") {
        fixture.tm().setMacroValue(devicePath, 0, -0.5f);

        REQUIRE(spy.callCount == 1);
        REQUIRE(spy.lastValue == Catch::Approx(0.0f));
    }

    SECTION("setMacroValue with invalid index does nothing") {
        fixture.tm().setMacroValue(devicePath, 99, 0.5f);
        REQUIRE(spy.callCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

// ============================================================================
// Macro Link Amount Notifications
// ============================================================================

TEST_CASE("Rack macro link amount change fires modifiers notification", "[macro][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    // Add a device inside the rack so we have a valid target
    auto* rack = fixture.tm().getRackByPath(rackPath);
    auto chainId = rack->chains[0].id;
    auto chainPath = ChainNodePath::chain(trackId, rackId, chainId);

    DeviceInfo delay;
    delay.name = "Delay";
    delay.format = PluginFormat::Internal;
    delay.pluginId = "delay";
    auto delayId = fixture.tm().addDeviceToChainByPath(chainPath, delay);

    ControlTarget target = ControlTarget::pluginParam(
        ChainNodePath::chainDevice(trackId, rackId, chainId, delayId), 0);

    // Reset spy counters
    spy.modifiersChangedCount = 0;
    spy.devicesChangedCount = 0;

    SECTION("New link fires trackDevicesChanged") {
        fixture.tm().setMacroLinkAmount(rackPath, 0, target, 0.5f);

        REQUIRE(spy.devicesChangedCount == 1);
        REQUIRE(spy.lastDevicesTrackId == trackId);
    }

    SECTION("Updating existing link fires deviceModifiersChanged") {
        // Create the link first
        fixture.tm().setMacroLinkAmount(rackPath, 0, target, 0.5f);
        spy.modifiersChangedCount = 0;
        spy.devicesChangedCount = 0;

        // Update the existing link
        fixture.tm().setMacroLinkAmount(rackPath, 0, target, 0.8f);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.lastModifiersTrackId == trackId);
        // Should NOT fire trackDevicesChanged for an amount-only change
        REQUIRE(spy.devicesChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Device macro link amount change fires notifications", "[macro][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    ControlTarget target = testPluginParam(deviceId, 0, trackId);

    // Reset spy counters
    spy.modifiersChangedCount = 0;
    spy.devicesChangedCount = 0;

    SECTION("New device macro link fires trackDevicesChanged") {
        fixture.tm().setMacroLinkAmount(devicePath, 0, target, 0.5f);

        REQUIRE(spy.devicesChangedCount == 1);
        REQUIRE(spy.lastDevicesTrackId == trackId);
    }

    SECTION("Updating existing device macro link fires deviceModifiersChanged") {
        fixture.tm().setMacroLinkAmount(devicePath, 0, target, 0.5f);
        spy.modifiersChangedCount = 0;
        spy.devicesChangedCount = 0;

        fixture.tm().setMacroLinkAmount(devicePath, 0, target, 0.9f);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.lastModifiersTrackId == trackId);
        REQUIRE(spy.devicesChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Device macro target fires trackDevicesChanged", "[macro][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    // Reset spy counters
    spy.devicesChangedCount = 0;

    SECTION("setMacroTarget with new target fires deviceModifiersChanged") {
        ControlTarget target = testPluginParam(deviceId, 2, trackId);
        fixture.tm().setMacroTarget(devicePath, 0, target);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setMacroTarget with existing target does not fire") {
        ControlTarget target = testPluginParam(deviceId, 2, trackId);
        fixture.tm().setMacroTarget(devicePath, 0, target);
        spy.modifiersChangedCount = 0;

        // Same target again - link already exists, should not fire
        fixture.tm().setMacroTarget(devicePath, 0, target);
        REQUIRE(spy.modifiersChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

// ============================================================================
// Device Mod Property Notifications
// ============================================================================

TEST_CASE("Device mod property changes fire deviceModifiersChanged", "[mod][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    // Add a mod so we have something to modify
    fixture.tm().addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);

    // Reset spy counters after setup
    spy.modifiersChangedCount = 0;
    spy.devicesChangedCount = 0;

    SECTION("setModRate fires deviceModifiersChanged") {
        fixture.tm().setModRate(devicePath, 0, 2.5f);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.lastModifiersTrackId == trackId);
    }

    // The chain and the inspector each show the mods; an add in one has to reach the other
    // without a devices notification, which rebuilds the chain and closes its open editor.
    SECTION("addMod fires deviceModifiersChanged, not trackDevicesChanged") {
        fixture.tm().addMod(devicePath, 1, ModType::LFO, LFOWaveform::Sine);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.lastModifiersTrackId == trackId);
        REQUIRE(spy.devicesChangedCount == 0);
    }

    SECTION("setModWaveform fires deviceModifiersChanged") {
        fixture.tm().setModWaveform(devicePath, 0, LFOWaveform::Square);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.lastModifiersTrackId == trackId);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].waveform == LFOWaveform::Square);
    }

    SECTION("setModTempoSync fires deviceModifiersChanged") {
        fixture.tm().setModTempoSync(devicePath, 0, true);

        REQUIRE(spy.modifiersChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].tempoSync == true);
    }

    SECTION("setModSyncDivision fires deviceModifiersChanged") {
        fixture.tm().setModSyncDivision(devicePath, 0, SyncDivision::Quarter);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModTriggerMode fires deviceModifiersChanged") {
        fixture.tm().setModTriggerMode(devicePath, 0, LFOTriggerMode::MIDI);

        REQUIRE(spy.modifiersChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].triggerMode == LFOTriggerMode::MIDI);
    }

    SECTION("setModPhaseOffset fires deviceModifiersChanged") {
        fixture.tm().setModPhaseOffset(devicePath, 0, 0.25f);

        REQUIRE(spy.modifiersChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].phaseOffset == Catch::Approx(0.25f));
    }

    SECTION("setModPhaseOffset clamps to 0-1") {
        fixture.tm().setModPhaseOffset(devicePath, 0, 1.5f);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].phaseOffset == Catch::Approx(1.0f));
    }

    SECTION("setModName does NOT fire notification") {
        fixture.tm().setModName(devicePath, 0, "My LFO");

        REQUIRE(spy.modifiersChangedCount == 0);
        REQUIRE(spy.devicesChangedCount == 0);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].name == "My LFO");
    }

    SECTION("setModCurvePreset fires modifiers notification") {
        fixture.tm().setModCurvePreset(devicePath, 0, CurvePreset::Exponential);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.devicesChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Device mod type change fires trackDevicesChanged", "[mod][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    fixture.tm().addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);

    spy.devicesChangedCount = 0;
    spy.modifiersChangedCount = 0;

    SECTION("setModType fires trackDevicesChanged") {
        fixture.tm().setModType(devicePath, 0, ModType::Envelope);

        REQUIRE(spy.devicesChangedCount == 1);
        REQUIRE(spy.lastDevicesTrackId == trackId);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].type == ModType::Envelope);
    }

    SECTION("setModEnabled fires trackDevicesChanged") {
        fixture.tm().setModEnabled(devicePath, 0, false);

        REQUIRE(spy.devicesChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].enabled == false);
    }

    fixture.tm().removeListener(&spy);
}

// ============================================================================
// Device Mod Target and Link Notifications
// ============================================================================

TEST_CASE("Device mod target fires deviceModifiersChanged", "[mod][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    fixture.tm().addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);

    spy.modifiersChangedCount = 0;
    spy.devicesChangedCount = 0;

    SECTION("setModTarget fires deviceModifiersChanged") {
        ControlTarget target = testPluginParam(deviceId, 3, trackId);
        fixture.tm().setModTarget(devicePath, 0, target);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.lastModifiersTrackId == trackId);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].getLink(target) != nullptr);
    }

    SECTION("setModTarget creates link automatically") {
        ControlTarget target = testPluginParam(deviceId, 3, trackId);
        fixture.tm().setModTarget(devicePath, 0, target);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].getLink(target) != nullptr);
        REQUIRE(dev->mods[0].getLink(target)->amount == Catch::Approx(1.0f));

        // Picking it again keeps the amount it was given since.
        fixture.tm().setModLinkAmount(devicePath, 0, target, 0.4f);
        fixture.tm().setModTarget(devicePath, 0, target);
        REQUIRE(dev->mods[0].getLink(target)->amount == Catch::Approx(0.4f));
    }

    SECTION("removeModLink fires deviceModifiersChanged") {
        ControlTarget target = testPluginParam(deviceId, 3, trackId);
        fixture.tm().setModTarget(devicePath, 0, target);
        spy.modifiersChangedCount = 0;

        fixture.tm().removeModLink(devicePath, 0, target);

        REQUIRE(spy.modifiersChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].getLink(target) == nullptr);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Device mod link amount fires deviceModifiersChanged", "[mod][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    fixture.tm().addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);

    ControlTarget target = testPluginParam(deviceId, 2, trackId);

    spy.modifiersChangedCount = 0;

    SECTION("setModLinkAmount creates link and fires") {
        fixture.tm().setModLinkAmount(devicePath, 0, target, 0.7f);

        REQUIRE(spy.modifiersChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].getLink(target) != nullptr);
        REQUIRE(dev->mods[0].getLink(target)->amount == Catch::Approx(0.7f));
    }

    SECTION("setModLinkAmount updates existing link") {
        fixture.tm().setModLinkAmount(devicePath, 0, target, 0.3f);
        spy.modifiersChangedCount = 0;

        fixture.tm().setModLinkAmount(devicePath, 0, target, 0.9f);

        REQUIRE(spy.modifiersChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].getLink(target)->amount == Catch::Approx(0.9f));
    }

    SECTION("setModLinkEnabled toggles existing link without changing amount") {
        fixture.tm().setModLinkAmount(devicePath, 0, target, 0.7f);
        spy.modifiersChangedCount = 0;

        fixture.tm().setModLinkEnabled(devicePath, 0, target, false);

        REQUIRE(spy.modifiersChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].getLink(target) != nullptr);
        REQUIRE_FALSE(dev->mods[0].getLink(target)->enabled);
        REQUIRE(dev->mods[0].getLink(target)->amount == Catch::Approx(0.7f));

        spy.modifiersChangedCount = 0;
        fixture.tm().setModLinkEnabled(devicePath, 0, target, true);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(dev->mods[0].getLink(target)->enabled);
        REQUIRE(dev->mods[0].getLink(target)->amount == Catch::Approx(0.7f));
    }

    SECTION("Multiple mod links to different params") {
        ControlTarget target2 = testPluginParam(deviceId, 5, trackId);

        fixture.tm().setModLinkAmount(devicePath, 0, target, 0.4f);
        fixture.tm().setModLinkAmount(devicePath, 0, target2, 0.6f);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->mods[0].links.size() == 2);
        REQUIRE(dev->mods[0].getLink(target)->amount == Catch::Approx(0.4f));
        REQUIRE(dev->mods[0].getLink(target2)->amount == Catch::Approx(0.6f));
    }

    fixture.tm().removeListener(&spy);
}

// ============================================================================
// Rack Mod Property Notifications
// ============================================================================

TEST_CASE("Rack mod property changes fire deviceModifiersChanged", "[mod][notification][rack]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    fixture.tm().addMod(rackPath, 0, ModType::LFO, LFOWaveform::Sine);

    spy.modifiersChangedCount = 0;
    spy.devicesChangedCount = 0;

    SECTION("setModRate fires deviceModifiersChanged") {
        fixture.tm().setModRate(rackPath, 0, 3.0f);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.lastModifiersTrackId == trackId);
    }

    SECTION("setModWaveform fires deviceModifiersChanged") {
        fixture.tm().setModWaveform(rackPath, 0, LFOWaveform::Triangle);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModTempoSync fires deviceModifiersChanged") {
        fixture.tm().setModTempoSync(rackPath, 0, true);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModSyncDivision fires deviceModifiersChanged") {
        fixture.tm().setModSyncDivision(rackPath, 0, SyncDivision::Eighth);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModTriggerMode fires deviceModifiersChanged") {
        fixture.tm().setModTriggerMode(rackPath, 0, LFOTriggerMode::Transport);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModPhaseOffset fires deviceModifiersChanged") {
        fixture.tm().setModPhaseOffset(rackPath, 0, 0.5f);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModTarget fires deviceModifiersChanged") {
        ControlTarget target = testPluginParam(42, 0, trackId);
        fixture.tm().setModTarget(rackPath, 0, target);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModLinkAmount fires deviceModifiersChanged") {
        ControlTarget target = testPluginParam(42, 0, trackId);
        fixture.tm().setModLinkAmount(rackPath, 0, target, 0.6f);

        REQUIRE(spy.modifiersChangedCount == 1);
    }

    SECTION("setModName does NOT fire notification") {
        fixture.tm().setModName(rackPath, 0, "Custom LFO");

        REQUIRE(spy.modifiersChangedCount == 0);
        REQUIRE(spy.devicesChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Rack mod type and enable change fire trackDevicesChanged", "[mod][notification][rack]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    fixture.tm().addMod(rackPath, 0, ModType::LFO, LFOWaveform::Sine);

    spy.devicesChangedCount = 0;

    SECTION("setModType fires trackDevicesChanged") {
        fixture.tm().setModType(rackPath, 0, ModType::Envelope);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    SECTION("setModEnabled fires trackDevicesChanged") {
        fixture.tm().setModEnabled(rackPath, 0, false);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    fixture.tm().removeListener(&spy);
}

// ============================================================================
// Macro and Mod Page Management Notifications
// ============================================================================

TEST_CASE("Device macro page add/remove fires trackDevicesChanged", "[macro][notification][page]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    spy.devicesChangedCount = 0;

    SECTION("addMacroPage fires trackDevicesChanged") {
        fixture.tm().addMacroPage(devicePath);

        REQUIRE(spy.devicesChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        // Default is NUM_MACROS (16), adding a page adds 8 more
        REQUIRE(dev->macros.size() == NUM_MACROS + 8);
    }

    SECTION("removeMacroPage fires trackDevicesChanged when page removed") {
        // Add a page first so we can remove it
        fixture.tm().addMacroPage(devicePath);
        spy.devicesChangedCount = 0;

        fixture.tm().removeMacroPage(devicePath);

        REQUIRE(spy.devicesChangedCount == 1);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->macros.size() == NUM_MACROS);
    }

    SECTION("removeMacroPage does not fire when at minimum") {
        fixture.tm().removeMacroPage(devicePath);

        // Should not fire - already at minimum
        REQUIRE(spy.devicesChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Rack macro page add/remove fires trackDevicesChanged", "[macro][notification][page]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    spy.devicesChangedCount = 0;

    SECTION("addMacroPage fires trackDevicesChanged") {
        fixture.tm().addMacroPage(rackPath);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    SECTION("removeMacroPage fires when page removed") {
        fixture.tm().addMacroPage(rackPath);
        spy.devicesChangedCount = 0;

        fixture.tm().removeMacroPage(rackPath);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    SECTION("removeMacroPage does not fire when at minimum") {
        fixture.tm().removeMacroPage(rackPath);

        REQUIRE(spy.devicesChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Device mod page add/remove fires trackDevicesChanged", "[mod][notification][page]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    spy.devicesChangedCount = 0;

    SECTION("addModPage fires trackDevicesChanged") {
        fixture.tm().addModPage(devicePath);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    SECTION("removeModPage fires when page removed") {
        fixture.tm().addModPage(devicePath);
        spy.devicesChangedCount = 0;

        fixture.tm().removeModPage(devicePath);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Rack mod page add/remove fires trackDevicesChanged", "[mod][notification][page]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    spy.devicesChangedCount = 0;

    SECTION("addModPage fires trackDevicesChanged") {
        fixture.tm().addModPage(rackPath);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    SECTION("removeModPage fires when page removed") {
        fixture.tm().addModPage(rackPath);
        spy.devicesChangedCount = 0;

        fixture.tm().removeModPage(rackPath);

        REQUIRE(spy.devicesChangedCount == 1);
    }

    fixture.tm().removeListener(&spy);
}

// ============================================================================
// Rack Macro Target Notification
// ============================================================================

TEST_CASE("Rack macro target fires deviceModifiersChanged", "[macro][notification][rack]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    spy.modifiersChangedCount = 0;
    spy.devicesChangedCount = 0;

    // Step 4 converged the per-scope notification divergence: a new macro
    // target on any scope (Track/Rack/Device) now fires the lighter
    // deviceModifiersChanged. The pre-step-4 rack path fired the heavier
    // trackDevicesChanged.
    SECTION("setMacroTarget fires deviceModifiersChanged") {
        ControlTarget target = testPluginParam(42, 0, trackId);
        fixture.tm().setMacroTarget(rackPath, 0, target);

        REQUIRE(spy.modifiersChangedCount == 1);
        REQUIRE(spy.devicesChangedCount == 0);
    }

    fixture.tm().removeListener(&spy);
}

// ============================================================================
// Macro Name Changes (silent - no notification)
// ============================================================================

TEST_CASE("Macro name changes are silent", "[macro][notification]") {
    GroupMacroTestFixture fixture;
    MacroListenerSpy spy;
    fixture.tm().addListener(&spy);

    auto trackId = fixture.tm().createTrack("Test Track");
    auto rackId = fixture.tm().addRackToTrack(trackId, "Test Rack");
    auto rackPath = ChainNodePath::rack(trackId, rackId);

    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    spy.callCount = 0;
    spy.modifiersChangedCount = 0;
    spy.devicesChangedCount = 0;

    SECTION("setMacroName does not fire") {
        fixture.tm().setMacroName(rackPath, 0, "Cutoff");

        REQUIRE(spy.callCount == 0);
        REQUIRE(spy.modifiersChangedCount == 0);
        REQUIRE(spy.devicesChangedCount == 0);

        auto* rack = fixture.tm().getRackByPath(rackPath);
        REQUIRE(rack->macros[0].name == "Cutoff");
    }

    SECTION("setMacroName does not fire") {
        fixture.tm().setMacroName(devicePath, 0, "Filter");

        REQUIRE(spy.callCount == 0);
        REQUIRE(spy.modifiersChangedCount == 0);
        REQUIRE(spy.devicesChangedCount == 0);

        auto* dev = fixture.tm().getDeviceInChainByPath(devicePath);
        REQUIRE(dev->macros[0].name == "Filter");
    }

    fixture.tm().removeListener(&spy);
}

TEST_CASE("Macro and mod rename commands undo and redo", "[macro][mod][undo]") {
    GroupMacroTestFixture fixture;
    auto& undo = UndoManager::getInstance();

    auto trackId = fixture.tm().createTrack("Test Track");
    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    fixture.tm().addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);

    undo.executeCommand(std::make_unique<SetMacroNameCommand>(devicePath, 0, "Filter Cutoff"));
    REQUIRE(fixture.tm().getDeviceInChainByPath(devicePath)->macros[0].name == "Filter Cutoff");
    REQUIRE(undo.getUndoDescription() == "Rename Macro");

    REQUIRE(undo.undo());
    REQUIRE(fixture.tm().getDeviceInChainByPath(devicePath)->macros[0].name == "Macro 1");

    REQUIRE(undo.redo());
    REQUIRE(fixture.tm().getDeviceInChainByPath(devicePath)->macros[0].name == "Filter Cutoff");

    undo.executeCommand(std::make_unique<SetModNameCommand>(devicePath, 0, "Slow Sweep"));
    REQUIRE(fixture.tm().getDeviceInChainByPath(devicePath)->mods[0].name == "Slow Sweep");
    REQUIRE(undo.getUndoDescription() == "Rename Modulator");

    REQUIRE(undo.undo());
    REQUIRE(fixture.tm().getDeviceInChainByPath(devicePath)->mods[0].name == "LFO 1");

    REQUIRE(undo.redo());
    REQUIRE(fixture.tm().getDeviceInChainByPath(devicePath)->mods[0].name == "Slow Sweep");
}

TEST_CASE("Macro and mod custom names serialize", "[macro][mod][serialization]") {
    DeviceInfo device;
    device.name = "TestDevice";
    device.macros[0].name = "Filter Cutoff";
    device.mods.push_back(ModInfo(0));
    device.mods[0].name = "Slow Sweep";

    DeviceInfo restored;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(device),
                                                     restored));
    REQUIRE(restored.macros[0].name == "Filter Cutoff");
    REQUIRE(restored.mods[0].name == "Slow Sweep");
}

TEST_CASE("Device parameter selections serialize", "[device][serialization][mixer][ai]") {
    DeviceInfo device;
    device.name = "TestDevice";
    device.visibleParameters = {1, 3, 5};
    device.miniMixerParameters = {2, 4};
    device.aiSoundDesignerParameters = {0, 6, 8};
    device.aiSoundDesignerPrompt = "Keep transients crisp.";
    device.producesMidi = true;

    DeviceInfo restored;
    REQUIRE(ProjectSerializer::deserializeDeviceInfo(ProjectSerializer::serializeDeviceInfo(device),
                                                     restored));
    REQUIRE(restored.visibleParameters == std::vector<int>{1, 3, 5});
    REQUIRE(restored.miniMixerParameters == std::vector<int>{2, 4});
    REQUIRE(restored.aiSoundDesignerParameters == std::vector<int>{0, 6, 8});
    REQUIRE(restored.aiSoundDesignerPrompt == "Keep transients crisp.");
    REQUIRE(restored.producesMidi);
}

TEST_CASE("Automation display names include custom macro and mod names",
          "[macro][mod][automation]") {
    GroupMacroTestFixture fixture;

    auto trackId = fixture.tm().createTrack("Test Track");
    DeviceInfo device;
    device.name = "TestDevice";
    auto deviceId = fixture.tm().addDeviceToTrack(trackId, device);
    auto devicePath = ChainNodePath::topLevelDevice(trackId, deviceId);

    fixture.tm().addMod(devicePath, 0, ModType::LFO, LFOWaveform::Sine);

    auto macroTarget = ControlTarget::deviceMacro(devicePath, 0);
    auto modTarget = ControlTarget::modParam(devicePath, 0, 0);

    REQUIRE(getDisplayNameForTarget(macroTarget) == "Macro 1");
    REQUIRE(getDisplayNameForTarget(modTarget) == "LFO 1 Rate");

    fixture.tm().setMacroName(devicePath, 0, "Filter Cutoff");
    fixture.tm().setModName(devicePath, 0, "Slow Sweep");

    REQUIRE(getDisplayNameForTarget(macroTarget) == "Filter Cutoff [Macro 1]");
    REQUIRE(getDisplayNameForTarget(modTarget) == "Slow Sweep [LFO 1] Rate");
    REQUIRE(getMacroDisplayName(0, "Filter Cutoff") == "Filter Cutoff [Macro 1]");
    REQUIRE(getModParameterDisplayName(fixture.tm().getDeviceInChainByPath(devicePath)->mods[0],
                                       0) == "Slow Sweep [LFO 1] Rate");

    AutomationLaneInfo macroLane;
    macroLane.target = macroTarget;
    macroLane.name = "Macro 1";
    REQUIRE(macroLane.getDisplayName() == "Filter Cutoff [Macro 1]");

    AutomationLaneInfo modLane;
    modLane.target = modTarget;
    modLane.name = "Mod 0 Param 0";
    REQUIRE(modLane.getDisplayName() == "Slow Sweep [LFO 1] Rate");
}
