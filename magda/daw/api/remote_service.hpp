// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "remote_api.hpp"
#include "remote_audit.hpp"
#include "remote_change_preview.hpp"
#include "remote_changes.hpp"
#include "remote_edit_stream.hpp"
#include "remote_jobs.hpp"

namespace magda {

class MagdaApi;

namespace remote {

/**
 * @brief The outcome of one dispatched operation.
 *
 * `revision` is the project revision *after* the operation: unchanged for a
 * read or a failure, incremented for a committed write. A client can therefore
 * use the response to seed the `expectedRevision` of its next write without a
 * separate round trip.
 */
struct Response {
    bool ok = false;
    juce::var result;
    Error error;
    Revision revision = INITIAL_REVISION;

    static Response success(juce::var result, Revision revision);
    static Response failure(Error error, Revision revision);
    static Response failure(ErrorCode code, const juce::String& message, Revision revision);

    /// Wire form: the #1854 envelope plus the revision.
    juce::var toEnvelope() const;
};

/**
 * @brief Executes remote operations safely against `MagdaApi`.
 *
 * The single point where a transport's thread becomes a DAW mutation. Every
 * adapter (WebSocket, MCP, and any later one) routes through this rather
 * than reaching into the facade itself, so validation, revisions, undo
 * grouping, idempotency, and error mapping exist once.
 *
 * ## Threading
 *
 * `dispatch` may be called from any thread. The work splits three ways:
 * operation lookup and JSON-schema validation on the calling thread (pure
 * functions of the request, so a malformed request never reaches the
 * message thread); the handler and DTO copying on the message thread
 * (forced, since `MagdaApi` reads live model state); serializing the DTO to
 * bytes back on the calling thread, in the adapter.
 *
 * Handlers therefore run serially -- a real throughput ceiling inherent to
 * the engine, not this design, since a worker pool would only queue on the
 * same thread. Deadlines and the bounded idempotency cache are the
 * mitigation; per-client rate/concurrency limits are separate (#1860).
 *
 * Nothing here touches the audio thread, and no `MessageManagerLock` is
 * taken: the hop is always an async post, never a blocking wait.
 *
 * ## Lifetime
 *
 * Queued work captures a shared cancellation token rather than `this`.
 * After `shutdown()` (which the destructor calls), any lambda still in the
 * message queue observes the cancelled token and completes with
 * `Cancelled` without dereferencing the service. `projectReplaced()` does
 * the same for work queued against a project that no longer exists.
 */
class RemoteApiService {
  public:
    using Callback = std::function<void(Response)>;

    explicit RemoteApiService(MagdaApi& api);
    ~RemoteApiService();

    RemoteApiService(const RemoteApiService&) = delete;
    RemoteApiService& operator=(const RemoteApiService&) = delete;

    /**
     * @brief Validate on the calling thread, then execute on the message thread.
     *
     * `onComplete` is invoked exactly once, on the message thread for work that
     * was queued, or synchronously on the calling thread when the request is
     * rejected before the hop.
     */
    void dispatch(const juce::String& operationName, const juce::var& input,
                  const RequestContext& context, Callback onComplete);

    /**
     * @brief Synchronous form, for callers already on the message thread.
     *
     * Asserts if called from anywhere else — the point of this class is that
     * the hop is not optional.
     */
    Response dispatchSync(const juce::String& operationName, const juce::var& input,
                          const RequestContext& context);

    /**
     * @brief Put an in-app agent's edits before the user, in place of its own waiting ones.
     *
     * Unlike `proposals.propose`, steps may name any edit (#3927). Fails with Conflict while
     * another client's proposal waits. Message thread.
     */
    Response proposeEdits(const juce::String& name, const juce::var& steps,
                          const RequestContext& client);
    /// Why @p steps could not be applied now, or empty; message thread.
    juce::String checkEdits(const juce::var& steps, const RequestContext& client) const;
    /// Run the waiting proposal as one undo step under its author; message thread (#3488).
    Response applyProposal();
    void declineProposal();
    /// What the waiting steps would do to the project as it is now; message thread (#3927).
    ChangePreview previewProposal(const juce::var& steps) const;

    /// Run @p operations as one undo step under @p author, or none of them if one fails (#3511).
    Response applyEditStep(const juce::String& name, const std::vector<EditOperation>& operations,
                           const juce::String& author);

    /// The same without touching the undo history, for another copy's step (#3559). The result
    /// adds `inverse`, the operations that reverse it, null when one has no form.
    Response applyEditStepUnrecorded(const juce::String& name,
                                     const std::vector<EditOperation>& operations,
                                     const juce::String& author);

    Revision currentRevision() const;

    /// Cancel queued work and stop accepting new requests.
    void shutdown();
    bool isShutdown() const;

    /**
     * @brief Invalidate work queued against the outgoing project.
     *
     * Bumps the revision so every in-flight `expectedRevision` becomes stale,
     * drops pending change notifications, and cancels queued handlers. Queued
     * requests complete with `Cancelled` rather than running against state that
     * has been replaced underneath them.
     */
    void projectReplaced();

    /** Coalesce manager callbacks emitted while one project is being replaced. */
    void projectReplacementStarted();

    /** Moves the moment a project starts or finishes being replaced, ahead of any change flush. */
    std::uint64_t projectGeneration() const {
        return projectGeneration_.load(std::memory_order_acquire);
    }

    /**
     * @brief Record a committed change that did not originate from this service.
     *
     * The path for edits made in the MAGDA UI or by any other local actor.
     * Bumps the revision and marks the topic, so a remote client's
     * `expectedRevision` correctly goes stale when the user edits underneath it.
     */
    void noteModelChanged(Topic topic);

    /**
     * @brief The same, for a change that invalidates several topics at once.
     *
     * One revision for the whole set rather than one per topic. Creating a
     * session clip changes both `clips` and the `session` grid derived from it,
     * and that is one edit — advancing the counter twice for it would be the
     * same double-bump the re-entrancy check above exists to prevent.
     */
    void noteModelChanged(std::initializer_list<Topic> topics);

    /**
     * @brief Record continuous movement on a topic without bumping the revision.
     *
     * For values that change at automation or gesture rate — a drag preview, a
     * parameter following an LFO, a macro sweeping during playback. Subscribers
     * still get a coalesced notification, but the revision stays put.
     *
     * The distinction matters: these fire throughout playback, so bumping the
     * revision for them would leave `expectedRevision` permanently stale
     * whenever the transport is rolling and make optimistic concurrency
     * unusable. Revisions track committed edits; this tracks motion.
     */
    void noteModelActivity(Topic topic);

    /// The revision an undo step is stamped with as it commits, is undone, or is redone.
    Revision noteUndoStep();

    /**
     * @brief True when the calling thread is inside a handler right now.
     *
     * The model bridge uses this to tell a listener callback fired *by* a
     * remote mutation apart from a genuine concurrent edit. Without it a live
     * `tracks.create` would bump the revision once from the model notification
     * and again when the handler returns, and a multi-field write would advance
     * it several times for a single request.
     */
    bool isExecutingOnThisThread() const;

    ChangeSource& changes();
    const ChangeSource& changes() const;

    EditStream& edits();
    const EditStream& edits() const;

    RemoteJobManager& jobs();
    const RemoteJobManager& jobs() const;
    void pollSessionRecordings();

    /// Release owner-scoped jobs when a transport identity goes away.
    void clientDisconnected(const juce::String& clientId);

    /// Idempotency cache capacity, in completed write responses.
    void setIdempotencyCacheCapacity(std::size_t capacity);

    /**
     * @brief Where every dispatched request is recorded (#1860).
     *
     * Optional and empty by default, so a test or headless host pays
     * nothing for it. Set once, by `RemoteApiHost`, before any transport
     * starts.
     *
     * Shared ownership rather than a borrowed pointer, not defensively: a
     * dispatch completion carries the log and runs on the message thread,
     * so it can still be queued when the host is destroyed and run
     * afterwards -- declaration order in the host only protects destruction
     * within the host, not work that outlives it, so the `shared_ptr` is
     * what keeps the log alive for as long as something might write to it.
     *
     * Auditing here rather than in each adapter for the same reason scopes
     * are enforced here: two transports would otherwise produce two
     * differently-shaped records of one operation, and a third would
     * produce none. What the adapters record instead is what this can't
     * see -- connections opening, closing, and being refused before they
     * became requests.
     */
    void setAuditLog(std::shared_ptr<RemoteAuditLog> log);
    std::shared_ptr<RemoteAuditLog> auditLog() const;

    /// Install the message-thread diagnostic reader used by read operations.
    void setDiagnosticsSource(std::unique_ptr<class DiagnosticsSource> source);
    void setEngineJobSource(std::shared_ptr<class EngineJobSource> source);

  private:
    Response runProposedSteps(const juce::var& steps, const RequestContext& client);

    struct CachedResponse {
        juce::String key;
        Response response;
    };

    /**
     * @brief Shared gate between queued work and the service's lifetime.
     *
     * A queued job holds a `shared_ptr` to this, never a bare `this`. It
     * takes `mutex` and re-reads `service`: non-null means the service is
     * alive and stays alive for the duration, since `shutdown()` clears the
     * pointer under the same lock and can't complete while a job is
     * running. A raw `this` guarded by a separate flag would leave a window
     * between observing the flag and dereferencing the pointer.
     *
     * The same lock serializes execution. Nearly free on a host with a
     * message thread, where handlers already run only there; on a headless
     * host, where `dispatch` runs inline on the caller's thread, it's what
     * preserves the one-handler-at-a-time guarantee the model requires.
     */
    struct ExecutionState {
        std::mutex mutex;
        RemoteApiService* service = nullptr;
        /// The revision at the moment this state was retired. Work that arrives
        /// afterwards reports it rather than zero, so a cancellation never moves
        /// a client's cursor backwards.
        Revision revisionAtRetirement = INITIAL_REVISION;
    };

    /// Runs @p operation and shapes its reply as the request asked.
    Response execute(const OperationDescriptor& operation, const juce::var& input,
                     const RequestContext& context);
    Response executeFull(const OperationDescriptor& operation, const juce::var& input,
                         const RequestContext& context);

    /**
     * @brief One audit line for a completed dispatch.
     *
     * Records nothing when `log` is null, and nothing about the request's input
     * or its result either way.
     *
     * Static, and takes the log rather than reading `audit_`, because the
     * completion that calls it can outlive this object: it is invoked outside
     * the execution lock, from work that may still be sitting in the message
     * queue after `shutdown()`. Touching a member from there is the one way an
     * audit line could dereference a destroyed dispatcher.
     */
    static void recordAudit(const std::shared_ptr<RemoteAuditLog>& log,
                            const juce::String& operationName, const RequestContext& context,
                            const Response& response);

    std::shared_ptr<ExecutionState> currentState() const;
    void retireState();

    static juce::String idempotencyKey(const RequestContext& context);
    std::optional<Response> cachedResponse(const juce::String& key) const;
    void cacheResponse(const juce::String& key, const Response& response);

    MagdaApi& api_;
    ChangeSource changes_;
    EditStream edits_;
    std::shared_ptr<RemoteJobManager> jobs_ = std::make_shared<RemoteJobManager>();
    std::shared_ptr<class RemoteSessionRecordings> sessionRecordings_;
    std::shared_ptr<std::atomic<Revision>> revision_ =
        std::make_shared<std::atomic<Revision>>(INITIAL_REVISION);
    /// Moves with every change but a selection: what a job stable until completion watches.
    std::shared_ptr<std::atomic<Revision>> contentRevision_ =
        std::make_shared<std::atomic<Revision>>(INITIAL_REVISION);
    /// Set on the executing thread when a handler's own mutation reports a content change.
    bool handlerChangedContent_ = false;
    std::atomic<bool> shutdown_{false};
    std::atomic<bool> projectReplacementInProgress_{false};
    std::atomic<std::uint64_t> projectGeneration_{0};

    /// Retired on shutdown and replaced on project swap, so work queued against
    /// the outgoing project cannot run against the incoming one.
    std::shared_ptr<ExecutionState> state_;
    mutable std::mutex stateMutex_;

    /**
     * The thread currently inside a handler, or a default id when none is.
     *
     * Model listeners fire synchronously from inside a handler's own mutation,
     * so the bridge would otherwise bump the revision again for a change the
     * dispatcher is about to publish. Comparing against the executing thread
     * suppresses exactly those re-entrant callbacks and leaves genuine
     * concurrent UI edits alone.
     */
    std::atomic<std::thread::id> executingThread_;

    mutable std::mutex cacheMutex_;
    std::vector<CachedResponse> cache_;
    std::size_t cacheCapacity_ = 256;

    /// Set before the transports start and cleared on the way out. Guarded
    /// rather than atomic because it is a `shared_ptr`: the point is that a
    /// reader takes an owning copy, which an atomic pointer cannot give it.
    mutable std::mutex auditMutex_;
    std::shared_ptr<RemoteAuditLog> audit_;
    std::unique_ptr<class DiagnosticsSource> diagnostics_;
    std::shared_ptr<class EngineJobSource> engineJobs_;
};

}  // namespace remote
}  // namespace magda
