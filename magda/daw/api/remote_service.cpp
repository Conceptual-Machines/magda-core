// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "remote_service.hpp"

#include <juce_events/juce_events.h>

#include <algorithm>
#include <chrono>

#include "../core/RestoreCommands.hpp"
#include "../core/TrackMeasurementManager.hpp"
#include "magda_api.hpp"
#include "remote_diagnostics.hpp"
#include "remote_engine_jobs.hpp"
#include "remote_handlers.hpp"
#include "remote_proposals.hpp"
#include "remote_session_recordings.hpp"
#include "undo_api.hpp"

namespace magda::remote {
namespace {

/**
 * Which subscription topics a committed operation invalidates.
 *
 * Deliberately over-broad where a mutation cascades: deleting a track takes its
 * clips and devices with it, so a subscriber watching only `clips` still has to
 * hear about it. An extra notification costs one coalesced flush; a missing one
 * leaves a client silently stale, which is the failure mode #1857 has to resync
 * out of.
 */
std::vector<Topic> topicsFor(const juce::String& operationName) {
    if (operationName.startsWith("project."))
        return {Topic::Project};
    // Session slots are keyed by track and derived from clips, so a track
    // disappearing takes its column of the grid with it.
    if (operationName == "tracks.create" || operationName == "tracks.createFromPreset" ||
        operationName == "tracks.delete" || operationName == "tracks.duplicate" ||
        operationName == "chordTrack.ensure")
        return {Topic::Tracks, Topic::Clips, Topic::Devices, Topic::Session};
    if (operationName == "chordTrack.replaceProgression" || operationName == "chordTrack.extract")
        return {Topic::Tracks, Topic::Clips, Topic::Devices, Topic::Session};
    if (operationName == "capture.recentMaster")
        return {Topic::Tracks, Topic::Clips};
    if (operationName == "chordTrack.sendToTrack")
        return {Topic::Clips, Topic::Session};
    if (operationName == "tracks.applyPreset")
        return {Topic::Tracks, Topic::Devices, Topic::Automation};
    if (operationName == "devices.replace")
        return {Topic::Tracks, Topic::Devices, Topic::Automation};
    if (operationName.startsWith("tracks."))
        return {Topic::Tracks};
    if (operationName == "routing.set")
        return {Topic::Tracks};
    if (operationName.startsWith("sends."))
        return {Topic::Tracks};
    if (operationName.startsWith("sidechains."))
        return {Topic::Devices};
    // `session.get` projects its slots out of the clips, so creating or deleting
    // one changes the session grid whether or not the request said "session".
    // Over-broad on the clip operations that cannot affect it — adding a note —
    // which costs nothing: an unchanged projection is coalesced away before any
    // event is built.
    if (operationName.startsWith("clips."))
        return {Topic::Clips, Topic::Session};
    if (operationName.startsWith("devices.") || operationName.startsWith("racks.") ||
        operationName.startsWith("chains.") || operationName.startsWith("mods.") ||
        operationName.startsWith("macros."))
        return {Topic::Devices};
    if (operationName.startsWith("selection."))
        return {Topic::Selection};
    if (operationName == "focused.setMacro")
        return {Topic::Devices, Topic::Focused};
    if (operationName.startsWith("focused."))
        return {Topic::Selection, Topic::Focused};
    if (operationName.startsWith("view."))
        return {Topic::View};
    if (operationName.startsWith("transport."))
        return {Topic::Transport};
    if (operationName == "session.createScene" || operationName == "session.moveScene" ||
        operationName == "session.duplicateScene" || operationName == "session.deleteScene")
        return {Topic::Clips, Topic::Session};
    if (operationName == "session.updateClipSettings")
        return {Topic::Clips, Topic::Session};
    if (operationName.startsWith("session."))
        return {Topic::Session};
    if (operationName.startsWith("automation."))
        return {Topic::Automation};
    return {Topic::Project};
}

/// A batch or an applied step publishes each topic its operations touch, once.
std::vector<Topic> topicsFor(const juce::String& operationName, const juce::var& input) {
    const auto* listKey = operationName == "batch.apply"         ? "steps"
                          : operationName == "history.applyStep" ? "operations"
                                                                 : nullptr;
    if (listKey == nullptr)
        return topicsFor(operationName);
    std::vector<Topic> topics;
    for (const auto& step : *input[listKey].getArray())
        for (const auto topic : topicsFor(step["method"].toString()))
            if (!std::ranges::contains(topics, topic))
                topics.push_back(topic);
    return topics;
}

bool deadlinePassed(const RequestContext& context) {
    return context.deadline && std::chrono::steady_clock::now() > *context.deadline;
}

/// Publishes the executing thread for the duration of a handler and restores
/// the previous value, so nesting cannot leave a stale id behind.
class ScopedExecutingThread {
  public:
    explicit ScopedExecutingThread(std::atomic<std::thread::id>& slot)
        : slot_(slot), previous_(slot.exchange(std::this_thread::get_id())) {}
    ~ScopedExecutingThread() {
        slot_.store(previous_);
    }

    ScopedExecutingThread(const ScopedExecutingThread&) = delete;
    ScopedExecutingThread& operator=(const ScopedExecutingThread&) = delete;

  private:
    std::atomic<std::thread::id>& slot_;
    std::thread::id previous_;
};

/// Balances beginCompound/endCompound so one mutating request is one undo step
/// even on the early-return paths inside a handler.
class ScopedUndoStep {
  public:
    ScopedUndoStep(UndoApi& undo, const juce::String& description, const juce::String& author)
        : undo_(undo) {
        undo_.beginCompound(description, author);
    }
    ~ScopedUndoStep() {
        undo_.endCompound();
    }

    ScopedUndoStep(const ScopedUndoStep&) = delete;
    ScopedUndoStep& operator=(const ScopedUndoStep&) = delete;

  private:
    UndoApi& undo_;
};

}  // namespace

// ===========================================================================
// Response
// ===========================================================================

Response Response::success(juce::var result, Revision revision) {
    Response response;
    response.ok = true;
    response.result = std::move(result);
    response.revision = revision;
    return response;
}

Response Response::failure(Error error, Revision revision) {
    Response response;
    response.ok = false;
    response.error = std::move(error);
    response.revision = revision;
    return response;
}

Response Response::failure(ErrorCode code, const juce::String& message, Revision revision) {
    return failure(Error{code, message, {}}, revision);
}

juce::var Response::toEnvelope() const {
    auto envelope = ok ? successEnvelope(result) : errorEnvelope(error);
    if (auto* object = envelope.getDynamicObject())
        object->setProperty("revision", static_cast<juce::int64>(revision));
    return envelope;
}

// ===========================================================================
// RemoteApiService
// ===========================================================================

RemoteApiService::RemoteApiService(MagdaApi& api)
    : api_(api), state_(std::make_shared<ExecutionState>()) {
    state_->service = this;
    sessionRecordings_ = std::make_shared<RemoteSessionRecordings>(api_, jobs_, revision_);
    jobs_->setChangeCallback([this] { changes_.markChanged(Topic::Jobs, currentRevision()); });
    jobs_->trackContent(contentRevision_);
    // Edit steps name devices in the wire form (#3524).
    setDevicePathWriter([](const ChainNodePath& path) { return toJson(makeDevicePathDto(path)); });
}

RemoteApiService::~RemoteApiService() {
    shutdown();
}

std::shared_ptr<RemoteApiService::ExecutionState> RemoteApiService::currentState() const {
    const std::scoped_lock lock(stateMutex_);
    return state_;
}

void RemoteApiService::retireState() {
    std::shared_ptr<ExecutionState> retiring;
    {
        const std::scoped_lock lock(stateMutex_);
        retiring = std::move(state_);
        state_.reset();
    }
    if (!retiring)
        return;
    // Taking the execution lock here is the whole point: it cannot be acquired
    // while a job is inside execute(), so once this returns no job is running
    // and none can start.
    const std::scoped_lock lock(retiring->mutex);
    retiring->revisionAtRetirement = currentRevision();
    retiring->service = nullptr;
}

void RemoteApiService::dispatch(const juce::String& operationName, const juce::var& input,
                                const RequestContext& context, Callback onComplete) {
    jassert(onComplete != nullptr);
    const auto revision = currentRevision();

    // Every exit from here on is audited, so the record cannot be missing the
    // requests that failed — which are the ones anybody actually reads it for.
    // Wrapping rather than calling `record` at each `return` also keeps the
    // exactly-once callback promise: there is one place that completes.
    //
    // The log is captured as an owning `shared_ptr` and `this` is not captured
    // at all. This wrapper travels into work queued on the message thread and
    // runs *outside* the execution lock — deliberately, so a callback may
    // re-dispatch — which means it can outlive not just this service but the
    // whole host. A borrowed pointer would be dangling by then; ownership is
    // what makes the write safe rather than merely likely to be.
    onComplete = [log = auditLog(), operationName, context,
                  inner = std::move(onComplete)](Response response) mutable {
        recordAudit(log, operationName, context, response);
        inner(std::move(response));
    };

    if (shutdown_.load(std::memory_order_acquire)) {
        onComplete(
            Response::failure(ErrorCode::Cancelled, "remote API service is shut down", revision));
        return;
    }

    const auto* operation = OperationRegistry::instance().find(operationName);
    if (operation == nullptr) {
        onComplete(Response::failure(ErrorCode::UnknownOperation,
                                     "unknown operation: " + operationName, revision));
        return;
    }

    // A subscription method reached the dispatcher, which means the transport
    // that received it cannot push. Saying so beats UnknownOperation: the
    // operation is real and the client's request is well formed, and the only
    // thing wrong is where it arrived.
    if (operation->transportScoped) {
        onComplete(Response::failure(ErrorCode::InvalidRequest,
                                     operationName +
                                         " is handled by the transport, and this transport "
                                         "does not support subscriptions",
                                     revision));
        return;
    }

    // Permission before validation, and before the idempotency cache (#1860).
    //
    // Before validation because a client that may not call something has no
    // business learning the shape of its input — a refusal that varied with
    // whether the payload was well formed would be an oracle for the schema.
    //
    // Before the cache because a cached response is a previous *success*, and
    // replaying one to a client whose grant has since been revoked would be the
    // single case where revocation did not take effect immediately.
    if (!context.scopes.has(operation->requiredScope)) {
        onComplete(Response::failure(ErrorCode::PermissionDenied,
                                     operationName + " requires the '" +
                                         scopeName(operation->requiredScope) +
                                         "' permission, which this client has not been granted",
                                     revision));
        return;
    }

    // Validation happens here, on the caller's thread, precisely because it is
    // a pure function of the request: a malformed or oversized payload is
    // rejected without ever occupying the message thread.
    if (auto error = validateOperationInput(*operation, input)) {
        onComplete(Response::failure(*error, revision));
        return;
    }

    // A completed retry may still replay after its original deadline. Let
    // commands with an id reach the serialized cache lookup; a miss is
    // rejected there before the handler runs.
    const bool mayReplay =
        operation->access != OperationAccess::Read && idempotencyKey(context).isNotEmpty();
    if (deadlinePassed(context) && !mayReplay) {
        onComplete(
            Response::failure(ErrorCode::Timeout, "deadline passed before dispatch", revision));
        return;
    }

    auto state = currentState();
    if (!state) {
        onComplete(
            Response::failure(ErrorCode::Cancelled, "remote API service is shut down", revision));
        return;
    }

    // Copied before the job takes ownership, so the callAsync-failure path
    // below still has a way to complete the request.
    auto fallback = onComplete;

    auto job = [state, operation, input, context, onComplete = std::move(onComplete)]() mutable {
        Response response;
        {
            // The shared state, never a bare `this`, is what makes this safe.
            // The lock is held across the handler, so the service cannot be
            // retired out from under it, and two handlers cannot run at once
            // even when the caller's thread executes them inline.
            const std::scoped_lock lock(state->mutex);
            if (state->service == nullptr) {
                // The revision the service had when it was retired, not zero:
                // a client's cursor must never be moved backwards by a failure.
                response =
                    Response::failure(ErrorCode::Cancelled, "request cancelled before execution",
                                      state->revisionAtRetirement);
            } else {
                response = state->service->execute(*operation, input, context);
            }
        }
        // Deliberately outside the lock. A callback is free to shut the service
        // down, replace the project, or dispatch the next request — all of
        // which take this same non-recursive mutex, and would deadlock if it
        // were still held.
        onComplete(std::move(response));
    };

    // Already on the message thread, or there is no message thread to hop to.
    // The latter is the headless case — a test runner or a console host with no
    // event loop — where posting would queue work that nothing ever dispatches.
    // Execution is serialized by the state lock either way, so running inline
    // does not weaken the one-handler-at-a-time guarantee.
    if (juce::MessageManager::existsAndIsCurrentThread() ||
        juce::MessageManager::getInstanceWithoutCreating() == nullptr) {
        job();
        return;
    }

    // callAsync returns false once the message loop is quitting, and the job is
    // destroyed unrun. Completing here keeps the exactly-once callback promise
    // that adapters rely on to release per-request state.
    if (!juce::MessageManager::callAsync(std::move(job))) {
        fallback(Response::failure(ErrorCode::Cancelled,
                                   "message loop is shutting down; request not dispatched",
                                   revision));
    }
}

Response RemoteApiService::dispatchSync(const juce::String& operationName, const juce::var& input,
                                        const RequestContext& context) {
    if (isMessageThreadAssertionEnabled()) {
        JUCE_ASSERT_MESSAGE_THREAD
    }

    Response response;
    bool completed = false;
    dispatch(operationName, input, context, [&](Response result) {
        response = std::move(result);
        completed = true;
    });
    // dispatch() runs inline when already on the message thread, and every
    // pre-hop rejection also completes inline, so this holds for every path
    // this function is allowed to be called on.
    jassert(completed);
    juce::ignoreUnused(completed);
    return response;
}

Response RemoteApiService::applyProposal() {
    auto& board = ProposalBoard::getInstance();
    auto proposal = board.take();
    if (!proposal)
        return Response::failure(ErrorCode::NotFound, "no proposal is waiting", currentRevision());

    Response response;
    {
        // The steps' own undo steps nest inside this one, so the proposal names it.
        const ScopedUndoStep step(api_.undo(), proposal->name, undoAuthor(proposal->client));
        response = runProposedSteps(proposal->steps, proposal->client);
    }
    board.settle({proposal->id, proposal->name, response.ok ? "applied" : "failed",
                  response.ok ? juce::String() : response.error.message,
                  response.ok ? response.result["results"] : juce::var()});
    return response;
}

Response RemoteApiService::runProposedSteps(const juce::var& steps, const RequestContext& client) {
    const auto& list = *steps.getArray();
    const bool batch = std::ranges::all_of(list, [](const juce::var& step) {
        return std::ranges::contains(batchStepOperations(), step["method"].toString());
    });
    if (batch) {
        auto* input = new juce::DynamicObject();
        input->setProperty("steps", steps);
        return dispatchSync("batch.apply", juce::var(input), client);
    }

    // An edit outside the batch list may not roll back, so a failure keeps the steps before it.
    std::vector<juce::var> results;
    juce::Array<juce::var> ids;
    for (int index = 0; index < list.size(); ++index) {
        const auto method = list[index]["method"].toString();
        juce::String missing;
        const auto params =
            handlers::resolveStepReferences(list[index]["params"], results, missing);
        auto response =
            missing.isEmpty()
                ? dispatchSync(method, params, client)
                : Response::failure(ErrorCode::NotFound, "reference '" + missing + "' has no value",
                                    currentRevision());
        if (!response.ok) {
            response.error.message =
                "step " + juce::String(index) + " (" + method + "): " + response.error.message;
            if (index > 0)
                response.error.message += ". The steps before it are made; undo reverses them.";
            return response;
        }
        results.push_back(response.result);
        ids.add(summaryIds(response.result));
    }
    auto* output = new juce::DynamicObject();
    output->setProperty("results", ids);
    return Response::success(juce::var(output), currentRevision());
}

Response RemoteApiService::proposeEdits(const juce::String& name, const juce::var& steps,
                                        const RequestContext& client) {
    if (auto error = handlers::checkEditSteps(steps, client))
        return Response::failure(std::move(*error), currentRevision());
    if (!ProposalBoard::getInstance().postOrReplace(name, steps, client))
        return Response::failure(ErrorCode::Conflict, "another proposal is waiting for the user",
                                 currentRevision());
    return Response::success(juce::var(true), currentRevision());
}

juce::String RemoteApiService::checkEdits(const juce::var& steps,
                                          const RequestContext& client) const {
    if (const auto error = handlers::checkEditSteps(steps, client)) {
        constexpr std::size_t kNamed = 6;  // a wrong union option can list dozens
        auto problem = error->message;
        for (std::size_t i = 0; i < juce::jmin(kNamed, error->issues.size()); ++i)
            problem << "\n" << error->issues[i].path << ": " << error->issues[i].message;
        return problem;
    }
    return previewProposal(steps).problem;
}

ChangePreview RemoteApiService::previewProposal(const juce::var& steps) const {
    return previewSteps(api_, steps);
}

Response RemoteApiService::applyEditStep(const juce::String& name,
                                         const std::vector<EditOperation>& operations,
                                         const juce::String& author) {
    RequestContext context;
    context.clientName = author;
    context.transport = "local";
    context.scopes = allScopes();
    auto* input = new juce::DynamicObject();
    input->setProperty("name", name);
    input->setProperty("operations", toJson(operations));
    return dispatchSync("history.applyStep", juce::var(input), context);
}

Response RemoteApiService::applyEditStepUnrecorded(const juce::String& name,
                                                   const std::vector<EditOperation>& operations,
                                                   const juce::String& author) {
    api_.undo().beginUnrecorded();
    auto response = applyEditStep(name, operations, author);
    const auto inverse = api_.undo().endUnrecorded();
    if (auto* result = response.ok ? response.result.getDynamicObject() : nullptr)
        result->setProperty("inverse", inverse ? toJson(*inverse) : juce::var());
    return response;
}

void RemoteApiService::declineProposal() {
    auto& board = ProposalBoard::getInstance();
    if (auto proposal = board.take())
        board.settle({proposal->id, proposal->name, "declined", {}});
}

Response RemoteApiService::execute(const OperationDescriptor& operation, const juce::var& input,
                                   const RequestContext& context) {
    // Shaped after the idempotency cache, which keeps the full reply, so a
    // retry may ask for either form.
    auto response = executeFull(operation, input, context);
    // A batch's reply is already in the short form.
    if (response.ok && operation.access == OperationAccess::Write &&
        context.reply == ReplyShape::Summary && operation.name != "batch.apply")
        response.result = summaryReply(response.result, response.revision);
    return response;
}

Response RemoteApiService::executeFull(const OperationDescriptor& operation, const juce::var& input,
                                       const RequestContext& context) {
    auto revision = currentRevision();
    const bool isWrite = operation.access == OperationAccess::Write;
    const bool isCommand = operation.access != OperationAccess::Read;
    const bool isProjectLifecycle =
        operation.name == "project.new" || operation.name == "project.close";
    // Undo and redo move existing steps, and applyStep names its own.
    const bool movesHistory = operation.name == "history.undo" ||
                              operation.name == "history.redo" ||
                              operation.name == "history.applyStep";
    const auto key = idempotencyKey(context);

    // Cache lookup must happen under the execution lock. An earlier lookup on
    // the caller's thread could replay an outgoing project's response while a
    // lifecycle handler was clearing that project's cache. Serializing it here
    // also makes two concurrent retries observe the first completed result.
    if (isCommand && key.isNotEmpty()) {
        if (auto cached = cachedResponse(key))
            return *cached;
    }

    // Re-checked after the hop, not only before it: a request can sit in the
    // queue behind slower work and expire while waiting.
    if (deadlinePassed(context))
        return Response::failure(ErrorCode::Timeout, "deadline passed before execution", revision);

    // Commands only. A read is safe at any revision, so a client that carries its
    // cursor on every request would otherwise get Conflict on `project.get`
    // after any intervening edit — precisely when it most needs to re-read.
    if (isCommand && context.expectedRevision && *context.expectedRevision != revision) {
        return Response::failure(
            ErrorCode::Conflict,
            "expected revision " +
                juce::String(static_cast<juce::int64>(*context.expectedRevision)) +
                ", project is at " + juce::String(static_cast<juce::int64>(revision)),
            revision);
    }

    if (operation.handler == nullptr)
        return Response::failure(ErrorCode::InternalError,
                                 "operation " + operation.name + " has no handler", revision);

    RequestContext handlerContext = context;
    handlerContext.diagnostics = diagnostics_.get();
    handlerContext.jobs = jobs_.get();
    handlerContext.jobsOwner = jobs_;
    handlerContext.sessionRecordings = sessionRecordings_.get();
    handlerContext.sessionRecordingsOwner = sessionRecordings_;
    handlerContext.engineJobs = engineJobs_.get();
    handlerContext.engineJobsOwner = engineJobs_;
    handlerContext.edits = &edits_;
    handlerContext.revision = revision;
    handlerContext.revisionOwner = revision_;
    HandlerResult result;
    {
        // Model listeners fire synchronously from inside the handler's own
        // mutation. Publishing the executing thread here lets the bridge tell
        // those re-entrant callbacks apart from a genuine concurrent UI edit,
        // so one request produces one revision instead of one per notification.
        const ScopedExecutingThread marker(executingThread_);
        handlerChangedContent_ = false;
        if (isWrite && !isProjectLifecycle && !movesHistory) {
            const ScopedUndoStep step(api_.undo(), operation.summary, undoAuthor(context));
            result = operation.handler(api_, input, handlerContext);
        } else {
            result = operation.handler(api_, input, handlerContext);
        }
        // A lifecycle transition clears the outgoing project's undo, queued
        // requests, and idempotency state. The model callback defers this to us
        // because the handler already owns the execution lock.
        if (isProjectLifecycle && !result.failed() && result.mutated)
            projectReplaced();
    }

    if (result.failed())
        return Response::failure(*result.error, revision);

    // Only a committed write moves the revision. A read, a write that failed
    // validation inside the handler, and a write the handler resolved to a
    // no-op all leave it where it was — otherwise a request that changed
    // nothing would invalidate every other client's expectedRevision.
    const bool committed = isWrite && result.mutated && !isProjectLifecycle;
    if (committed) {
        revision = revision_->fetch_add(1, std::memory_order_acq_rel) + 1;
        bool content = handlerChangedContent_;
        for (const auto topic : topicsFor(operation.name, input)) {
            changes_.markChanged(topic, revision);
            content = content || isContentTopic(topic);
        }
        if (content)
            contentRevision_->fetch_add(1, std::memory_order_acq_rel);
    }
    if (isProjectLifecycle)
        revision = currentRevision();

    auto response = Response::success(result.value, revision);
    // Every successful command is cached, including a project write that
    // resolved to a no-op and revision-neutral control such as job cancellation.
    // `mutated` governs the revision and change publication, not idempotency:
    // clearing an already-empty lane succeeds without changing anything, and if
    // that request id were forgotten, a retry after points were added would
    // delete them instead of replaying the original response.
    if (isCommand && key.isNotEmpty())
        cacheResponse(key, response);
    if (isProjectLifecycle && result.mutated) {
        // The old state stays retired until its response is cached. Publishing
        // the new state earlier would let a concurrent retry execute the same
        // lifecycle request again before it could see this response.
        const std::scoped_lock lock(stateMutex_);
        if (!shutdown_.load(std::memory_order_acquire)) {
            state_ = std::make_shared<ExecutionState>();
            state_->service = this;
        }
    }
    return response;
}

bool RemoteApiService::isExecutingOnThisThread() const {
    return executingThread_.load(std::memory_order_acquire) == std::this_thread::get_id();
}

Revision RemoteApiService::currentRevision() const {
    return revision_->load(std::memory_order_acquire);
}

void RemoteApiService::shutdown() {
    if (shutdown_.exchange(true, std::memory_order_acq_rel))
        return;

    // Retires the shared state under the execution lock, so this returns only
    // once no handler is running and none can start. Queued jobs then observe a
    // null service and complete with Cancelled without touching it.
    retireState();
    if (sessionRecordings_)
        sessionRecordings_->shutdown();
    jobs_->shutdown();
    if (engineJobs_)
        engineJobs_->shutdown();
    changes_.discardPending();
}

bool RemoteApiService::isShutdown() const {
    return shutdown_.load(std::memory_order_acquire);
}

void RemoteApiService::projectReplaced() {
    if (shutdown_.load(std::memory_order_acquire))
        return;
    projectReplacementInProgress_.store(false, std::memory_order_release);
    projectGeneration_.fetch_add(1, std::memory_order_acq_rel);
    const bool fromHandler = isExecutingOnThisThread();
    if (diagnostics_)
        diagnostics_->projectReplaced();
    jobs_->projectReplaced();
    edits_.reset();
    // Its steps name the outgoing project's tracks and devices.
    if (auto stale = ProposalBoard::getInstance().take())
        ProposalBoard::getInstance().settle(
            {stale->id, stale->name, "declined", "the project it was for closed"});

    // Retire the outgoing state. Install the new one only after the revision,
    // notifications, and idempotency cache have crossed the boundary, so a
    // headless caller cannot execute on the new project with the old revision.
    if (fromHandler) {
        // The current handler already holds the outgoing execution lock.
        // Taking it again in retireState() would deadlock.
        const std::scoped_lock lock(stateMutex_);
        if (state_) {
            state_->revisionAtRetirement = currentRevision() + 1;
            state_->service = nullptr;
        }
    } else {
        retireState();
    }

    // Every outstanding expectedRevision refers to the old project, so move the
    // counter to guarantee those writes are rejected as stale rather than
    // silently applied to different state. Pending changes describe the
    // outgoing project, so they are dropped rather than delivered — but the
    // swap itself is published, at the new revision, so subscribers resync.
    //
    // Every discrete topic, not just `project`: a different project has
    // different tracks, clips, devices, selection, session grid, automation, and
    // transport state, and a subscriber watching only one of those would
    // otherwise hear nothing at all and keep showing the old project's contents
    // until something happened to change that topic in the new one. The two
    // continuous topics are excluded because nothing marks them — a meter
    // reading is sampled, not invalidated.
    const auto revision = revision_->fetch_add(1, std::memory_order_acq_rel) + 1;
    contentRevision_->fetch_add(1, std::memory_order_acq_rel);
    changes_.discardPending();
    for (std::size_t index = 0; index < TOPIC_COUNT; ++index) {
        const auto topic = static_cast<Topic>(index);
        if (!isContinuousTopic(topic))
            changes_.markChanged(topic, revision, true);
    }

    {
        const std::scoped_lock lock(cacheMutex_);
        cache_.clear();
    }
    if (!fromHandler) {
        const std::scoped_lock lock(stateMutex_);
        if (!shutdown_.load(std::memory_order_acquire)) {
            state_ = std::make_shared<ExecutionState>();
            state_->service = this;
        }
    }
}

void RemoteApiService::projectReplacementStarted() {
    if (shutdown_.load(std::memory_order_acquire))
        return;
    projectReplacementInProgress_.store(true, std::memory_order_release);
    projectGeneration_.fetch_add(1, std::memory_order_acq_rel);
}

void RemoteApiService::noteModelChanged(Topic topic) {
    noteModelChanged({topic});
}

void RemoteApiService::noteModelChanged(std::initializer_list<Topic> topics) {
    if (shutdown_.load(std::memory_order_acquire))
        return;
    if (projectReplacementInProgress_.load(std::memory_order_acquire))
        return;

    // Fired from inside a handler's own mutation. The dispatcher publishes one
    // revision for the whole request when the handler returns, so bumping again
    // here would advance it two or more times for one logical write. The topics
    // are still marked, so subscribers see the change either way.
    const bool content = std::ranges::any_of(topics, isContentTopic);
    if (isExecutingOnThisThread()) {
        for (const auto topic : topics)
            changes_.markChanged(topic, currentRevision() + 1);
        handlerChangedContent_ = handlerChangedContent_ || content;
        return;
    }

    const auto revision = revision_->fetch_add(1, std::memory_order_acq_rel) + 1;
    for (const auto topic : topics)
        changes_.markChanged(topic, revision);
    if (content)
        contentRevision_->fetch_add(1, std::memory_order_acq_rel);
}

Revision RemoteApiService::noteUndoStep() {
    // Inside a handler the dispatcher publishes the next revision when the write returns.
    if (isExecutingOnThisThread())
        return currentRevision() + 1;
    if (shutdown_.load(std::memory_order_acquire))
        return currentRevision();
    contentRevision_->fetch_add(1, std::memory_order_acq_rel);
    return revision_->fetch_add(1, std::memory_order_acq_rel) + 1;
}

void RemoteApiService::noteModelActivity(Topic topic) {
    if (shutdown_.load(std::memory_order_acquire))
        return;
    if (projectReplacementInProgress_.load(std::memory_order_acquire))
        return;
    changes_.markChanged(topic, currentRevision());
}

EditStream& RemoteApiService::edits() {
    return edits_;
}

const EditStream& RemoteApiService::edits() const {
    return edits_;
}

ChangeSource& RemoteApiService::changes() {
    return changes_;
}

const ChangeSource& RemoteApiService::changes() const {
    return changes_;
}

RemoteJobManager& RemoteApiService::jobs() {
    return *jobs_;
}

const RemoteJobManager& RemoteApiService::jobs() const {
    return *jobs_;
}

void RemoteApiService::pollSessionRecordings() {
    if (sessionRecordings_ && !isExecutingOnThisThread())
        sessionRecordings_->poll();
}

void RemoteApiService::clientDisconnected(const juce::String& clientId) {
    if (clientId.isEmpty())
        return;
    jobs_->ownerDisconnected(clientId);
    // The transports report from their own threads; the measurement layer is the message thread's.
    juce::MessageManager::callAsync(
        [clientId] { TrackMeasurementManager::getInstance().releaseLease(clientId); });
}

void RemoteApiService::setAuditLog(std::shared_ptr<RemoteAuditLog> log) {
    const std::scoped_lock lock(auditMutex_);
    audit_ = std::move(log);
}

std::shared_ptr<RemoteAuditLog> RemoteApiService::auditLog() const {
    const std::scoped_lock lock(auditMutex_);
    return audit_;
}

void RemoteApiService::setDiagnosticsSource(std::unique_ptr<DiagnosticsSource> source) {
    diagnostics_ = std::move(source);
}

void RemoteApiService::setEngineJobSource(std::shared_ptr<EngineJobSource> source) {
    engineJobs_ = std::move(source);
}

void RemoteApiService::recordAudit(const std::shared_ptr<RemoteAuditLog>& log,
                                   const juce::String& operationName, const RequestContext& context,
                                   const Response& response) {
    if (log == nullptr)
        return;

    // A request with no declared client is an in-process caller — the
    // subscription hub projecting a snapshot, or a test. Recording those would
    // bury the remote traffic the log exists to show under MAGDA talking to
    // itself.
    if (context.clientName.isEmpty())
        return;

    AuditEntry entry;
    entry.client = context.clientName;
    entry.connectionId = context.clientId;
    entry.transport = context.transport;
    entry.operation = operationName;
    entry.requestId = context.requestId;

    if (response.ok) {
        entry.outcome = AuditOutcome::Ok;
    } else if (response.error.code == ErrorCode::PermissionDenied) {
        entry.outcome = AuditOutcome::Denied;
        // The scope that would have allowed it, and nothing else. The client
        // gets a sentence; the log gets the one word the user would act on.
        if (const auto* operation = OperationRegistry::instance().find(operationName))
            entry.detail = scopeName(operation->requiredScope);
    } else {
        entry.outcome = AuditOutcome::Failed;
        // The code, never `response.error.message`: a validation failure's
        // message quotes the offending value, which is client input and may be
        // anything at all.
        entry.detail = toString(response.error.code);
    }

    log->record(std::move(entry));
}

void RemoteApiService::setIdempotencyCacheCapacity(std::size_t capacity) {
    const std::scoped_lock lock(cacheMutex_);
    cacheCapacity_ = capacity;
    if (cache_.size() > cacheCapacity_)
        cache_.erase(cache_.begin(),
                     cache_.begin() + static_cast<long>(cache_.size() - cacheCapacity_));
}

juce::String RemoteApiService::idempotencyKey(const RequestContext& context) {
    if (context.requestId.isEmpty())
        return {};
    // Scoped by client: two clients are free to number their own requests from
    // 1, and one must never replay the other's response.
    return context.clientId + "\n" + context.requestId;
}

std::optional<Response> RemoteApiService::cachedResponse(const juce::String& key) const {
    const std::scoped_lock lock(cacheMutex_);
    const auto found = std::ranges::find(cache_, key, &CachedResponse::key);
    if (found == cache_.end())
        return std::nullopt;
    return found->response;
}

void RemoteApiService::cacheResponse(const juce::String& key, const Response& response) {
    const std::scoped_lock lock(cacheMutex_);
    const auto found = std::ranges::find(cache_, key, &CachedResponse::key);
    if (found != cache_.end()) {
        found->response = response;
        return;
    }
    if (cacheCapacity_ == 0)
        return;
    // Bounded and FIFO: a long-lived session must not accumulate one entry per
    // mutation for the life of the process.
    if (cache_.size() >= cacheCapacity_)
        cache_.erase(cache_.begin());
    cache_.push_back({key, response});
}

}  // namespace magda::remote
