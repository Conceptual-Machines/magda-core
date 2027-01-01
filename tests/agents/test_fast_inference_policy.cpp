// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <stdexcept>
#include <utility>

#include "magda/agents/fast_inference_policy.hpp"

namespace {

using namespace magda::agent;
using namespace llm::agents;
using llm::CancellationToken;

juce::var object(std::initializer_list<std::pair<juce::Identifier, juce::var>> properties) {
    auto* value = new juce::DynamicObject();
    for (const auto& [name, property] : properties)
        value->setProperty(name, property);
    return value;
}

AgentDefinition agentWith(std::initializer_list<const char*> mutations) {
    AgentDefinition agent{.id = "arrangement", .systemPrompt = "Use tools and finish."};
    for (const auto* name : mutations)
        agent.tools.push_back({{name, "write", object({})}, ToolAccess::Mutation});
    return agent;
}

struct FakeModel final : Model {
    std::function<ModelResult(const ModelRequest&)> handler = [](const ModelRequest&) {
        return ModelReply{.text = "General result"};
    };
    std::vector<ModelRequest> requests;

    ModelResult generate(const ModelRequest& request, const CancellationToken&) override {
        requests.push_back(request);
        return handler(request);
    }
};

struct FakeExecutor final : ToolExecutor {
    std::vector<ToolCallRequest> requests;

    ToolOutcome execute(const ToolCallRequest& request, const CancellationToken&) override {
        requests.push_back(request);
        return {.result = object({}), .revision = request.revision.value_or(0) + 1};
    }
};

struct FakePolicy final : FastInferencePolicy {
    std::function<FastInferenceResult()> handler;
    std::vector<FastInferenceRequest> requests;

    FastInferenceResult evaluate(const FastInferenceRequest& request,
                                 const CancellationToken&) override {
        requests.push_back(request);
        return handler();
    }
};

FastInferenceResult directPlanFor(const char* operation, float confidence,
                                  juce::var arguments = {}) {
    return {.decision = FastInferenceDecision::DirectPlan,
            .confidence = 0.98f,
            .operations = {{.operationId = operation,
                            .arguments = std::move(arguments),
                            .confidence = confidence}}};
}

}  // namespace

TEST_CASE("Fast inference can narrow the agent's tools", "[fast-inference]") {
    FakeModel model;
    FakeExecutor executor;
    FakePolicy policy;
    policy.handler = [] {
        return FastInferenceResult{
            .decision = FastInferenceDecision::NarrowAgentTools,
            .confidence = 0.91f,
            .operations = {{.operationId = "clip.move", .confidence = 0.40f},
                           {.operationId = "track.gain.set", .confidence = 0.96f},
                           {.operationId = "not.available", .confidence = 1.0f}}};
    };
    FastInferenceTrace trace;
    const auto opening = fastInferenceOpening(
        policy, {.enabled = true, .maxNarrowedTools = 1, .minimumNarrowingConfidence = 0.5f},
        object({{"selectedEntityType", "track"}}), trace);

    const auto result = AgentRuntime(model, executor, {.open = opening})
                            .run(agentWith({"track.mute.set", "track.gain.set", "clip.move"}),
                                 {.userMessage = "Turn down the bass"});

    REQUIRE(result.completed());
    REQUIRE(policy.requests.size() == 1);
    CHECK(policy.requests[0].userMessage == "Turn down the bass");
    CHECK(policy.requests[0].agentId == "arrangement");
    CHECK(policy.requests[0].contextFeatures["selectedEntityType"].toString() == "track");
    CHECK(policy.requests[0].availableOperations ==
          std::vector<juce::String>{"track.mute.set", "track.gain.set", "clip.move"});
    REQUIRE(model.requests.size() == 1);
    REQUIRE(model.requests[0].tools.size() == 1);
    CHECK(model.requests[0].tools[0].definition.name == "track.gain.set");
    CHECK(trace.evaluated);
    CHECK(trace.predictedDecision == FastInferenceDecision::NarrowAgentTools);
    CHECK(trace.appliedDecision == FastInferenceDecision::NarrowAgentTools);
    CHECK(trace.selectedTools == std::vector<juce::String>{"track.gain.set"});
}

TEST_CASE("A calibrated direct plan runs without the model, through approval", "[fast-inference]") {
    FakeModel model;
    FakeExecutor executor;
    FakePolicy policy;
    policy.handler = [] {
        return directPlanFor("track.mute.set", 0.97f, object({{"trackId", 7}, {"muted", true}}));
    };
    FastInferenceTrace trace;
    int approvals = 0;
    const Hooks hooks{
        .approve =
            [&](const ApprovalRequest& request) {
                ++approvals;
                CHECK(request.call.name == "track.mute.set");
                CHECK(request.revision == 22);
                return ApprovalDecision{};
            },
        .open = fastInferenceOpening(
            policy,
            {.enabled = true, .directPlanConfidenceByOperation = {{"track.mute.set", 0.95f}}}, {},
            trace)};

    const auto result =
        AgentRuntime(model, executor, hooks)
            .run(agentWith({"track.mute.set"}), {.userMessage = "Mute the bass", .revision = 22});

    REQUIRE(result.completed());
    CHECK(result.finalText == "OK");
    CHECK(result.revision == 23);
    CHECK(result.mutations == 1);
    CHECK(model.requests.empty());
    CHECK(approvals == 1);
    REQUIRE(executor.requests.size() == 1);
    CHECK(executor.requests[0].call.id == "fast-inference-1");
    CHECK(static_cast<int>(executor.requests[0].call.arguments["trackId"]) == 7);
    CHECK(trace.appliedDecision == FastInferenceDecision::DirectPlan);
    CHECK(trace.selectedTools == std::vector<juce::String>{"track.mute.set"});
}

TEST_CASE("A denied direct plan goes to the model without reaching the executor",
          "[fast-inference]") {
    FakeModel model;
    FakeExecutor executor;
    FakePolicy policy;
    policy.handler = [] { return directPlanFor("track.delete", 0.99f); };
    FastInferenceTrace trace;
    const Hooks hooks{
        .approve =
            [](const ApprovalRequest&) {
                return ApprovalDecision{.approved = false, .reason = "Destructive operation"};
            },
        .open = fastInferenceOpening(
            policy, {.enabled = true, .directPlanConfidenceByOperation = {{"track.delete", 0.98f}}},
            {}, trace)};

    const auto result =
        AgentRuntime(model, executor, hooks)
            .run(agentWith({"track.delete"}), {.userMessage = "Delete the bass track"});

    REQUIRE(result.completed());
    CHECK(result.finalText == "General result");
    CHECK(result.mutations == 0);
    CHECK(executor.requests.empty());
    REQUIRE(result.trace.size() == 2);
    CHECK(result.trace[0].planned);
    CHECK(result.trace[0].calls[0].outcome.result.error().code == "approval_denied");
}

TEST_CASE("Advice that cannot be followed leaves the run to the model", "[fast-inference]") {
    FakePolicy policy;
    FastInferenceConfig config{.enabled = true};
    juce::String reason;

    SECTION("an operation with no threshold never runs directly") {
        policy.handler = [] { return directPlanFor("project.delete", 1.0f); };
        reason = "confidence policy";
    }
    SECTION("an operation below its threshold") {
        config.directPlanConfidenceByOperation["project.delete"] = 0.95f;
        policy.handler = [] { return directPlanFor("project.delete", 0.9f); };
        reason = "confidence policy";
    }
    SECTION("an operation the agent does not have") {
        policy.handler = [] { return directPlanFor("not.available", 1.0f); };
        reason = "unavailable operation";
    }
    SECTION("a policy that throws") {
        policy.handler = []() -> FastInferenceResult { throw std::runtime_error("no weights"); };
        reason = "no weights";
    }

    FakeModel model;
    FakeExecutor executor;
    FastInferenceTrace trace;
    const auto result =
        AgentRuntime(model, executor, {.open = fastInferenceOpening(policy, config, {}, trace)})
            .run(agentWith({"project.delete"}), {.userMessage = "Delete the project"});

    REQUIRE(result.completed());
    CHECK(executor.requests.empty());
    REQUIRE(model.requests.size() == 1);
    CHECK(model.requests[0].tools.size() == 1);
    CHECK(trace.appliedDecision == FastInferenceDecision::NeedsGeneralAgent);
    CHECK(trace.fallbackReason.contains(reason));
}

TEST_CASE("Disabled fast inference gives the run no opening hook", "[fast-inference]") {
    FakePolicy policy;
    FastInferenceTrace trace;
    CHECK_FALSE(fastInferenceOpening(policy, {}, {}, trace));
    CHECK_FALSE(trace.evaluated);
}
