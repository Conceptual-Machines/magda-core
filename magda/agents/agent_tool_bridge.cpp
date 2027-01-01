// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "agent_tool_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <expected>
#include <memory>
#include <optional>

#include "../daw/api/remote_service.hpp"

namespace magda::agent {
namespace {

constexpr int kJobPollMs = 250;

const remote::OperationDescriptor* resolvableOperation(const std::string& name) {
    const auto* operation = remote::OperationRegistry::instance().find(juce::String(name));
    if (operation == nullptr) {
        juce::Logger::writeToLog("Agent surface allowlist names an unknown operation: " + name);
        jassertfalse;
        return nullptr;
    }
    // Transport-scoped operations (subscriptions) are per-connection state and
    // an in-process agent has no connection; a surface listing one would hand
    // the model a tool nothing can execute.
    if (operation->transportScoped) {
        juce::Logger::writeToLog("Agent surface allowlist names a transport-scoped operation: " +
                                 name);
        jassertfalse;
        return nullptr;
    }
    return operation;
}

}  // namespace

std::vector<llm::agents::Tool> agentToolsForSurface(const AgentSurface& surface) {
    return agentToolsForOperations(surface.toolAllowlist);
}

std::vector<llm::agents::Tool> agentToolsForOperations(const std::vector<std::string>& operations) {
    std::vector<llm::agents::Tool> tools;
    tools.reserve(operations.size());
    for (const auto& name : operations) {
        const auto* operation = resolvableOperation(name);
        if (operation == nullptr)
            continue;
        tools.push_back(
            {.definition = {operation->name, operation->summary, operation->inputSchema.clone()},
             .access = operation->access == remote::OperationAccess::Read
                           ? llm::agents::ToolAccess::Read
                           : llm::agents::ToolAccess::Mutation});
    }
    return tools;
}

remote::ScopeSet agentScopesForSurface(const AgentSurface& surface) {
    return agentScopesForOperations(surface.toolAllowlist);
}

remote::ScopeSet agentScopesForOperations(const std::vector<std::string>& operations) {
    remote::ScopeSet scopes{remote::Scope::Read};
    for (const auto& name : operations) {
        const auto* operation = resolvableOperation(name);
        if (operation != nullptr)
            scopes.add(operation->requiredScope);
    }
    return scopes;
}

RemoteAgentToolExecutor::RemoteAgentToolExecutor(remote::RemoteApiService& service,
                                                 const AgentSurface& surface)
    : RemoteAgentToolExecutor(service, juce::String(surface.name), surface.toolAllowlist) {}

RemoteAgentToolExecutor::RemoteAgentToolExecutor(remote::RemoteApiService& service,
                                                 juce::String owner,
                                                 std::vector<std::string> allowlist)
    : service_(service),
      owner_(std::move(owner)),
      allowlist_(std::move(allowlist)),
      scopes_(agentScopesForOperations(allowlist_)),
      runNamespace_(juce::Uuid().toDashedString()) {}

llm::agents::ToolOutcome RemoteAgentToolExecutor::execute(
    const llm::agents::ToolCallRequest& request, const llm::CancellationToken& cancellation) {
    const auto failure = [&](juce::String code, juce::String message,
                             juce::var details = {}) -> llm::agents::ToolOutcome {
        return {.result = std::unexpected(llm::agents::ToolError{.code = std::move(code),
                                                                 .message = std::move(message),
                                                                 .details = std::move(details)}),
                // The current revision, never something older: the runtime
                // treats a regressed revision as a broken executor.
                .revision = service_.currentRevision()};
    };

    // The runtime refuses malformed JSON; this is a call whose arguments are a literal null.
    if (request.call.arguments.isVoid())
        return failure("invalid_arguments", "The arguments must be a JSON object");

    const bool allowed = std::ranges::contains(allowlist_, request.call.name.toStdString());
    if (!allowed)
        return failure("tool_not_allowed", "Operation '" + request.call.name + "' is not in " +
                                               owner_ + "'s allowlist");

    remote::RequestContext context;
    context.clientId = "agent:" + owner_;
    context.clientName = "magda-agent";
    context.transport = "in-app";
    context.requestId = runNamespace_ + "/" + request.call.id;
    // The runtime threads the revision it last observed; passing it through
    // gives agent writes the same optimistic concurrency a remote client gets.
    context.expectedRevision = request.revision;
    context.scopes = scopes_;
    context.deadline = request.deadline;

    // The service runs the completion inline when this is already the message
    // thread (or there is none), and posts it to the message thread otherwise —
    // so one dispatch-and-wait covers every calling context, and the inline
    // cases signal before the first wait. Shared state keeps the completion
    // valid even if this thread abandons the wait at the deadline.
    struct Pending {
        juce::WaitableEvent done;
        remote::Response response;
    };
    std::optional<llm::agents::ToolOutcome> abandoned;
    const auto run = [&](const juce::String& method, const juce::var& arguments,
                         const juce::String& requestId) -> std::optional<remote::Response> {
        auto pending = std::make_shared<Pending>();
        context.requestId = requestId;
        service_.dispatch(method, arguments, context, [pending](remote::Response completed) {
            pending->response = std::move(completed);
            pending->done.signal();
        });
        constexpr int pollMs = 50;
        while (!pending->done.wait(pollMs)) {
            if (cancellation.isCancellationRequested()) {
                abandoned = failure("cancelled", "Run cancelled while the operation was in flight");
                return std::nullopt;
            }
            if (std::chrono::steady_clock::now() >= request.deadline) {
                abandoned = failure("time_limit", "Operation did not complete before the deadline");
                return std::nullopt;
            }
        }
        return std::move(pending->response);
    };

    auto dispatched = run(request.call.name, request.call.arguments, context.requestId);
    if (!dispatched)
        return *abandoned;
    remote::Response response = std::move(*dispatched);

    // A job is waited for here, so the model gets its result in one call: polling jobs.get
    // spends a model step each time and trips the repeated-call guard (#3445).
    const auto isPending = [](const remote::Response& r) {
        const auto state = r.result["state"].toString();
        return r.ok && r.result["id"].toString().startsWith("job_") &&
               (state == "accepted" || state == "running");
    };
    const auto jobId = response.result["id"].toString();
    const auto jobArguments = [&jobId] {
        auto* object = new juce::DynamicObject();
        object->setProperty("jobId", jobId);
        return juce::var(object);
    }();
    const auto reportJob = [&] {
        if (request.onProgress)
            request.onProgress(static_cast<double>(response.result["progress"]),
                               response.result["stage"].toString());
    };
    for (int poll = 1; isPending(response); ++poll) {
        reportJob();
        juce::Thread::sleep(kJobPollMs);
        auto polled = run("jobs.get", jobArguments,
                          runNamespace_ + "/" + request.call.id + "/poll" + juce::String(poll));
        if (!polled) {
            run("jobs.cancel", jobArguments, runNamespace_ + "/" + request.call.id + "/cancel");
            return *abandoned;
        }
        if (!polled->ok)
            break;
        response.result = std::move(polled->result);
    }
    if (response.ok && jobId.startsWith("job_"))
        reportJob();

    if (!response.ok) {
        juce::var details;
        if (!response.error.issues.empty()) {
            juce::Array<juce::var> issues;
            for (const auto& issue : response.error.issues) {
                auto* entry = new juce::DynamicObject();
                entry->setProperty("path", issue.path);
                entry->setProperty("code", issue.code);
                entry->setProperty("message", issue.message);
                issues.add(entry);
            }
            details = issues;
        }
        return failure(remote::toString(response.error.code), response.error.message, details);
    }

    return {.result = response.result, .revision = response.revision};
}

}  // namespace magda::agent
