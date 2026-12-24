// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <chrono>
#include <farbot/RealtimeObject.hpp>
#include <functional>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "clip/ClipSnapshotFeed.hpp"
#include "exec/AheadLaunches.hpp"
#include "exec/ParallelPlanExecutor.hpp"
#include "exec/RenderAhead.hpp"
#include "exec/RenderThreadPool.hpp"
#include "exec/RuntimeStateStore.hpp"
#include "io/CaptureRing.hpp"
#include "io/LiveInput.hpp"
#include "io/LiveOutput.hpp"
#include "io/RecordingFeed.hpp"
#include "launch/SessionLauncher.hpp"
#include "transport/ClickGenerator.hpp"
#include "transport/MidiClockOut.hpp"
#include "transport/TransportClock.hpp"

/**
 * @file EngineSession.hpp
 * @brief The live engine: one plan on the audio thread, swapped from another.
 *
 * A published plan is immutable, so a structural change compiles a new one
 * and swaps it in whole. This is where that swap happens, and where the old
 * plan is reclaimed.
 *
 * The rule the swap exists to keep: the audio thread never waits and never
 * destroys. Publishing blocks the publishing thread until the audio thread
 * finishes its current block, and everything the retired epoch owned is
 * destroyed there, on the publishing thread. Nothing on the callback
 * allocates, locks, or frees.
 *
 * Threading contract: one audio thread, one publishing thread. Everything
 * that is not process() runs on a single non-realtime thread and is not
 * synchronised against itself -- the swap primitive only keeps the audio
 * thread out of the publisher's way, not publishers out of each other's. Two
 * threads publishing at once is a race, not a slow path.
 */

namespace magda::engine {

/// Only ever held as a pointer here, and only ever used from the .cpp, so
/// the session does not hand its own includers a thread and a stream pool.
class ClipVoicePool;

/**
 * @brief A take that has stopped, on its way to being a clip (#2465).
 *
 * The recorder, not what it recorded: an audio take and a MIDI take finish into
 * different types, and the key says which one this is.
 *
 * The tap comes with it, because finish() writes to it and an overlay drawn
 * from it has to stand until the clip appears.
 */
struct ClosedTake {
    TakeKey key;
    std::unique_ptr<TakeCapture> take;
    std::unique_ptr<RecordTap> tap;
};

class EngineSession {
  public:
    /**
     * @brief A session rendering on @p pool.
     *
     * Null means every block renders on the audio thread alone (the same
     * executor with one thread instead of many). A host passing a pool does
     * so once: the pool outlives every plan, and must outlive this session,
     * since retired epochs are what release it.
     *
     * @p voices provisions the readers a track's clips play through
     * (#2035); null for a session with no arrangement audio (an offline
     * render reading straight through its files, or a test that publishes
     * no clips). Passed here rather than fed separately because a snapshot
     * has to reach it and the audio thread together, and it needs to know
     * where the transport is.
     */
    explicit EngineSession(RuntimeStateFactory& factory, RenderThreadPool* pool = nullptr,
                           ClipVoicePool* voices = nullptr)
        : store_(factory), pool_(pool), voices_(voices) {}

    /**
     * @brief Render each plan's deterministic side @p depth blocks ahead of the callback on a
     *        thread of its own (#1898); zero renders everything at the callback.
     *
     * Before the first publish, on the publishing thread. @p inBackground false leaves the
     * rendering to @ref renderAheadOnce, for tests.
     */
    void setRenderAhead(int depth, bool inBackground = true);

    /// Where the master's signal goes after each block, without the click (#2311). The
    /// host's, set while no callback runs; null keeps none.
    void setCaptureRing(CaptureRing* ring) {
        captureRing_ = ring;
    }

    /// Where each callback's budget and each op's time go (#3357); the host's, outliving this.
    /// Before the first publish; null keeps none.
    void setRenderLoad(RenderLoad* load) {
        load_ = load;
        if (renderAhead_ != nullptr)
            renderAhead_->setRenderLoad(load);
    }

    /// Whether a callback is attached, the host's, outliving this; null counts it attached. A
    /// publish waits for the callback to play out what was rendered ahead only while one is
    /// (#3677).
    void setCallbackRunning(const std::atomic<bool>* running) {
        callbackRunning_ = running;
    }

    /// One round of the ahead thread's work, where it does not run in the background.
    int renderAheadOnce();

    /// One past the last block the ahead thread has rendered, and the block the callback renders
    /// next. The second is the audio thread's; read it from there, or with the audio stopped.
    std::uint64_t renderedAheadThrough() const {
        return renderAhead_ != nullptr ? renderAhead_->renderedThrough() : 0;
    }
    std::uint64_t nextBlock() const {
        return blockSequence_;
    }

    /// Whether the ahead thread has finished a round begun after the last callback woke it.
    bool renderAheadCaughtUp() const {
        return renderAhead_ == nullptr || renderAhead_->caughtUp();
    }

    /** @brief What the latest callback's blocks were, for the xrun record (#3401). */
    struct CallbackSummary {
        int blocks = 0;
        /// Rendered whole at the callback, ahead tracks included.
        int wholeBlocks = 0;
        int missedBlocks = 0;
        std::chrono::steady_clock::duration writerWait{};
        bool started = false;
        /// A locate while playing; a loop wrap is not one.
        bool jumped = false;
        /// The first callback of a newly published plan.
        bool published = false;
    };

    /// Audio thread, after process().
    const CallbackSummary& lastCallback() const {
        return lastCallback_;
    }

    /// Blocks the live epoch's callback found missing from what was rendered ahead.
    int renderAheadMisses() const {
        return live_ != nullptr ? live_->executor.reference().handoffMisses() : 0;
    }

    /// Times the live epoch's callback forgot what was rendered ahead and rendered itself.
    std::uint64_t renderAheadDiscards() const {
        return live_ != nullptr ? live_->executor.reference().handoffDiscards() : 0;
    }

    /// What came of a publish. `published` false means the plan was refused
    /// and the previous one is still playing; true with messages means it's
    /// live but something in it could not be honoured.
    struct Result {
        bool published = false;
        std::vector<std::string> messages;
    };

    /**
     * @brief Prepare a plan and make it the one the audio thread renders.
     *
     * On the publishing thread. A plan that fails to prepare is not
     * published; the previous one keeps playing.
     *
     * @p modelIds is what the model still holds -- not the same as what the
     * plan uses. Runtime state is kept for everything the model names and
     * destroyed only for what it has lost; retention only ever extends, so
     * a set that has drifted from the published plan costs a dormant object
     * its retirement, never the audio thread a pointer.
     *
     * @p values is what the new plan renders with until publishValues()
     * sends something newer, and is not optional: a plan swap invalidates
     * whatever was in flight, since those values were resolved against the
     * plan being replaced. Without a table of its own the new plan would
     * render at unity for a block or two, and a fader jumping from -20 dB to
     * 0 dB is louder than any click the swap could have made. Values for
     * another plan are refused rather than published, since the executor
     * would decline to apply them and render at unity with no explanation.
     */
    Result publish(std::shared_ptr<const RenderPlan> plan, const RenderContext& context,
                   const RuntimeStateIds& modelIds, PlanValues values);

    /**
     * @brief Newer values for the plan that is playing.
     *
     * On the publishing thread. Values change at mixer speed rather than
     * structural speed, so they travel on their own.
     *
     * The parameter table rides along (#2117) and can change shape without
     * the plan changing: linking a macro for the first time gives it a
     * parameter, and linking one more thing to an already-linked parameter
     * widens the room a block gathers contributions in. Neither shows up in
     * the fingerprint, and neither fits what the live epoch allocated.
     *
     * So a publish of that shape is escalated here into a structural one, on
     * the plan already playing -- a prepare and a swap, the cost of any
     * structural edit, which is what a link edit is: rare, human speed, not
     * something to make a block pay for. The alternative is a table nothing
     * can render, with a project's parameters quietly ceasing to follow the
     * model.
     *
     * Values belonging to another plan are refused rather than escalated,
     * since republishing the live plan with them would just refuse them a
     * second time, one layer further in.
     */
    Result publishValues(PlanValues values);

    /**
     * @brief Tempo, loop, metronome and where the transport has been asked
     *        to be, as one value.
     *
     * On the publishing thread. Travels on its own for the same reason
     * values do: a tempo edit, a loop drag and a locate all happen while the
     * plan they apply to keeps playing.
     *
     * Nothing is published by default, so a session that has never seen one
     * renders stopped at the beginning at 120 bpm rather than refusing to run.
     */
    void publishTransport(TransportSnapshot transport);

    /**
     * @brief What every track plays, resolved (#2034).
     *
     * On the publishing thread, on its own like values and the transport:
     * moving a clip is not a topology change and must not compile a plan.
     * The clip snapshot it replaces is destroyed here, on this thread.
     *
     * Its seconds were derived through a tempo map, so a tempo edit
     * publishes both -- a snapshot compiled against the previous map would
     * place every clip at the seconds that map gave it.
     */
    void publishClips(std::shared_ptr<const ClipSnapshot> clips);

    /// The feed clip sources read. Handed to a source when created, and
    /// owned here because it outlives every plan those sources are bound
    /// into: a structural recompile must not cost a track the clips it was
    /// playing.
    ClipSnapshotFeed& clipFeed() {
        return clips_;
    }

    /// The feed session sources read their handles from (#2301). Owned here
    /// for the same reason as the clip feed: a structural recompile must not
    /// stop a clip that is sounding. Published by publishClips().
    LaunchHandleFeed& launchHandleFeed() {
        return handles_;
    }

    /**
     * @brief Where a launch is asked for, from off the audio thread (#2305).
     *
     * Ask through a `LaunchRequestQueue::Gesture`: everything inside its scope
     * reaches the audio thread together, so a scene launches on one sample.
     * A request names a slot, so asking for one that has gone does nothing.
     */
    LaunchRequestQueue& launchRequests() {
        return requests_;
    }

    /**
     * @brief Where @p key's state is published for the UI, or null (#2303).
     *
     * Both the lookup and the pointer belong to the publishing thread, exactly
     * as valueTap() does: the next publishClips() that stops naming the slot
     * destroys the tap on that thread, with nothing deferring it, so a pointer
     * cached and read from a paint or animation thread is a use-after-free
     * waiting for a clip edit. Fetch it here, use it before returning to the
     * message loop, and ask again after every publish.
     */
    const LaunchTap* launchTap(const SlotKey& key) const {
        return store_.launchTap(key);
    }

    /**
     * @brief The handle for @p key, or null. Tests and diagnostics only.
     *
     * State belongs to @ref launchTap and changes to @ref launchRequests; a
     * handle is advanced on the audio thread, so reading one here races the
     * callback.
     */
    const LaunchHandle* launchHandle(const SlotKey& key) const {
        return store_.findHandle(key);
    }

    /** @brief The run identity a slot take can safely follow, if published. */
    std::optional<SlotRunTarget> slotRunTarget(const SlotKey& key) {
        const auto incarnation = store_.launchIncarnation(key);
        if (!incarnation)
            return std::nullopt;
        return SlotRunTarget{.handles = &handles_, .key = key, .incarnation = *incarnation};
    }

    /**
     * @brief Render @p numSamples. On the audio thread.
     *
     * The transport decides what stretch of timeline that is -- the caller
     * only says how many samples the device wants. A callback that a loop
     * wraps inside renders as two blocks back to back, and neither straddles
     * the wrap.
     *
     * @p input is what the device just captured (#2459), read by the live
     * sources an armed or monitoring track compiles. Default for a host with
     * no inputs and for every offline render, where the ops are not compiled
     * at all.
     *
     * Renders silence until a plan is published, and the cursor stands
     * still while it does: the sample rate is only settled when a plan is
     * prepared, and a clock with no idea how long a sample lasts would be
     * inventing a position, not reporting one.
     *
     * @p output must include the context channels and every callback channel
     * named by the published plan; a narrower buffer is cleared and refused.
     *
     * @p phase is an external session's beat for this block, which the clock follows (#3188).
     *
     * @p master, if given, gets the master's own stereo signal, whichever channels it plays to.
     */
    void process(int numSamples, juce::AudioBuffer<float>& output, const LiveInputBlock& input = {},
                 const PhaseReference* phase = nullptr, juce::AudioBuffer<float>* master = nullptr);

    /**
     * @brief The feed a live source reads its block from.
     *
     * The host builds LiveAudioInput and LiveMidiInput against this and binds
     * them through RuntimeStateFactory::createAudioInput / createMidiInput;
     * process() narrows it to each block as it goes. One per session rather
     * than one per source, since every input op reads the same callback.
     *
     * Prepare it when the audio device opens, with the channels and block size
     * that device delivers: the feed copies each callback's input, and the room
     * for that copy cannot be taken while a callback is running. An unprepared
     * feed reads silence and counts what it could not hold.
     */
    LiveInputFeed& liveInputs() {
        return liveInputs_;
    }

    /// The feed a live hardware insert adds its send to, narrowed per block like
    /// @ref liveInputs (#2279).
    LiveOutputFeed& liveOutputs() {
        return liveOutputs_;
    }

    /**
     * @brief Where take @p key publishes its pass, or null (#2463).
     *
     * On the publishing thread. A tap leaves with the take that writes it, so
     * ask again after each publish rather than holding on to the pointer.
     */
    const RecordTap* takeTap(const TakeKey& key) const {
        return store_.takeTap(key);
    }

    /**
     * @brief Record @p key, through a take built against a tap made here
     *        (#2465).
     *
     * On the publishing thread. The session owns both from here, outside every
     * plan: arming a track compiles a plan, but a recording in flight is
     * history rather than topology, and no recompile moves it.
     *
     * @p make builds the recorder against the tap it is handed, rather than
     * the caller building one and passing it in. Anything @p key was already
     * recording is closed first and takes that key's tap with it, so the tap
     * to build against does not exist until then. The displaced take leaves
     * through @ref takeClosedTakes.
     *
     * Registering the take's @ref TakeCapture::stream with a RecordThread is
     * the caller's, and so is unregistering it after @ref stopTake.
     *
     * A take is fed only while the live plan's model IDs name its key, so
     * arming is what makes one record: this says what exists, and the epoch
     * says what may record into it.
     */
    void startTake(const TakeKey& key, const RecordTapSettings& settings,
                   const std::function<std::unique_ptr<TakeCapture>(RecordTap&)>& make);

    /**
     * @brief Take it back out of the callback's set and hand it over.
     *
     * On the publishing thread. Returns once nothing can reach it, which is
     * what makes finishing it safe. Empty for a key nothing is recording.
     */
    ClosedTake stopTake(const TakeKey& key);

    struct StopTakeResult {
        ClosedTake closed;
        bool deferred = false;
    };

    /** @brief Close after an audio take's positive-adjustment post-roll. */
    StopTakeResult stopTakeAfterPostRoll(const TakeKey& key);

    /**
     * @brief Takes an edit closed, and forget them (#2465).
     *
     * A publish whose model IDs stopped naming a take: the arm switched off,
     * the input taken away, the track deleted. Each is already out of the
     * callback's set, so whoever collects it can finish it, and what was
     * recorded up to the edit becomes a clip instead of being dropped.
     *
     * Kept until asked for rather than dropped, like @ref takeRetiredRuns:
     * one per edit that ended a recording.
     */
    std::vector<ClosedTake> takeClosedTakes();

    /// Whether the callback has a deferred take ready to collect.
    bool takeCompletionPending() const {
        return takeCompletionPending_.load(std::memory_order_acquire);
    }

    /// Current output graph latency, on the publishing thread.
    int latencySamples() const {
        return live_ == nullptr ? 0 : live_->executor.latencySamples();
    }

    /// Where the transport is, in beats. Readable from any thread; what a
    /// playhead is drawn from.
    double positionBeats() const {
        return clock_.positionBeats();
    }

    /// Whether a start is held for an external session's phase. Any thread.
    bool isWaitingForPhase() const {
        return clock_.isWaitingForPhase();
    }

    /// Beats an external session is ahead of the cursor, NaN when not measured. Any thread.
    double phaseError() const {
        return clock_.phaseError();
    }

    /// The generation of the last transport request the callback applied. Any thread.
    std::uint64_t appliedTransportGeneration() const {
        return clock_.appliedGeneration();
    }

    std::uint64_t punchOutGeneration() const {
        return punchOutGeneration_.load(std::memory_order_acquire);
    }

    /// The cursor and the monotonic count as one block left them, which is what
    /// a quantized launch is resolved against off the audio thread (#2305).
    SyncPoint syncPoint() const {
        return clock_.syncPoint();
    }

    /**
     * @brief The run edges the launcher publishes, for the capture (#2464).
     *
     * Drained on the publishing thread by SessionCapture. Outside every epoch
     * beside the request lane it answers: a launch made while a plan was
     * compiling still has its edge reported when the new one is live.
     */
    SlotRunQueue& slotRuns() {
        return runs_;
    }

    /**
     * @brief Ends no block could stamp, and forget them (#2464).
     *
     * A slot retired while it was sounding: publishClips() drops the handle,
     * and the run it was playing ends there rather than at whatever the next
     * thing to notice happens to be. Hand each to SessionCapture::apply. On the
     * publishing thread, like the publish that produced them.
     *
     * Kept until asked for rather than dropped like a full lane: one per slot
     * deleted while it played, which is a user's edit and not a rate.
     */
    std::vector<SlotRunEvent> takeRetiredRuns() {
        return std::exchange(retired_, {});
    }

    /// Callbacks in which a loop was too short to render as separate blocks.
    int loopWrapOverflows() const {
        return clock_.loopWrapOverflows();
    }

    /**
     * @brief The one window in a publish a test can stand a callback in.
     *
     * Called on the publishing thread after the plan is live and before the
     * takes the edit ended leave the callback's set. Everything else about the
     * two is a wait, and a wait cannot be observed from outside; this is a gap,
     * and it is the gap the eligibility gate exists to make harmless, so a
     * regression for it has to be able to hold the publisher here.
     *
     * Empty otherwise, at one null check per publish.
     */
    std::function<void()> betweenPlanAndTakesForTest;

    /// Runtime objects the store owns right now. On the publishing thread.
    std::size_t runtimeObjectCount() const {
        return store_.size();
    }

    /**
     * @brief Where @p key's value is published, or nullptr (#2122).
     *
     * What a host collects after asking for a value through
     * RuntimeStateFactory::valuesToTap(). What it hands back is where a knob
     * under modulation, a modifier editor, and a touch or latch gesture all
     * draw from.
     *
     * Both the lookup and the pointer belong to the publishing thread as a
     * lifetime rule, not a convention: the next publish can destroy the tap
     * outright, on that thread, with nothing deferring reclamation. A cached
     * pointer read from a paint or animation thread is a use-after-free
     * waiting for an edit -- fetch it here, use it before returning to the
     * message loop, and ask again after every publish.
     *
     * See RuntimeStateStore::valueTap() for what null means, which is not
     * the same as the tap being unbound.
     */
    ValueTap* valueTap(const ParamKey& key) const {
        return store_.valueTap(key);
    }

    /// The level behind one Meter op (#2570).
    LevelTap* meterTap(const OpKey& key) const {
        return store_.meterTap(key);
    }

    /// The measurement beside a TrackMeter op (#3502).
    MeasureTap* measureTap(const OpKey& key) const {
        return store_.measureTap(key);
    }

    /// A track's input as a take records it, when that input is another track (#3632).
    TrackInputTap* trackInputTap(TrackId trackId) const {
        return store_.trackInputTap(liveInputMeterKey(trackId));
    }

    /// The MIDI another track hands @p trackId, through its MIDI input (#3797).
    TrackMidiTap* midiInputTap(TrackId trackId) const {
        return store_.trackMidiTap(midiInputRouteKey(trackId));
    }

    /// The MIDI @p senderId's MIDI Out hands another track (#3797).
    TrackMidiTap* midiOutTap(TrackId senderId) const {
        return store_.trackMidiTap(midiOutRouteKey(senderId));
    }

    /// Every device slot's meter, by the device it measures (#2570).
    template <typename Visit> void forEachDeviceMeter(Visit&& visit) const {
        store_.forEachDeviceMeter(std::forward<Visit>(visit));
    }

    /// Every rack's meter, by the rack it measures (#2649).
    template <typename Visit> void forEachRackMeter(Visit&& visit) const {
        store_.forEachRackMeter(std::forward<Visit>(visit));
    }

    /// Every note tap, by the key of the MIDI op it watches (#2669).
    template <typename Visit> void forEachNoteOnTap(Visit&& visit) const {
        store_.forEachNoteOnTap(std::forward<Visit>(visit));
    }

    /// Every device's and rack's MIDI output, by where it is (#3798).
    template <typename Visit> void forEachMidiOut(Visit&& visit) const {
        store_.forEachMidiOut(std::forward<Visit>(visit));
    }

    /**
     * @brief The device at @p key, or null.
     *
     * Shared so a caller can hold it while a publish evicts it. Call on the
     * publishing thread.
     */
    std::shared_ptr<EngineDevice> device(DeviceKey key) const {
        return store_.device(key);
    }

    /// Values the live plan found somewhere to publish from -- not the
    /// number of taps the store holds, since a key the parameter table does
    /// not carry has a tap that is never written through. On the publishing
    /// thread.
    int boundValueTapCount() const {
        return live_ == nullptr ? 0 : live_->executor.boundValueTapCount();
    }

    /// The plan currently published, or null. On the publishing thread.
    std::shared_ptr<const RenderPlan> livePlan() const {
        return livePlan_;
    }

    /**
     * @brief Fades of the live plan that have not finished, by its OpIds.
     *
     * On the publishing thread; what insertCrossfades needs before the next
     * plan is compiled: a fade whose edge has arrived is re-emitted while
     * still running and dropped once it is not. Empty when nothing is
     * published.
     */
    std::vector<char> unfinishedCrossfades() const {
        return live_ == nullptr ? std::vector<char>{} : live_->executor.unfinishedCrossfades();
    }

  private:
    /// The callback's set, rebuilt from the store. Waits for the block the
    /// callback is in, so a take this drops is safe to close afterwards.
    void publishTakes();

    /// Close the takes @p modelIds has stopped naming, into
    /// @ref takeClosedTakes.
    void closeUnnamedTakes(const RuntimeStateIds& modelIds);

    /// Move completed deferred takes out of the callback feed.
    void closeCompletedTakes();

    /**
     * @brief One epoch: a plan, the executor prepared for it, and the
     * values it was published with.
     *
     * The executor points into the plan, so the three are retired together,
     * never separately. `values` is a floor rather than the current
     * reading: whatever publishValues() has sent since is used when it
     * belongs to this plan, and this is what the epoch renders with until
     * then -- an epoch never renders without values resolved for it.
     *
     * The device properties and metronome ride along for the same reason:
     * both are settled against a context, and the only safe moment is while
     * building an epoch nothing is rendering yet. The metronome is shared
     * with the epoch it replaces whenever the context hasn't changed, so a
     * click that is sounding isn't cut off by a structural edit.
     */
    struct PreparedRender {
        explicit PreparedRender(RenderThreadPool* pool) : executor(pool) {}

        std::shared_ptr<const RenderPlan> plan;
        ParallelPlanExecutor executor;

        /// Which publish this is (@ref planEpoch_).
        std::uint64_t epoch = 0;
        PlanValues values;
        RenderContext context;
        std::shared_ptr<ClickGenerator> click;

        /// Preallocated channel-pointer storage for a callback's timeline segments.
        juce::AudioBuffer<float> segmentOutput;
        int outputChannels = 0;

        /// The master's own signal for a callback, and the view each segment's tap writes (#3424).
        LockedAudioBuffer master;
        juce::AudioBuffer<float> segmentMaster;
        /// Where the master plays, which the click follows.
        HardwareOutputRoute masterRoute;

        /// The takes the model named when this plan was published, sorted
        /// (#2465). Here rather than beside the recording feed so that one
        /// edit is one boundary: the block that first renders this plan is the
        /// first block that stops feeding a take the edit ended, whatever the
        /// publishing thread has got round to since the swap.
        std::vector<TakeKey> takes;

        /// What the ahead side renders this plan's session tracks from (#3316), or null.
        std::unique_ptr<AheadLaunches> launches;
    };

    using PublishedRender =
        farbot::RealtimeObject<std::shared_ptr<PreparedRender>,
                               farbot::RealtimeObjectOptions::nonRealtimeMutatable>;
    using PublishedValues =
        farbot::RealtimeObject<PlanValues, farbot::RealtimeObjectOptions::nonRealtimeMutatable>;
    using PublishedTransport =
        farbot::RealtimeObject<SequencedTransport,
                               farbot::RealtimeObjectOptions::nonRealtimeMutatable>;

    RuntimeStateStore store_;

    /// The threads every epoch renders on, or null for a session rendering
    /// on the audio thread alone. Not owned, shared across epochs: threads
    /// are made once and a structural edit is not a reason to remake them.
    RenderThreadPool* pool_ = nullptr;

    /// Where the readers behind a track's clips come from, or null. Not
    /// owned or swapped: a property of the session, like the clip feed, and
    /// a structural edit must not cost a track the readers it was playing
    /// through.
    ClipVoicePool* voices_ = nullptr;

    PublishedRender published_;
    PublishedValues values_;
    PublishedTransport transport_;
    /// The last one published and the steps queued blocks still need, publishing thread only.
    TransportSnapshot lastTransport_;
    SequencedTransport sequenced_;

    /// Not swapped with a plan and not keyed to one: what a track plays is a
    /// property of the model, and a structural edit is not a reason to lose it.
    ClipSnapshotFeed clips_;

    /// Where the audio thread finds a slot's handle. Travels with the clips.
    LaunchHandleFeed handles_;

    /// What has been asked of those handles and not applied yet. Outside every
    /// epoch, like the feed it is read beside: a request made while a plan was
    /// being compiled is still a request when the new one is live.
    LaunchRequestQueue requests_;

    /// What came of them: where each run began and ended, for the capture.
    SlotRunQueue runs_;

    /// Ends this thread stamped rather than a block: a slot retired while it
    /// was sounding (@ref takeRetiredRuns).
    std::vector<SlotRunEvent> retired_;

    /// The cursor. Not published and not swapped: it's where the timeline
    /// is, a property of the session rather than of any plan, and a plan
    /// swap must not move it.
    TransportClock clock_;
    /// What the clock ports have been told, which a plan swap leaves alone for the same reason.
    MidiClockOut midiClock_;
    std::atomic<std::uint64_t> punchOutGeneration_{0};
    bool punchCaptureActive_ = false;
    bool punchCaptureEnded_ = false;
    std::uint64_t punchCaptureGeneration_ = 0;

    /// The callback's live input, narrowed per block. Outside every epoch for
    /// the same reason the clock is: what the device captured is a property of
    /// the callback, not of the plan rendering it.
    LiveInputFeed liveInputs_;
    LiveOutputFeed liveOutputs_;

    /// The takes that input is written to. Outside every epoch beside it, and
    /// for the same reason.
    RecordingFeed recording_;

    /// Takes an edit ended, until someone collects them (@ref takeClosedTakes).
    std::vector<ClosedTake> closed_;
    std::set<TakeKey> deferredTakes_;
    std::atomic<bool> takeCompletionPending_{false};

    /// Whether a start from stopped renders its first blocks ahead (#3400). Publishing thread.
    bool rendersStartAhead() const;

    /// Set by the callback: the transport follows an external phase (Link).
    std::atomic<bool> followsPhase_{false};

    // Audio thread only.
    CallbackSummary lastCallback_;
    std::uint64_t lastEpoch_ = 0;

    /// What the model held at the last publish. Kept so a values publish
    /// escalated into a structural one has a set to publish with; retention
    /// only ever extends, so the worst a stale set can cost is a dormant
    /// object its retirement.
    RuntimeStateIds lastModelIds_;

    /// This thread's own handle on the rendering epoch. Held because the
    /// next publish prepares against it: the differ needs the plan it was
    /// built for, and whatever survives is shared with it rather than
    /// copied out. Replaced after the swap, which is where the epoch it
    /// displaces is destroyed, on this thread.
    std::shared_ptr<PreparedRender> live_;
    std::shared_ptr<const RenderPlan> livePlan_;

    /// Which publish the live epoch is, counted from one. What says whose
    /// owed MIDI panic an executor may spend (PlanExecutor::commitReroutes).
    std::uint64_t planEpoch_ = 0;

    /// The ahead side's thread and how far ahead it renders, or null with everything at the
    /// callback.
    std::unique_ptr<RenderAhead> renderAhead_;
    CaptureRing* captureRing_ = nullptr;
    RenderLoad* load_ = nullptr;
    const std::atomic<bool>* callbackRunning_ = nullptr;
    int renderAheadDepth_ = 0;

    /// The callback's count of the blocks it has rendered, which numbers each block's
    /// handoff entries. Audio thread.
    std::uint64_t blockSequence_ = 0;

    /// What the ahead thread renders against: the live epoch, once it is live.
    void handRenderAheadEpoch();

    /// The handle table the store last published, which a plan's copies are made from.
    std::shared_ptr<const LaunchHandleTable> handleTable_;

    /// Where @p render's slots rendered ahead take the requests drained in @p block of a
    /// callback of @p callbackSamples: past what the ahead side can have rendered, with a
    /// callback to spare for a tempo rise (#3316). Empty without them.
    AheadRequests aheadRequests(const PreparedRender& render, const BlockInfo& block,
                                int callbackSamples) const;
};

}  // namespace magda::engine
