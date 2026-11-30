// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_service.hpp"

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

ProjectTimelineMarker marker(int id, double beat, const juce::String& name) {
    return {id, beat, name, 0xFF112233};
}

/// The mock undo stack keeps commands without running them; run the last one as the app would.
void applyLast(MockMagdaApi& api) {
    REQUIRE_FALSE(api.undo_.commands.empty());
    api.undo_.commands.back()->execute();
}

}  // namespace

TEST_CASE("Markers are read and written over the Remote API (#3490)", "[remote][markers]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    api.project_.info.markers = {marker(1, 0.0, "Intro"), marker(4, 32.0, "Chorus")};
    RemoteApiService service(api);

    SECTION("list reads them in position order") {
        const auto response = run(service, "markers.list", juce::var(new juce::DynamicObject()));
        REQUIRE(response.ok);
        REQUIRE(response.result.size() == 2);
        REQUIRE(response.result[1]["name"] == juce::var("Chorus"));
        REQUIRE(static_cast<double>(response.result[1]["beat"]) == 32.0);
        REQUIRE(static_cast<juce::int64>(response.result[1]["colourArgb"]) == 0xFF112233);
    }
    SECTION("create takes the next id, as one undo step that undo takes back") {
        const auto response =
            run(service, "markers.create", object({{"beat", 16.0}, {"name", "Verse"}}));
        REQUIRE(response.ok);
        REQUIRE(static_cast<int>(response.result["id"]) == 5);
        REQUIRE(api.undo_.commands.size() == 1);
        REQUIRE(api.undo_.commands.back()->getDescription() == "Add Marker");

        applyLast(api);
        REQUIRE(api.project_.info.markers.size() == 3);
        REQUIRE(api.project_.info.markers[1].name == "Verse");
        api.undo_.commands.back()->undo();
        REQUIRE(api.project_.info.markers.size() == 2);
    }
    SECTION("create refuses a position another marker holds") {
        const auto response = run(service, "markers.create", object({{"beat", 32.0}}));
        REQUIRE_FALSE(response.ok);
        REQUIRE(response.error.code == ErrorCode::Conflict);
        REQUIRE(api.undo_.commands.empty());
    }
    SECTION("update renames and moves, and reorders by position") {
        const auto response =
            run(service, "markers.update", object({{"id", 1}, {"name", "Outro"}, {"beat", 64.0}}));
        REQUIRE(response.ok);
        applyLast(api);
        REQUIRE(api.project_.info.markers.back().id == 1);
        REQUIRE(api.project_.info.markers.back().name == "Outro");
        REQUIRE(api.project_.info.markers.back().positionBeats == 64.0);
    }
    SECTION("an update that changes nothing records no step") {
        REQUIRE(run(service, "markers.update", object({{"id", 4}, {"name", "Chorus"}})).ok);
        REQUIRE(api.undo_.commands.empty());
        REQUIRE(service.currentRevision() == INITIAL_REVISION);
    }
    SECTION("update and delete refuse an unknown id") {
        REQUIRE(run(service, "markers.update", object({{"id", 9}, {"name", "X"}})).error.code ==
                ErrorCode::NotFound);
        REQUIRE(run(service, "markers.delete", object({{"id", 9}})).error.code ==
                ErrorCode::NotFound);
    }
    SECTION("delete removes one marker") {
        const auto response = run(service, "markers.delete", object({{"id", 4}}));
        REQUIRE(response.ok);
        REQUIRE(static_cast<int>(response.result["id"]) == 4);
        applyLast(api);
        REQUIRE(api.project_.info.markers.size() == 1);
        REQUIRE(api.project_.info.markers[0].name == "Intro");
    }
    SECTION("a batch can create a marker") {
        const auto steps = juce::Array<juce::var>{
            object({{"method", "markers.create"}, {"params", object({{"beat", 8.0}})}})};
        REQUIRE(run(service, "batch.apply", object({{"steps", steps}})).ok);
    }
}
