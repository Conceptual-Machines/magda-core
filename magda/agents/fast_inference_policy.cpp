// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fast_inference_policy.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <expected>
#include <utility>

namespace magda::agent {
namespace {

using Clock = std::chrono::steady_clock;

/// How the run starts, or why the policy's advice was not followed.
using Advised = std::expected<llm::agents::Opening, juce::String>;

bool validConfidence(float confidence) {
    return std::isfinite(confidence) && confidence >= 0.0f && confidence <= 1.0f;
}

bool hasTool(const llm::agents::AgentDefinition& agent, const juce::String& name) {
    return std::ranges::any_of(
        agent.tools, [&](const llm::agents::Tool& tool) { return tool.definition.name == name; });
}

/** @brief Every operation as a call, if each is available and meets its own threshold. */
Advised directPlan(const std::vector<OperationCandidate>& operations,
                   const FastInferenceConfig& config, const llm::agents::AgentDefinition& agent) {
    if (operations.empty())
        return std::unexpected("Direct plan contained no operations");

    llm::agents::RunPlan plan{.calls = {}, .reply = "OK"};
    for (const auto& operation : operations) {
        if (!hasTool(agent, operation.operationId))
            return std::unexpected("Direct plan predicted an unavailable operation");

        const auto threshold = config.directPlanConfidenceByOperation.find(operation.operationId);
        if (threshold == config.directPlanConfidenceByOperation.end() ||
            !validConfidence(threshold->second) || !validConfidence(operation.confidence) ||
            operation.confidence < threshold->second)
            return std::unexpected("Direct plan did not meet the operation confidence policy");

        llm::ToolCall call;
        call.id = "fast-inference-" + juce::String(plan.calls.size() + 1);
        call.name = operation.operationId;
        call.arguments = operation.arguments;
        plan.calls.push_back(std::move(call));
    }
    return plan;
}

/** @brief The most confident available operations, up to the configured number. */
Advised narrowedTools(std::vector<OperationCandidate> operations, const FastInferenceConfig& config,
                      const llm::agents::AgentDefinition& agent) {
    std::erase_if(operations, [&](const OperationCandidate& operation) {
        return !validConfidence(operation.confidence) ||
               operation.confidence < config.minimumNarrowingConfidence ||
               !hasTool(agent, operation.operationId);
    });
    std::ranges::stable_sort(operations, std::ranges::greater{}, &OperationCandidate::confidence);

    llm::agents::OfferOnly offer;
    for (const auto& operation : operations) {
        if (offer.toolNames.size() >= config.maxNarrowedTools)
            break;
        if (!std::ranges::contains(offer.toolNames, operation.operationId))
            offer.toolNames.push_back(operation.operationId);
    }
    if (offer.toolNames.empty())
        return std::unexpected("Tool narrowing did not select an available operation");
    return offer;
}

Advised follow(const FastInferenceResult& advice, const FastInferenceConfig& config,
               const llm::agents::AgentDefinition& agent) {
    if (!validConfidence(advice.confidence))
        return std::unexpected("Policy returned an invalid confidence");
    if (advice.decision == FastInferenceDecision::DirectPlan)
        return directPlan(advice.operations, config, agent);
    if (advice.decision == FastInferenceDecision::NarrowAgentTools && config.allowToolNarrowing &&
        config.maxNarrowedTools > 0 && validConfidence(config.minimumNarrowingConfidence))
        return narrowedTools(advice.operations, config, agent);
    return std::unexpected("Policy deferred to the general agent");
}

std::vector<juce::String> selectedTools(const llm::agents::Opening& opening) {
    if (const auto* offer = std::get_if<llm::agents::OfferOnly>(&opening))
        return offer->toolNames;
    std::vector<juce::String> names;
    if (const auto* plan = std::get_if<llm::agents::RunPlan>(&opening))
        for (const auto& call : plan->calls)
            names.push_back(call.name);
    return names;
}

}  // namespace

llm::agents::OpeningHook fastInferenceOpening(FastInferencePolicy& policy,
                                              FastInferenceConfig config, juce::var contextFeatures,
                                              FastInferenceTrace& trace) {
    if (!config.enabled)
        return {};

    return
        [&policy, &trace, config = std::move(config), contextFeatures = std::move(contextFeatures)](
            const llm::agents::AgentDefinition& agent, const llm::agents::RunInput& input,
            const llm::CancellationToken& cancellation) -> llm::agents::Opening {
            trace = {};
            trace.evaluated = true;
            const auto startedAt = Clock::now();

            FastInferenceRequest request{.userMessage = input.userMessage,
                                         .agentId = agent.id,
                                         .contextFeatures = contextFeatures,
                                         .availableOperations = {}};
            for (const auto& tool : agent.tools)
                request.availableOperations.push_back(tool.definition.name);

            const auto advised = [&]() -> Advised {
                try {
                    const auto advice = policy.evaluate(request, cancellation);
                    trace.predictedDecision = advice.decision;
                    trace.confidence = advice.confidence;
                    return follow(advice, config, agent);
                } catch (const std::exception& error) {
                    return std::unexpected("Fast inference failed: " + juce::String(error.what()));
                } catch (...) {
                    return std::unexpected("Fast inference failed with an unknown error");
                }
            }();
            trace.latency =
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - startedAt);

            if (!advised) {
                trace.fallbackReason = advised.error();
                return llm::agents::AskModel{};
            }
            trace.appliedDecision = trace.predictedDecision;
            trace.selectedTools = selectedTools(*advised);
            return *advised;
        };
}

const char* toString(FastInferenceDecision decision) {
    switch (decision) {
        case FastInferenceDecision::DirectPlan:
            return "direct_plan";
        case FastInferenceDecision::NarrowAgentTools:
            return "narrow_agent_tools";
        case FastInferenceDecision::NeedsGeneralAgent:
            return "needs_general_agent";
        case FastInferenceDecision::Ambiguous:
            return "ambiguous";
        case FastInferenceDecision::Unsupported:
            return "unsupported";
    }
    return "needs_general_agent";
}

}  // namespace magda::agent
