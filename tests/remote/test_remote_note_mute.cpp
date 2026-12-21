// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "RemoteTestScopes.hpp"
#include "magda/daw/api/magda_api_live.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/ClipManager.hpp"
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
    ClipId clipId = INVALID_CLIP_ID;

    Fixture() {
        resetState();
        const auto track = TrackManager::getInstance().createTrack("Keys", TrackType::Media);
        clipId = api.clips().createMidiClipBeats(track, 0.0, 4.0);
    }
    ~Fixture() {
        resetState();
    }
};

}  // namespace

TEST_CASE("Note mute survives a read and replace through the Remote API (#3771)",
          "[remote][midi][3771]") {
    Fixture fixture;
    RemoteApiService service(fixture.api);

    const auto added = run(service, "clips.addMidiEvents",
                           object({{"clipId", fixture.clipId},
                                   {"events", juce::Array<juce::var>{object({{"type", "note"},
                                                                             {"note", 60},
                                                                             {"velocity", 100},
                                                                             {"beat", 0.0},
                                                                             {"lengthBeats", 1.0},
                                                                             {"muted", true}})}}}));
    REQUIRE(added.ok);
    REQUIRE(ClipManager::getInstance().getClip(fixture.clipId)->midiNotes.front().muted);

    const auto listed = run(service, "clips.listMidiEvents", object({{"clipId", fixture.clipId}}));
    REQUIRE(listed.ok);
    CHECK(static_cast<bool>(listed.result[0]["muted"]));

    juce::var moved(listed.result[0].getDynamicObject()->clone().release());
    moved.getDynamicObject()->setProperty("note", 62);
    moved.getDynamicObject()->removeProperty("muted");
    REQUIRE(run(service, "clips.updateMidiEvents",
                object({{"clipId", fixture.clipId}, {"events", juce::Array<juce::var>{moved}}}))
                .ok);
    CHECK(ClipManager::getInstance().getClip(fixture.clipId)->midiNotes.front().muted);

    juce::var replacement(listed.result[0].getDynamicObject()->clone().release());
    replacement.getDynamicObject()->removeProperty("id");
    REQUIRE(
        run(service, "clips.replaceMidiEvents",
            object({{"clipId", fixture.clipId}, {"events", juce::Array<juce::var>{replacement}}}))
            .ok);
    CHECK(ClipManager::getInstance().getClip(fixture.clipId)->midiNotes.front().muted);
}
