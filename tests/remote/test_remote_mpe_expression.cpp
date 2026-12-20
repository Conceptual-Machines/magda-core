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

juce::var point(double beat, const char* key, double value, double tension = 0.0) {
    return object({{"beat", beat}, {key, value}, {"tension", tension}});
}

Response run(RemoteApiService& service, const juce::String& name, const juce::var& input) {
    Response captured;
    service.dispatch(name, input, fullyGrantedContext(),
                     [&](Response response) { captured = std::move(response); });
    return captured;
}

juce::var expressiveNote(double lengthBeats, const juce::var& pitch) {
    return object({{"type", "note"},
                   {"note", 60},
                   {"velocity", 100},
                   {"beat", 0.0},
                   {"lengthBeats", lengthBeats},
                   {"pitchExpression", pitch},
                   {"timbreExpression", juce::Array<juce::var>{point(0.5, "value", 0.25, 1.0)}},
                   {"pressureExpression", juce::Array<juce::var>{point(0.0, "value", 1.0)}}});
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

TEST_CASE("MIDI event writes carry MPE lanes that reads return sorted (#3465)",
          "[remote][midi][mpe]") {
    Fixture fixture;
    RemoteApiService service(fixture.api);

    const juce::Array<juce::var> unsorted{point(1.0, "semitones", -2.0, 0.5),
                                          point(0.0, "semitones", 0.0)};
    const auto added =
        run(service, "clips.addMidiEvents",
            object({{"clipId", fixture.clipId},
                    {"events", juce::Array<juce::var>{expressiveNote(1.0, unsorted)}}}));
    REQUIRE(added.ok);

    const auto* clip = ClipManager::getInstance().getClip(fixture.clipId);
    REQUIRE(clip->midiNotes.size() == 1);
    const auto& note = clip->midiNotes.front();
    CHECK(note.pitchExpression ==
          std::vector<MidiPitchExpressionPoint>{{0.0, 0.0, 0.0}, {1.0, -2.0, 0.5}});
    CHECK(note.timbreExpression == std::vector<MidiNoteExpressionPoint>{{0.5, 0.25, 1.0}});
    CHECK(note.pressureExpression == std::vector<MidiNoteExpressionPoint>{{0.0, 1.0, 0.0}});

    const auto listed = run(service, "clips.listMidiEvents", object({{"clipId", fixture.clipId}}));
    REQUIRE(listed.ok);
    const auto event = listed.result[0];
    REQUIRE(event["pitchExpression"].size() == 2);
    CHECK(static_cast<double>(event["pitchExpression"][1]["beat"]) == 1.0);
    CHECK(static_cast<double>(event["pitchExpression"][1]["semitones"]) == -2.0);
    CHECK(static_cast<double>(event["pitchExpression"][1]["tension"]) == 0.5);
    CHECK(static_cast<double>(event["timbreExpression"][0]["value"]) == 0.25);
    CHECK(static_cast<double>(event["pressureExpression"][0]["value"]) == 1.0);

    const auto got = run(service, "clips.get", object({{"clipId", fixture.clipId}}));
    REQUIRE(got.ok);
    CHECK(got.result["midiEvents"][0]["pitchExpression"].size() == 2);

    // An update that omits the lanes keeps them; an empty array clears one.
    juce::var moved(event.getDynamicObject()->clone().release());
    moved.getDynamicObject()->setProperty("note", 62);
    moved.getDynamicObject()->removeProperty("pitchExpression");
    moved.getDynamicObject()->setProperty("pressureExpression", juce::Array<juce::var>{});
    const auto updated =
        run(service, "clips.updateMidiEvents",
            object({{"clipId", fixture.clipId}, {"events", juce::Array<juce::var>{moved}}}));
    REQUIRE(updated.ok);
    const auto& after = ClipManager::getInstance().getClip(fixture.clipId)->midiNotes.front();
    CHECK(after.noteNumber == 62);
    CHECK(after.pitchExpression.size() == 2);
    CHECK(after.timbreExpression.size() == 1);
    CHECK(after.pressureExpression.empty());
}

TEST_CASE("An MPE point outside its note is refused (#3465)", "[remote][midi][mpe]") {
    Fixture fixture;
    RemoteApiService service(fixture.api);

    const juce::Array<juce::var> pastTheEnd{point(0.0, "semitones", 0.0),
                                            point(1.5, "semitones", 3.0)};
    for (const auto* method : {"clips.addMidiEvents", "clips.replaceMidiEvents"}) {
        INFO(method);
        const auto refused =
            run(service, method,
                object({{"clipId", fixture.clipId},
                        {"events", juce::Array<juce::var>{expressiveNote(1.0, pastTheEnd)}}}));
        REQUIRE_FALSE(refused.ok);
        CHECK(refused.error.code == ErrorCode::ValidationFailed);
        CHECK(refused.error.message.contains("outside its note"));
    }
    CHECK(ClipManager::getInstance().getClip(fixture.clipId)->midiNotes.empty());

    const auto negative =
        run(service, "clips.addMidiEvents",
            object({{"clipId", fixture.clipId},
                    {"events", juce::Array<juce::var>{expressiveNote(
                                   1.0, juce::Array<juce::var>{point(-0.5, "semitones", 0.0)})}}}));
    REQUIRE_FALSE(negative.ok);
    CHECK(negative.error.code == ErrorCode::ValidationFailed);
}
