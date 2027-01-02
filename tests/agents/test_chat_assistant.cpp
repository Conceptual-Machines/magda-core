// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <functional>
#include <vector>

#include "MockMagdaApi.hpp"
#include "magda/agents/agent_tool_bridge.hpp"
#include "magda/agents/chat_assistant.hpp"
#include "magda/daw/api/remote_service.hpp"

using namespace magda;
using namespace magda::agent;
using namespace llm::agents;
using llm::CancellationToken;
using magda::test::MockMagdaApi;

namespace {

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

juce::var array(std::initializer_list<juce::var> items) {
    return juce::Array<juce::var>(items);
}

llm::ToolCall toolCall(const juce::String& name, juce::var arguments) {
    llm::ToolCall call;
    call.id = "call-" + name;
    call.name = name;
    call.arguments = std::move(arguments);
    return call;
}

bool sends(const ChatToolset& toolset, const juce::String& name) {
    return std::ranges::any_of(toolset.sent(),
                               [&](const Tool& tool) { return tool.definition.name == name; });
}

/** @brief The chat's run over a mock project, with a model that follows a script. */
struct Chat {
    remote::ScopedMessageThreadAssertionDisabler disabler;
    MockMagdaApi api;
    remote::RemoteApiService service{api};
    ChatToolset toolset;
    RemoteAgentToolExecutor remote;
    ChatEditCollector collector;
    remote::RequestContext client;

    explicit Chat(AgentSurfaceId surface = AgentSurfaceId::Arrangement, bool onlySurface = false)
        : toolset(surface, onlySurface),
          remote(service, "chat", toolset.operations()),
          collector(remote, toolset,
                    [this](const juce::var& steps) { return service.checkEdits(steps, client); }) {
        client.clientId = "agent:chat";
        client.scopes = agentScopesForOperations(toolset.operations());
    }

    ToolOutcome call(const juce::String& name, juce::var arguments) {
        return collector.execute(
            {.call = toolCall(name, std::move(arguments)),
             .deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5)},
            {});
    }
};

class ScriptedModel final : public Model {
  public:
    std::vector<ModelReply> replies;
    std::vector<ModelRequest> requests;

    ModelResult generate(const ModelRequest& request, const CancellationToken&) override {
        requests.push_back(request);
        return replies.at(requests.size() - 1);
    }
};

void checkPlain(const juce::var& schema) {
    for (const auto* keyword : {"oneOf", "anyOf", "allOf", "const", "$ref"})
        CHECK_FALSE(schema.hasProperty(keyword));
    CHECK(schema["type"].isString());
    if (const auto* properties = schema["properties"].getDynamicObject())
        for (const auto& [name, property] : properties->getProperties())
            checkPlain(property);
    if (schema["items"].isObject())
        checkPlain(schema["items"]);
}

}  // namespace

TEST_CASE("A chat request carries the tools of one view, and the rest on request",
          "[agents][chat]") {
    for (const auto& surface : registeredAgentSurfaces()) {
        INFO(surface.name);
        const ChatToolset toolset(surface.id, false);
        for (const auto* name : {"tracks.list", "tracks.update", "clips.addMidiEvents",
                                 "devices.catalog", "load_tools"})
            CHECK(sends(toolset, name));

        int characters = 0;
        for (const auto& tool : toolset.sent()) {
            checkPlain(tool.definition.inputSchema);
            characters += tool.definition.name.length() + tool.definition.description.length() +
                          juce::JSON::toString(tool.definition.inputSchema, true).length();
        }
        INFO(characters);
        // All the tools of every view are about 68,000 characters.
        CHECK(characters < (surface.id == AgentSurfaceId::DevicePanel ? 32000 : 16000));
    }

    ChatToolset toolset(AgentSurfaceId::Arrangement, false);
    CHECK_FALSE(sends(toolset, "sidechains.set"));
    CHECK(toolset.load("mixer").has_value());
    CHECK(sends(toolset, "sidechains.set"));
    CHECK_FALSE(toolset.load("kitchen").has_value());
}

TEST_CASE("/agent limits the chat to one surface's edits", "[agents][chat]") {
    ChatToolset toolset(AgentSurfaceId::PianoRoll, true);
    CHECK(sends(toolset, "clips.addMidiEvents"));
    CHECK(sends(toolset, "tracks.list"));
    CHECK_FALSE(sends(toolset, "load_tools"));
    CHECK_FALSE(toolset.load("mixer").has_value());
    const auto operations = toolset.operations();
    CHECK_FALSE(std::ranges::contains(operations, "tracks.create"));
    CHECK_FALSE(std::ranges::contains(operations, "sidechains.set"));
}

TEST_CASE("A simplified schema merges the options of a union", "[agents][chat]") {
    const auto schema = juce::JSON::parse(R"({"oneOf":[
        {"type":"object","required":["kind","beat"],
         "properties":{"kind":{"const":"note"},"beat":{"type":"number"},"pitch":{"type":"integer"}}},
        {"type":"object","required":["kind","beat"],
         "properties":{"kind":{"const":"bend"},"beat":{"type":"number"},
                       "value":{"type":["integer","null"]}}}]})");
    const auto plain = simplifiedToolSchema(schema);
    checkPlain(plain);
    CHECK(juce::JSON::toString(plain["properties"]["kind"]["enum"], true) == R"(["note", "bend"])");
    CHECK(plain["properties"]["value"]["type"] == juce::var("integer"));
    CHECK(plain["required"].size() == 2);

    const auto uneven = simplifiedToolSchema(juce::JSON::parse(R"({"oneOf":[
        {"type":"object","required":["kind","pitch"],
         "properties":{"kind":{"const":"note"},"pitch":{"type":"integer"}}},
        {"type":"object","required":["kind","value"],
         "properties":{"kind":{"const":"bend"},"value":{"type":"integer"}}}]})"));
    CHECK(uneven["description"] == juce::var("Needs, for note: pitch; for bend: value"));
}

TEST_CASE("The chat collects edits and leaves the project as it is", "[agents][chat]") {
    Chat chat;
    const auto drums = chat.api.tracks_.createTrack("Drums", TrackType::Media);

    const auto track = chat.call("tracks.create", object({{"name", "Bass"}, {"type", "audio"}}));
    REQUIRE(track.result.has_value());
    const auto clip = chat.call("clips.createMidi",
                                object({{"lengthBeats", 16.0},
                                        {"placement", object({{"view", "arrangement"},
                                                              {"trackId", (*track.result)["id"]},
                                                              {"startBeat", 0.0}})}}));
    REQUIRE(clip.result.has_value());
    REQUIRE(chat.call("tracks.update", object({{"trackId", drums}, {"volumeDb", -3.0}}))
                .result.has_value());

    CHECK(chat.api.tracks_.getTracks().size() == 1);
    CHECK(chat.service.currentRevision() == remote::INITIAL_REVISION);
    REQUIRE(chat.collector.steps().size() == 3);
    // The new track's stand-in id became a reference to the step that makes it.
    CHECK(chat.collector.steps()[1]["params"]["placement"]["trackId"]["$ref"] == juce::var("0.id"));

    SECTION("a read can't name an object that isn't there yet") {
        const auto read = chat.call("tracks.get", object({{"trackId", (*track.result)["id"]}}));
        REQUIRE_FALSE(read.result.has_value());
        CHECK(read.result.error().code == "not_applied_yet");
    }
    SECTION("a read names the edits it does not show") {
        const auto read = chat.call("tracks.list", object({}));
        REQUIRE(read.result.has_value());
        const auto waiting = (*read.result)["alreadyOnCard"].toString();
        CHECK(waiting.contains("tracks.create \"Bass\", id " + (*track.result)["id"].toString()));
        CHECK(waiting.contains("clips.createMidi, id " + (*clip.result)["id"].toString()));
    }
    SECTION("a refusal names the field that is wrong") {
        const auto refused =
            chat.call("tracks.update", object({{"trackId", drums}, {"volumeDb", "loud"}}));
        REQUIRE_FALSE(refused.result.has_value());
        CHECK(refused.result.error().message.contains("volumeDb"));
    }
    SECTION("an edit that can't apply is refused and not kept") {
        CHECK_FALSE(chat.call("tracks.update", object({{"trackId", 9999}, {"muted", true}}))
                        .result.has_value());
        CHECK_FALSE(chat.call("tracks.update", object({{"trackId", drums}, {"volumeDb", "loud"}}))
                        .result.has_value());
        CHECK(chat.collector.steps().size() == 3);
    }
}

TEST_CASE("Playback, selection and views need no card", "[agents][chat]") {
    for (const auto* name : {"tracks.list", "transport.play", "transport.stop", "selection.set",
                             "session.launchClip", "devices.openEditor"}) {
        INFO(name);
        CHECK(ChatEditCollector::runsAtOnce(name));
    }
    for (const auto* name : {"tracks.update", "clips.addMidiEvents", "sidechains.set",
                             "project.setTempo", "automation.setPoints"}) {
        INFO(name);
        CHECK_FALSE(ChatEditCollector::runsAtOnce(name));
    }
}

TEST_CASE("A question is answered without an edit", "[agents][chat]") {
    Chat chat;
    chat.api.tracks_.createTrack("Bass", TrackType::Media);
    ScriptedModel script;
    script.replies.push_back({.toolCalls = {toolCall("tracks.list", object({}))}});
    script.replies.push_back({.text = "A macro is one knob that moves several parameters."});

    const ChatContext context{.surface = AgentSurfaceId::Arrangement};
    ChatToolsModel model(script, chat.toolset);
    AgentRuntime runtime(model, chat.collector, {});
    RunInput input;
    input.userMessage = "What is a macro?";
    const auto result =
        runtime.run(chatDefinition(context, chat.toolset, false), input, CancellationToken());

    CHECK(result.completed());
    CHECK(result.finalText == "A macro is one knob that moves several parameters.");
    CHECK(chatStopMessage(result, false).isEmpty());
    CHECK(chat.collector.steps().isEmpty());
    CHECK(chat.service.currentRevision() == remote::INITIAL_REVISION);
    CHECK(script.requests[0].tools.size() == chat.toolset.sent().size());
}

TEST_CASE("The chat learns how sidechains work here and sets one up on the card",
          "[agents][chat][sidechain]") {
    Chat chat;
    const auto kick = chat.api.tracks_.createTrack("Kick", TrackType::Media);
    const auto bass = chat.api.tracks_.createTrack("Bass", TrackType::Media);
    chat.api.devices_.catalog.push_back({.catalogId = "magda_compressor", .name = "Compressor"});

    const auto loaded = chat.call("load_tools", object({{"area", "mixer"}}));
    REQUIRE(loaded.result.has_value());
    const auto notes = juce::JSON::toString((*loaded.result)["notes"], true);
    for (const auto* way : {"Gain Envelope", "Compressor", "installed plug-in"})
        CHECK(notes.contains(way));

    const auto added =
        chat.call("devices.add", object({{"catalogId", "magda_compressor"}, {"trackId", bass}}));
    REQUIRE(added.result.has_value());
    const auto keyed =
        chat.call("sidechains.set", object({{"ownerPath", (*added.result)["devicePath"]},
                                            {"sourceEndpointId", "track:" + juce::String(kick)},
                                            {"type", "audio"}}));
    INFO((keyed.result ? juce::String() : keyed.result.error().message));
    REQUIRE(keyed.result.has_value());

    const auto preview = chat.service.previewProposal(chat.collector.steps());
    REQUIRE(preview.applies());
    REQUIRE(preview.lines.size() == 2);
    CHECK(preview.lines[1].text.contains("**Compressor**"));
    CHECK(preview.lines[1].after.contains("Kick"));
    CHECK(preview.lines[1].after.contains("audio"));
}

TEST_CASE("The prompt asks for options where there are several ways", "[agents][chat]") {
    const ChatContext context{.surface = AgentSurfaceId::Mixer, .selection = "track 3 \"Bass\""};
    const auto prompt = chatSystemPrompt(context);
    CHECK(prompt.contains("recommend one"));
    CHECK(prompt.contains("track 3 \"Bass\""));
    CHECK(prompt.contains("work on that one, whatever is selected"));
    CHECK_FALSE(prompt.contains("## Drum kit of the selected track"));
}

TEST_CASE("A stopped run says why", "[agents][chat]") {
    RunResult result;
    result.reason = TerminalReason::StepLimit;
    CHECK(chatStopMessage(result, false).isNotEmpty());
    result.reason = TerminalReason::ModelError;
    result.detail = "registry.ollama.ai/library/gemma:2b does not support tools";
    const auto message = chatStopMessage(result, true);
    CHECK(message.isNotEmpty());
    CHECK_FALSE(message.contains("gemma"));
}
