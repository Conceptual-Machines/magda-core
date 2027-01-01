// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <functional>
#include <vector>

#include "MockMagdaApi.hpp"
#include "RemoteTestScopes.hpp"
#include "magda/agents/agent_tool_bridge.hpp"
#include "magda/daw/api/remote_service.hpp"

using namespace magda;
using namespace magda::agent;
using namespace llm::agents;
using llm::CancellationToken;
using magda::test::MockMagdaApi;

namespace {

/// The bridge reads live model state through the service, which asserts the
/// message thread; the Catch2 runner has none, the same accommodation the
/// remote service tests make.
struct MessageThreadRelaxation {
    remote::ScopedMessageThreadAssertionDisabler disabler;
};

juce::var object(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    auto* result = new juce::DynamicObject();
    for (const auto& [key, value] : fields)
        result->setProperty(key, value);
    return result;
}

llm::ToolCall toolCall(juce::String id, juce::String name, juce::var arguments) {
    llm::ToolCall call;
    call.id = std::move(id);
    call.name = std::move(name);
    call.arguments = std::move(arguments);
    return call;
}

ToolCallRequest requestFor(juce::String id, juce::String name, juce::var arguments) {
    return {.call = toolCall(std::move(id), std::move(name), std::move(arguments)),
            .deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5)};
}

class ScriptedModel final : public Model {
  public:
    std::function<ModelReply(const ModelRequest&)> handler;

    ModelResult generate(const ModelRequest& request, const CancellationToken&) override {
        return handler(request);
    }
};

}  // namespace

// ===========================================================================
// Surface tool sets
// ===========================================================================

TEST_CASE("Every surface allowlist resolves completely against the registry",
          "[agent-bridge][surfaces]") {
    // The production form of `invalidSurfaceTools`: a surface naming an
    // operation the registry does not carry would hand its model a tool
    // nothing can execute, and this is where that becomes a red build instead
    // of a runtime log line.
    for (const auto& surface : registeredAgentSurfaces()) {
        INFO("surface: " << surface.name);
        REQUIRE(agentToolsForSurface(surface).size() == surface.toolAllowlist.size());
    }

    std::vector<std::string> operationNames;
    for (const auto& operation : remote::OperationRegistry::instance().operations())
        operationNames.push_back(operation.name.toStdString());
    REQUIRE(invalidSurfaceTools(operationNames).empty());
}

TEST_CASE("Tool definitions carry the registry's contract", "[agent-bridge][surfaces]") {
    const auto tools = agentToolsForSurface(agentSurface(AgentSurfaceId::Arrangement));

    const auto find = [&](const char* name) -> const Tool* {
        for (const auto& tool : tools)
            if (tool.definition.name == name)
                return &tool;
        return nullptr;
    };

    const auto* list = find("tracks.list");
    REQUIRE(list != nullptr);
    REQUIRE(list->access == ToolAccess::Read);
    REQUIRE(list->definition.description.isNotEmpty());

    const auto* create = find("tracks.create");
    REQUIRE(create != nullptr);
    REQUIRE(create->access == ToolAccess::Mutation);
    // The model sees the same input schema an MCP client is validated against.
    REQUIRE(create->definition.inputSchema["properties"]["name"].isObject());

    AgentSurface controlSurface;
    controlSurface.toolAllowlist = {"jobs.cancel"};
    const auto controls = agentToolsForSurface(controlSurface);
    REQUIRE(controls.size() == 1);
    CHECK(controls.front().access == ToolAccess::Mutation);
}

TEST_CASE("A surface is granted only the scopes its allowlist needs", "[agent-bridge][surfaces]") {
    const auto pianoRoll = agentScopesForSurface(agentSurface(AgentSurfaceId::PianoRoll));
    REQUIRE(pianoRoll.has(remote::Scope::Read));
    REQUIRE(pianoRoll.has(remote::Scope::Edit));
    REQUIRE_FALSE(pianoRoll.has(remote::Scope::Session));
    REQUIRE_FALSE(pianoRoll.has(remote::Scope::Transport));
    REQUIRE_FALSE(pianoRoll.has(remote::Scope::HardwareMidi));

    const auto session = agentScopesForSurface(agentSurface(AgentSurfaceId::Session));
    REQUIRE(session.has(remote::Scope::Session));
    REQUIRE(session.has(remote::Scope::Transport));
    REQUIRE_FALSE(session.has(remote::Scope::HardwareMidi));
}

// ===========================================================================
// RemoteAgentToolExecutor
// ===========================================================================

TEST_CASE("The executor runs an allowlisted read through the service", "[agent-bridge][executor]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    api.tracks_.createTrack("Drums", TrackType::Media);
    remote::RemoteApiService service(api);
    RemoteAgentToolExecutor executor(service, agentSurface(AgentSurfaceId::Arrangement));

    const auto result = executor.execute(requestFor("call-1", "tracks.list", object({})), {});

    REQUIRE(result.result.has_value());
    REQUIRE(result.revision == remote::INITIAL_REVISION);
    const auto* items = result.result->getArray();
    REQUIRE(items != nullptr);
    REQUIRE(items->size() == 1);
}

TEST_CASE("The executor's write mutates and reports the new revision", "[agent-bridge][executor]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    remote::RemoteApiService service(api);
    RemoteAgentToolExecutor executor(service, agentSurface(AgentSurfaceId::Arrangement));

    const auto result =
        executor.execute(requestFor("call-1", "project.setTempo", object({{"tempo", 132.0}})), {});

    REQUIRE(result.result.has_value());
    REQUIRE(result.revision == remote::INITIAL_REVISION + 1);
    REQUIRE(api.project_.info.tempo == 132.0);
}

TEST_CASE("A reused tool-call id in a later run is not answered from cache",
          "[agent-bridge][executor]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    remote::RemoteApiService service(api);
    const auto& surface = agentSurface(AgentSurfaceId::Arrangement);

    // Providers number tool calls per response, so two runs both open with
    // "call_0". The service caches writes by clientId + requestId, and the
    // surface's clientId never changes - only the executor's per-run namespace
    // keeps the second write from replaying the first one's cached response.
    RemoteAgentToolExecutor firstRun(service, surface);
    const auto first =
        firstRun.execute(requestFor("call_0", "project.setTempo", object({{"tempo", 120.0}})), {});
    REQUIRE(first.result.has_value());
    REQUIRE(api.project_.info.tempo == 120.0);

    RemoteAgentToolExecutor secondRun(service, surface);
    const auto second =
        secondRun.execute(requestFor("call_0", "project.setTempo", object({{"tempo", 132.0}})), {});
    REQUIRE(second.result.has_value());
    REQUIRE(api.project_.info.tempo == 132.0);
    REQUIRE(second.revision == remote::INITIAL_REVISION + 2);
}

TEST_CASE("The executor refuses a call outside the surface allowlist", "[agent-bridge][executor]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    remote::RemoteApiService service(api);
    // The piano-roll surface carries no device operations at all.
    RemoteAgentToolExecutor executor(service, agentSurface(AgentSurfaceId::PianoRoll));

    const auto result =
        executor.execute(requestFor("call-1", "devices.setParameter", object({})), {});

    REQUIRE_FALSE(result.result.has_value());
    REQUIRE(result.result.error().code == "tool_not_allowed");
    REQUIRE(service.currentRevision() == remote::INITIAL_REVISION);
}

TEST_CASE("A service refusal comes back as the dispatcher's error code",
          "[agent-bridge][executor]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    remote::RemoteApiService service(api);
    RemoteAgentToolExecutor executor(service, agentSurface(AgentSurfaceId::Arrangement));

    const auto result =
        executor.execute(requestFor("call-1", "tracks.get", object({{"trackId", 9999}})), {});

    REQUIRE_FALSE(result.result.has_value());
    REQUIRE(result.result.error().code == "not_found");
    // Failures still report the current revision; anything older reads to the
    // runtime as a broken executor.
    REQUIRE(result.revision == service.currentRevision());
}

// ===========================================================================
// The loop end to end: runtime + bridge + service
// ===========================================================================

TEST_CASE("An agent run reads, writes, and completes through the service",
          "[agent-bridge][runtime]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    remote::RemoteApiService service(api);
    const auto& surface = agentSurface(AgentSurfaceId::Arrangement);
    RemoteAgentToolExecutor executor(service, surface);

    ScriptedModel model;
    int step = 0;
    model.handler = [&](const ModelRequest&) -> ModelReply {
        ++step;
        if (step == 1)
            return {.toolCalls = {toolCall("c1", "project.setTempo", object({{"tempo", 132.0}}))}};
        return {.text = "Tempo set to 132."};
    };

    AgentDefinition definition{.id = "console-arrangement",
                               .systemPrompt = "Act via tools.",
                               .tools = agentToolsForSurface(surface)};
    definition.budget.maxSteps = 4;

    AgentRuntime runtime(model, executor);
    const auto result = runtime.run(definition, {.userMessage = "set the tempo to 132"});

    REQUIRE(result.completed());
    REQUIRE(result.finalText == "Tempo set to 132.");
    REQUIRE(result.mutations == 1);
    REQUIRE(result.revision == remote::INITIAL_REVISION + 1);
    REQUIRE(api.project_.info.tempo == 132.0);
}

TEST_CASE("A model calling past its definition is refused without touching the service",
          "[agent-bridge][runtime]") {
    const MessageThreadRelaxation relaxation;
    MockMagdaApi api;
    remote::RemoteApiService service(api);
    const auto& surface = agentSurface(AgentSurfaceId::PianoRoll);
    RemoteAgentToolExecutor executor(service, surface);

    ScriptedModel model;
    int step = 0;
    model.handler = [&](const ModelRequest& request) -> ModelReply {
        ++step;
        if (step == 1)
            return {.toolCalls = {toolCall("c1", "devices.setParameter", object({}))}};
        // The refusal reaches the model as a tool error it can read.
        const auto& last = request.conversation.messages.back();
        REQUIRE(last.toolResults.size() == 1);
        REQUIRE(last.toolResults[0].isError);
        REQUIRE(last.toolResults[0].content.toString().startsWith("tool_not_allowed"));
        return {.text = "That tool is not available here."};
    };

    AgentDefinition definition{.id = "console-piano-roll",
                               .systemPrompt = "Act via tools.",
                               .tools = agentToolsForSurface(surface)};
    definition.budget.maxSteps = 4;

    AgentRuntime runtime(model, executor);
    const auto result = runtime.run(definition, {.userMessage = "tweak the filter"});

    REQUIRE(result.completed());
    REQUIRE(api.devices_.parameterWrites.empty());
    REQUIRE(service.currentRevision() == remote::INITIAL_REVISION);
}
