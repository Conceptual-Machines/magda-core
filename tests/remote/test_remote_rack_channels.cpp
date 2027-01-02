// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "RemoteTestScopes.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/remote_api.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/ClipManager.hpp"
#include "magda/daw/core/RackChannels.hpp"
#include "magda/daw/core/SelectionManager.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/ProjectManager.hpp"

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;

namespace {

void resetState() {
    ProjectManager::getInstance().getMutableProjectInfo() = ProjectInfo();
    ClipManager::getInstance().clearAllClips();
    TrackManager::getInstance().clearAllTracks();
    UndoManager::getInstance().clearHistory();
    SelectionManager::getInstance().clearSelection();
}

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

Response run(RemoteApiService& service, const juce::String& name, const juce::var& input) {
    Response captured;
    service.dispatch(name, input, fullyGrantedContext(),
                     [&](Response response) { captured = std::move(response); });
    return captured;
}

struct Fixture {
    ScopedMessageThreadAssertionDisabler disabler;
    MagdaApiLive api;
    TrackId track = INVALID_TRACK_ID;
    ClipId clipId = INVALID_CLIP_ID;
    ChainNodePath rackPath;

    Fixture() {
        resetState();
        auto& tracks = TrackManager::getInstance();
        track = tracks.createTrack("Keys", TrackType::Media);
        rackPath = ChainNodePath::rack(track, tracks.addRackToTrack(track, "Hands"));
        tracks.addChainToRack(rackPath, "Right");
        clipId = api.clips().createMidiClipBeats(track, 0.0, 4.0);
    }
    ~Fixture() {
        resetState();
    }
};

}  // namespace

TEST_CASE("A note's rack channel is read, set and kept over the Remote API (#3938)",
          "[remote][midi][channels][3938]") {
    Fixture fixture;
    RemoteApiService service(fixture.api);
    const auto& notes = ClipManager::getInstance().getClip(fixture.clipId)->midiNotes;

    REQUIRE(run(service, "clips.addMidiEvents",
                object({{"clipId", fixture.clipId},
                        {"events", juce::Array<juce::var>{object({{"type", "note"},
                                                                  {"note", 60},
                                                                  {"velocity", 100},
                                                                  {"beat", 0.0},
                                                                  {"lengthBeats", 1.0},
                                                                  {"rackChannel", 2}})}}}))
                .ok);
    REQUIRE(notes.front().rackChannel == 2);

    const auto listed = run(service, "clips.listMidiEvents", object({{"clipId", fixture.clipId}}));
    REQUIRE(listed.ok);
    CHECK(static_cast<int>(listed.result[0]["rackChannel"]) == 2);

    // Left out, it stays; given, it changes.
    const auto update = [&](const juce::var& event) {
        return run(service, "clips.updateMidiEvents",
                   object({{"clipId", fixture.clipId}, {"events", juce::Array<juce::var>{event}}}))
            .ok;
    };
    juce::var event(listed.result[0].getDynamicObject()->clone().release());
    event.getDynamicObject()->removeProperty("rackChannel");
    event.getDynamicObject()->setProperty("note", 62);
    REQUIRE(update(event));
    CHECK(notes.front().noteNumber == 62);
    CHECK(notes.front().rackChannel == 2);
    event.getDynamicObject()->setProperty("rackChannel", 1);
    REQUIRE(update(event));
    CHECK(notes.front().rackChannel == 1);
    event.getDynamicObject()->setProperty("rackChannel", 128);
    CHECK_FALSE(update(event));
}

TEST_CASE("A rack is made multichannel and its chains coloured over the Remote API (#3938)",
          "[remote][racks][channels][3938]") {
    Fixture fixture;
    RemoteApiService service(fixture.api);
    auto& tracks = TrackManager::getInstance();
    const auto& rack = *tracks.getRackByPath(fixture.rackPath);
    const auto rackPath = toJson(makeDevicePathDto(fixture.rackPath));

    const auto updated = run(service, "racks.update",
                             object({{"rackPath", rackPath},
                                     {"multichannel", true},
                                     {"liveChannel", 2},
                                     {"liveByMidiChannel", true}}));
    REQUIRE(updated.ok);
    CHECK(rack.multichannel);
    CHECK(rack.liveChannel == 2);
    CHECK(rack.liveByMidiChannel);

    const auto chain = fixture.rackPath.withChain(rack.chains.back().id);
    REQUIRE(run(service, "chains.update",
                object({{"chainPath", toJson(makeDevicePathDto(chain))},
                        {"colourArgb", static_cast<juce::int64>(0xff336699)}}))
                .ok);
    CHECK(rack.chains.back().colour == 0xff336699);

    const auto second =
        ChainNodePath::rack(fixture.track, tracks.addRackToTrack(fixture.track, "Second"));
    CHECK_FALSE(
        run(service, "racks.update",
            object({{"rackPath", toJson(makeDevicePathDto(second))}, {"multichannel", true}}))
            .ok);

    UndoManager::getInstance().undo();
    UndoManager::getInstance().undo();
    CHECK_FALSE(tracks.getRackByPath(fixture.rackPath)->multichannel);
}
