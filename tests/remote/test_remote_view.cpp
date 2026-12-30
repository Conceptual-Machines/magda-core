// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "AudioClipTestHelpers.hpp"
#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/daw/api/remote_mcp.hpp"
#include "magda/daw/api/remote_service.hpp"
#include "magda/daw/core/ViewModeController.hpp"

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

juce::Image solid(int width, int height) {
    juce::Image image(juce::Image::RGB, width, height, true, juce::SoftwareImageType());
    juce::Graphics(image).fillAll(juce::Colours::orange);
    return image;
}

juce::Image decoded(const juce::var& image) {
    juce::MemoryOutputStream bytes;
    REQUIRE(juce::Base64::convertFromBase64(bytes, image["data"].toString()));
    return juce::ImageFileFormat::loadFrom(bytes.getData(), bytes.getDataSize());
}

void installHooks(MockMagdaApi& api, TimelineImageRequest* seen = nullptr) {
    api.view_.setHooks(
        [seen](const TimelineImageRequest& request) {
            if (seen != nullptr)
                *seen = request;
            TimelineImage drawn;
            drawn.image = solid(64, 32);
            drawn.startBeat = request.startBeat;
            drawn.endBeat = request.endBeat.value_or(32.0);
            drawn.trackRows = 2;
            drawn.clipCount = 3;
            drawn.clipsWithoutWaveform = {7};
            return std::optional(drawn);
        },
        [](bool allWindows, int) {
            WindowCapture captured;
            captured.windows.push_back({"MAGDA", solid(40, 30)});
            if (allWindows)
                captured.uncapturedWindowNames.add("Minimised Editor");
            return std::optional(captured);
        });
}

}  // namespace

TEST_CASE("timeline.image counts bars across time signature changes (#3858)", "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    TimelineImageRequest seen;
    installHooks(api, &seen);
    api.project().setTimeSignatureChanges({{3, 7, 8}});
    RemoteApiService service(api);

    const auto response =
        run(service, "timeline.image", object({{"startBeat", 6.0}, {"endBeat", 12.0}}));
    REQUIRE(response.ok);
    CHECK(static_cast<int>(response.result["start"]["bar"]) == 2);
    CHECK(static_cast<int>(response.result["end"]["bar"]) == 4);
    CHECK(static_cast<double>(response.result["end"]["beatInBar"]) == 1.5);
}

TEST_CASE("timeline.image returns the drawn arrangement with its positions in bars (#3699)",
          "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    TimelineImageRequest seen;
    installHooks(api, &seen);
    RemoteApiService service(api);

    const auto response = run(service, "timeline.image",
                              object({{"startBeat", 6.0}, {"endBeat", 40.0}, {"width", 800}}));
    REQUIRE(response.ok);
    CHECK(seen.startBeat == 6.0);
    CHECK(seen.endBeat == 40.0);
    CHECK(seen.width == 800);

    const auto& result = response.result;
    CHECK(static_cast<double>(result["start"]["beat"]) == 6.0);
    CHECK(static_cast<int>(result["start"]["bar"]) == 2);
    CHECK(static_cast<double>(result["start"]["beatInBar"]) == 3.0);
    CHECK(static_cast<int>(result["end"]["bar"]) == 11);
    CHECK(static_cast<int>(result["trackRows"]) == 2);
    CHECK(static_cast<int>(result["clipCount"]) == 3);
    REQUIRE(result["clipsWithoutWaveform"].size() == 1);
    CHECK(static_cast<int>(result["clipsWithoutWaveform"][0]) == 7);
    CHECK(result["image"]["mimeType"].toString() == "image/png");
    const auto image = decoded(result["image"]);
    CHECK(image.getWidth() == 64);
    CHECK(image.getHeight() == 32);
    CHECK(validateJson(result, OperationRegistry::instance().find("timeline.image")->outputSchema)
              .empty());
}

TEST_CASE("timeline.image refuses an empty range", "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    installHooks(api);
    RemoteApiService service(api);

    const auto response =
        run(service, "timeline.image", object({{"startBeat", 8.0}, {"endBeat", 8.0}}));
    REQUIRE_FALSE(response.ok);
    CHECK(response.error.code == ErrorCode::ValidationFailed);
}

TEST_CASE("The image tools fail cleanly without the app's window", "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    RemoteApiService service(api);

    for (const char* name : {"timeline.image", "ui.screenshot"}) {
        const auto response = run(service, name, object({}));
        REQUIRE_FALSE(response.ok);
        CHECK(response.error.code == ErrorCode::Conflict);
    }
}

TEST_CASE("ui.screenshot returns each captured window as a JPEG", "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    installHooks(api);
    RemoteApiService service(api);

    const auto response = run(service, "ui.screenshot", object({{"windows", "all"}}));
    REQUIRE(response.ok);
    const auto& result = response.result;
    REQUIRE(result["images"].size() == 1);
    CHECK(result["images"][0]["mimeType"].toString() == "image/jpeg");
    CHECK(decoded(result["images"][0]).getWidth() == 40);
    CHECK(result["windowNames"][0].toString() == "MAGDA");
    CHECK(result["uncapturedWindowNames"][0].toString() == "Minimised Editor");
    CHECK(validateJson(result, OperationRegistry::instance().find("ui.screenshot")->outputSchema)
              .empty());
}

namespace {

/// An audio clip on beats 4 to 12, and a hook that draws any clip and keeps the request.
void addAudioClip(MockMagdaApi& api, ClipImageRequest& seen) {
    ClipInfo clip;
    clip.id = 7;
    clip.trackId = 1;
    clip.setPlacementBeats(4.0, 8.0);
    magda::test::giveAudioEvent(clip, "clip-image-test.wav", 4.0);
    api.clips_.clips.emplace(clip.id, clip);
    ClipInfo notes;
    notes.id = 8;
    notes.setMidiContent();
    notes.setPlacementBeats(0.0, 4.0);
    api.clips_.clips.emplace(notes.id, notes);
    api.view_.setClipImageHook([&seen](const ClipImageRequest& request) {
        seen = request;
        return std::optional(ClipImage{.image = solid(request.width, request.height),
                                       .pending = request.kind == ClipImageKind::Spectrogram});
    });
}

}  // namespace

TEST_CASE("A clip's waveform and spectrogram images cover the beats it plays (#3750)",
          "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    ClipImageRequest seen;
    addAudioClip(api, seen);
    RemoteApiService service(api);
    const auto& schema = OperationRegistry::instance().find("clips.waveformImage")->outputSchema;

    const auto whole = run(service, "clips.waveformImage", object({{"clipId", 7}}));
    REQUIRE(whole.ok);
    CHECK(seen.kind == ClipImageKind::Waveform);
    CHECK(seen.startBeat == 4.0);
    CHECK(seen.endBeat == 12.0);
    CHECK(static_cast<int>(whole.result["start"]["bar"]) == 2);
    CHECK(static_cast<int>(whole.result["end"]["bar"]) == 4);
    CHECK_FALSE(static_cast<bool>(whole.result["pending"]));
    CHECK(decoded(whole.result["image"]).getWidth() == 1200);
    CHECK(validateJson(whole.result, schema).empty());

    const auto part = run(service, "clips.spectrogramImage",
                          object({{"clipId", 7},
                                  {"startBeat", 6.0},
                                  {"endBeat", 20.0},
                                  {"width", 400},
                                  {"height", 100}}));
    REQUIRE(part.ok);
    CHECK(seen.kind == ClipImageKind::Spectrogram);
    CHECK(seen.startBeat == 6.0);
    CHECK(seen.endBeat == 12.0);
    CHECK(static_cast<bool>(part.result["pending"]));
    CHECK(decoded(part.result["image"]).getHeight() == 100);

    CHECK(run(service, "clips.waveformImage", object({{"clipId", 99}})).error.code ==
          ErrorCode::NotFound);
    CHECK(run(service, "clips.waveformImage", object({{"clipId", 8}})).error.code ==
          ErrorCode::ValidationFailed);
    CHECK(run(service, "clips.waveformImage", object({{"clipId", 7}, {"startBeat", 12.0}}))
              .error.code == ErrorCode::ValidationFailed);
    api.clips_.clips.at(7).loopEnabled = true;
    CHECK(run(service, "clips.waveformImage", object({{"clipId", 7}})).ok);
    CHECK(run(service, "clips.spectrogramImage", object({{"clipId", 7}})).error.code ==
          ErrorCode::Conflict);

    // A file that cannot be read fails; it would never stop being pending.
    api.view_.setClipImageHook([](const ClipImageRequest& request) {
        return std::optional(
            ClipImage{.image = solid(request.width, request.height), .unreadable = true});
    });
    CHECK(run(service, "clips.waveformImage", object({{"clipId", 7}})).error.code ==
          ErrorCode::InternalError);
}

TEST_CASE("The clip images fail cleanly without the app's window (#3750)", "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    ClipImageRequest seen;
    addAudioClip(api, seen);
    api.view_.setClipImageHook({});
    RemoteApiService service(api);
    for (const auto* name : {"clips.waveformImage", "clips.spectrogramImage"}) {
        const auto response = run(service, name, object({{"clipId", 7}}));
        REQUIRE_FALSE(response.ok);
        CHECK(response.error.code == ErrorCode::Conflict);
    }
}

TEST_CASE("MCP sends a result's image as image content, and its text without the bytes",
          "[remote][view][mcp]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    MockMagdaApi api;
    installHooks(api);
    RemoteApiService service(api);
    McpEndpoint endpoint{service, McpEndpoint::Options{}};

    McpEndpoint::Call call;
    call.method = "tools/call";
    call.params = object({{"name", "timeline.image"}, {"arguments", object({})}});
    call.clientId = "mcp-test";
    call.clientName = "mcp-test";
    call.scopes = allScopes();
    call.era = McpEra::Legacy;
    call.protocolVersion = "2025-11-25";
    call.idempotencyScope = "session-1";

    McpReply reply;
    endpoint.handle(call, [&](McpReply answer) { reply = std::move(answer); });
    REQUIRE_FALSE(reply.failed());
    REQUIRE_FALSE(static_cast<bool>(reply.result["isError"]));

    const auto& content = reply.result["content"];
    REQUIRE(content.size() == 2);
    CHECK(content[0]["type"].toString() == "text");
    CHECK_FALSE(content[0]["text"].toString().contains("iVBORw0KGgo"));  // a PNG's base64
    CHECK(content[1]["type"].toString() == "image");
    CHECK(content[1]["mimeType"].toString() == "image/png");
    CHECK(decoded(content[1]).getWidth() == 64);
    CHECK(reply.result["structuredContent"]["image"]["data"].toString() ==
          "(sent as MCP image content)");
}

namespace {

/// Leaves the view mode singleton as it found it.
struct ViewModeRestorer {
    ViewModeController& controller = ViewModeController::getInstance();
    ViewMode before = controller.getViewMode();
    ~ViewModeRestorer() {
        controller.setExclusive(ViewMode::Master, false);
        controller.setViewMode(before);
    }
};

}  // namespace

TEST_CASE("view.set switches the main window's view without a new revision", "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    ViewModeRestorer modes;
    modes.controller.setViewMode(ViewMode::Arrange);
    MockMagdaApi api;
    RemoteApiService service(api);
    const auto before = service.currentRevision();

    CHECK(run(service, "view.get", object({})).result["view"].toString() == "arrange");
    const auto response = run(service, "view.set", object({{"view", "session"}}));
    REQUIRE(response.ok);
    CHECK(response.result["view"].toString() == "session");
    CHECK(modes.controller.getViewMode() == ViewMode::Live);
    CHECK(service.currentRevision() == before);

    REQUIRE(run(service, "view.set", object({{"view", "mix"}})).ok);
    CHECK(run(service, "view.get", object({})).result["view"].toString() == "mix");
}

TEST_CASE("view.set leaves an exclusive mode alone", "[remote][view]") {
    const ScopedMessageThreadAssertionDisabler relaxation;
    ViewModeRestorer modes;
    modes.controller.setExclusive(ViewMode::Master, true);
    modes.controller.setViewMode(ViewMode::Master);
    MockMagdaApi api;
    RemoteApiService service(api);

    const auto refused = run(service, "view.set", object({{"view", "mix"}}));
    REQUIRE_FALSE(refused.ok);
    CHECK(refused.error.code == ErrorCode::Conflict);
    CHECK(run(service, "view.get", object({})).result["view"].toString() == "master");

    const auto invalid = run(service, "view.set", object({{"view", "master"}}));
    CHECK(invalid.error.code == ErrorCode::ValidationFailed);
}
