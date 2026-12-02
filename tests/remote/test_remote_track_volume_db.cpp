// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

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

TEST_CASE("A track's volume is read and written in dB over the Remote API (#3493)",
          "[remote][tracks][volume]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    auto& tracks = TrackManager::getInstance();
    tracks.clearAllTracks();
    UndoManager::getInstance().clearHistory();
    const auto trackId = tracks.createTrack("Audio 1", TrackType::Media);

    MockMagdaApi api;
    api.tracks_.tracks.push_back(*tracks.getTrack(trackId));
    api.tracks_.tracks.back().volume = 0.5f;
    RemoteApiService service(api);

    SECTION("get reads it beside the linear gain") {
        const auto response = run(service, "tracks.get", object({{"trackId", trackId}}));
        REQUIRE(response.ok);
        CHECK(static_cast<double>(response.result["volumeDb"]) == Catch::Approx(-6.0206));
    }
    SECTION("a silent track reads null") {
        api.tracks_.tracks.back().volume = 0.0f;
        const auto response = run(service, "tracks.get", object({{"trackId", trackId}}));
        REQUIRE(response.ok);
        CHECK(response.result.getDynamicObject()->hasProperty("volumeDb"));
        CHECK(response.result["volumeDb"].isVoid());
    }
    SECTION("update writes it as one undo step") {
        const auto response =
            run(service, "tracks.update", object({{"trackId", trackId}, {"volumeDb", -12.0}}));
        REQUIRE(response.ok);
        REQUIRE(api.undo_.commands.size() == 1);
        api.undo_.commands.back()->execute();
        CHECK(tracks.getTrack(trackId)->volume == Catch::Approx(0.251189).epsilon(1e-5));
    }
    SECTION("a null volumeDb silences the track") {
        const auto input = juce::JSON::parse(juce::String(R"({"trackId":)") +
                                             juce::String(trackId) + R"(,"volumeDb":null})");
        const auto response = run(service, "tracks.update", input);
        REQUIRE(response.ok);
        REQUIRE(api.undo_.commands.size() == 1);
        api.undo_.commands.back()->execute();
        CHECK(tracks.getTrack(trackId)->volume == 0.0f);
    }
    SECTION("writing back the value it read over JSON changes nothing") {
        const auto read = run(service, "tracks.get", object({{"trackId", trackId}}));
        REQUIRE(read.ok);
        const auto wire = juce::JSON::parse(juce::JSON::toString(read.result));
        const auto response = run(service, "tracks.update",
                                  object({{"trackId", trackId}, {"volumeDb", wire["volumeDb"]}}));
        REQUIRE(response.ok);
        CHECK(api.undo_.commands.empty());
    }
    SECTION("volume and volumeDb together are refused") {
        const auto response =
            run(service, "tracks.update",
                object({{"trackId", trackId}, {"volume", 1.0}, {"volumeDb", 0.0}}));
        REQUIRE_FALSE(response.ok);
        CHECK(api.undo_.commands.empty());
    }
    SECTION("above the fader's +6 dB is refused") {
        const auto response =
            run(service, "tracks.update", object({{"trackId", trackId}, {"volumeDb", 7.0}}));
        REQUIRE_FALSE(response.ok);
        CHECK(api.undo_.commands.empty());
    }

    tracks.clearAllTracks();
}
