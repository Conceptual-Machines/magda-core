// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "MockMagdaApi.hpp"
#include "magda/daw/api/remote_change_preview.hpp"

using namespace magda;
using namespace magda::remote;
using Kind = ChangeLine::Kind;
using magda::test::MockMagdaApi;

namespace {

/** @brief Steps as JSON, with %T for the track's id and %C for the clip's. */
struct Project {
    MockMagdaApi api;
    TrackId drums = api.tracks_.createTrack("Drums", TrackType::Media);
    ClipId clip = api.clips_.createMidiClipBeats(drums, 4.0, 8.0, ClipView::Arrangement);

    ChangePreview preview(juce::String steps) {
        steps = steps.replace("%T", juce::String(drums)).replace("%C", juce::String(clip));
        return previewSteps(api, juce::JSON::parse(steps));
    }
};

}  // namespace

TEST_CASE("A new track, its clip and a level change are three lines", "[remote][preview]") {
    Project project;
    const auto preview = project.preview(R"([
        {"method":"tracks.create","params":{"name":"Bass","type":"audio"}},
        {"method":"clips.createMidi","params":{"lengthBeats":16,
            "placement":{"view":"arrangement","trackId":{"$ref":"0.id"},"startBeat":0}}},
        {"method":"clips.addMidiEvents","params":{"clipId":{"$ref":"1.id"},"events":[
            {"type":"note","note":33,"velocity":100,"beat":0,"lengthBeats":1},
            {"type":"note","note":40,"velocity":90,"beat":4,"lengthBeats":1}]}},
        {"method":"tracks.update","params":{"trackId":%T,"volumeDb":-3}}])");

    REQUIRE(preview.applies());
    REQUIRE(preview.lines.size() == 3);
    CHECK(preview.lines[0].kind == Kind::Added);
    CHECK(preview.lines[0].text.contains("**Bass**"));
    CHECK(preview.lines[1].kind == Kind::Added);
    REQUIRE(preview.lines[1].notes.size() == 2);
    CHECK(preview.lines[1].lengthBeats == Catch::Approx(16.0));
    CHECK(preview.lines[2].kind == Kind::Changed);
    CHECK(preview.lines[2].before == "0.0 dB");
    CHECK(preview.lines[2].after == juce::String::fromUTF8("\xe2\x88\x92") + "3.0 dB");
}

TEST_CASE("Two writes to one value are one line from the old value to the last",
          "[remote][preview]") {
    Project project;
    const auto preview = project.preview(R"([
        {"method":"tracks.update","params":{"trackId":%T,"volumeDb":-3}},
        {"method":"tracks.update","params":{"trackId":%T,"volumeDb":-6}}])");
    REQUIRE(preview.lines.size() == 1);
    CHECK(preview.lines[0].before == "0.0 dB");
    CHECK(preview.lines[0].after.contains("6.0 dB"));
}

TEST_CASE("The card reads the project as it is now", "[remote][preview]") {
    Project project;
    const auto* steps = R"([{"method":"tracks.update","params":{"trackId":%T,"name":"Kit"}}])";
    CHECK(project.preview(steps).lines.at(0).before == "Drums");

    project.api.tracks_.getTrack(project.drums)->name = "Loud drums";
    CHECK(project.preview(steps).lines.at(0).before == "Loud drums");

    CHECK_FALSE(project
                    .preview(R"([{"method":"tracks.update",
                                     "params":{"trackId":777,"name":"Kit"}}])")
                    .applies());
    CHECK_FALSE(
        project.preview(R"([{"method":"clips.transpose","params":{"clipId":777,"semitones":12}}])")
            .applies());
}

TEST_CASE("An edit with no old and new value is described", "[remote][preview]") {
    Project project;
    const auto preview =
        project.preview(R"([{"method":"clips.quantize","params":{"clipId":%C,"gridBeats":0.25}}])");
    REQUIRE(preview.lines.size() == 1);
    CHECK(preview.lines[0].kind == Kind::Described);
    CHECK(preview.lines[0].text.isNotEmpty());
}

TEST_CASE("A new object placed by something that isn't there does not apply", "[remote][preview]") {
    Project project;
    CHECK_FALSE(project
                    .preview(R"([{"method":"tracks.create",
                                  "params":{"name":"Bass","type":"audio","afterTrackId":777}}])")
                    .applies());
    CHECK_FALSE(project
                    .preview(R"([{"method":"clips.createMidi","params":{"lengthBeats":4,
                                  "placement":{"view":"session","trackId":%T,"sceneId":777}}}])")
                    .applies());
}
