// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"
#include "magda/daw/project/serialization/ProjectSerializer.hpp"

using namespace magda;
using namespace magda::remote;
using magda::test::fullyGrantedContext;
using magda::test::MockMagdaApi;

namespace {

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

}  // namespace

TEST_CASE("A track's role is read and written over the Remote API (#3497, #3504)",
          "[remote][tracks][roles]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    UndoManager::getInstance().clearHistory();
    const auto trackId = tracks.createTrack("Audio 1", TrackType::Media);

    MockMagdaApi api;
    api.tracks_.tracks.push_back(*tracks.getTrack(trackId));
    api.tracks_.tracks.back().role = TrackRole::Kick;
    RemoteApiService service(api);

    SECTION("get reads its id") {
        const auto response = run(service, "tracks.get", object({{"trackId", trackId}}));
        REQUIRE(response.ok);
        REQUIRE(response.result["role"] == juce::var("kick"));
    }
    SECTION("update writes it as one undo step that undo takes back") {
        const auto response =
            run(service, "tracks.update", object({{"trackId", trackId}, {"role", "hi-hat"}}));
        REQUIRE(response.ok);
        REQUIRE(api.undo_.commands.size() == 1);
        REQUIRE(api.undo_.commands.back()->getDescription() == "Set Track Role");

        api.undo_.commands.back()->execute();
        REQUIRE(tracks.getTrack(trackId)->role == TrackRole::HiHat);
        REQUIRE(tracks.getMixRole(trackId) == "hi-hat");
        api.undo_.commands.back()->undo();
        REQUIRE(tracks.getTrack(trackId)->role == TrackRole::None);
        REQUIRE(tracks.getMixRole(trackId) == "audio");
    }
    SECTION("none clears it") {
        const auto response =
            run(service, "tracks.update", object({{"trackId", trackId}, {"role", "none"}}));
        REQUIRE(response.ok);
        REQUIRE(api.undo_.commands.size() == 1);
    }
    SECTION("restating the role changes nothing") {
        const auto response =
            run(service, "tracks.update", object({{"trackId", trackId}, {"role", "kick"}}));
        REQUIRE(response.ok);
        REQUIRE(api.undo_.commands.empty());
    }
    SECTION("a role that is not in the list is refused") {
        const auto response =
            run(service, "tracks.update", object({{"trackId", trackId}, {"role", "kick in"}}));
        REQUIRE_FALSE(response.ok);
        REQUIRE(api.undo_.commands.empty());
    }

    tracks.clearAllTracks();
}

TEST_CASE("Every track role has a distinct id that reads back (#3504)", "[tracks][roles]") {
    for (int i = 0; i < kTrackRoleCount; ++i) {
        const auto role = static_cast<TrackRole>(i);
        CHECK(trackRoleFromId(trackRoleId(role)) == role);
        CHECK_FALSE(trackRoleName(role).empty());
    }
    CHECK_FALSE(trackRoleFromId("Kick").has_value());
}

TEST_CASE("A track's role survives a save and load (#3497, #3504)",
          "[project][serialization][roles]") {
    TrackInfo track;
    track.type = TrackType::Media;
    track.role = TrackRole::LeadVocal;
    TrackInfo loaded;
    auto saved = ProjectSerializer::serializeTrackInfo(track);
    CHECK(saved["role"] == juce::var("lead-vocal"));
    REQUIRE(ProjectSerializer::deserializeTrackInfo(saved, loaded));
    CHECK(loaded.role == TrackRole::LeadVocal);

    saved.getDynamicObject()->setProperty("role", "theremin");
    TrackInfo unknown;
    REQUIRE(ProjectSerializer::deserializeTrackInfo(saved, unknown));
    CHECK(unknown.role == TrackRole::None);

    TrackInfo unassigned;
    unassigned.type = TrackType::Media;
    CHECK_FALSE(ProjectSerializer::serializeTrackInfo(unassigned).hasProperty("role"));
}
