// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "exec/EngineSession.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <span>
#include <thread>

#include "clip/ClipVoicePool.hpp"
#include "clip/SessionPlayback.hpp"
#include "exec/BlockProfile.hpp"
#include "exec/RenderProbe.hpp"

namespace magda::engine {

namespace {

/// Closes the feed's callback however process() leaves, so a source reached
/// between callbacks reads nothing rather than the last one's samples.
struct ScopedLiveInput {
    explicit ScopedLiveInput(LiveInputFeed& feed) : feed_(feed) {}

    ~ScopedLiveInput() {
        feed_.endCallback();
    }

    ScopedLiveInput(const ScopedLiveInput&) = delete;
    ScopedLiveInput& operator=(const ScopedLiveInput&) = delete;

    LiveInputFeed& feed_;
};

struct ScopedLiveOutput {
    explicit ScopedLiveOutput(LiveOutputFeed& feed) : feed_(feed) {}

    ~ScopedLiveOutput() {
        feed_.endCallback();
    }

    ScopedLiveOutput(const ScopedLiveOutput&) = delete;
    ScopedLiveOutput& operator=(const ScopedLiveOutput&) = delete;

    LiveOutputFeed& feed_;
};

}  // namespace

namespace {

/// How long a publish waits for the callback to play out the blocks rendered ahead.
constexpr auto kRenderAheadDrainLimit = std::chrono::milliseconds(250);
constexpr int kMasterTapChannels = 2;

}  // namespace

AheadRequests EngineSession::aheadRequests(const PreparedRender& render, const BlockInfo& block,
                                           int callbackSamples) const {
    if (renderAhead_ == nullptr || render.launches == nullptr)
        return {};
    const auto perSample =
        block.numSamples > 0 ? block.monotonicBeats.length() / static_cast<double>(block.numSamples)
                             : 0.0;
    return {.slots = render.launches.get(),
            .safeBeat = block.monotonicBeats.start +
                        (perSample * static_cast<double>((renderAheadDepth_ + 1) *
                                                         std::max(callbackSamples, 0))),
            .renderedAhead = block.playing && !block.started};
}

void EngineSession::setRenderAhead(int depth, bool inBackground) {
    renderAheadDepth_ = std::max(depth, 0);
    renderAhead_.reset();
    if (renderAheadDepth_ == 0)
        return;

    renderAhead_ = std::make_unique<RenderAhead>(inBackground, pool_);
    renderAhead_->setDepth(renderAheadDepth_);
    renderAhead_->setRenderLoad(load_);
    if (voices_ != nullptr)
        renderAhead_->setStreamFeed(&voices_->feed());
}

int EngineSession::renderAheadOnce() {
    return renderAhead_ != nullptr ? renderAhead_->renderOnce() : 0;
}

void EngineSession::handRenderAheadEpoch() {
    if (renderAhead_ == nullptr || live_ == nullptr)
        return;

    renderAhead_->setValues(std::make_shared<const PlanValues>(live_->values));
    renderAhead_->setEpoch({.owner = live_,
                            .executor = &live_->executor,
                            .id = live_->epoch,
                            .tracks = live_->executor.reference().aheadTracks(),
                            .launches = live_->launches.get()});
}

EngineSession::Result EngineSession::publish(std::shared_ptr<const RenderPlan> plan,
                                             const RenderContext& context,
                                             const RuntimeStateIds& modelIds, PlanValues values) {
    if (plan == nullptr)
        return {false, {"no plan to publish"}};

    auto prepared = std::make_shared<PreparedRender>(pool_);
    prepared->executor.setRenderAheadDepth(renderAheadDepth_);
    prepared->executor.setRenderLoad(load_);
    prepared->plan = std::move(plan);
    prepared->values = std::move(values);
    prepared->context = context;

    // Sorted already: a std::set of them is ordered by the same operator< the
    // block's lookup uses.
    prepared->takes.assign(modelIds.takes.begin(), modelIds.takes.end());

    // The metronome is prepared against the device, not the plan, so it is
    // shared with the epoch it replaces unless the device changed. Sharing is
    // what keeps a click that is sounding from being cut in half by an edit
    // somewhere else in the project; a new one is built only when the old one
    // was made for a sample rate that no longer applies.
    if (live_ != nullptr && live_->click != nullptr && live_->context == context) {
        prepared->click = live_->click;
    } else {
        prepared->click = std::make_shared<ClickGenerator>();
        prepared->click->prepare(context);
    }

    // Realising early costs nothing if the plan turns out not to prepare: what
    // it created stays in the store, where the next attempt reuses it and the
    // model, not the plan, decides when it goes.
    //
    // The epoch still rendering is handed over so the new one can take on what
    // the differ says survived, rather than starting every delay line empty.
    // Read only: it is live until the swap below, and it is this thread's own
    // handle on it that keeps it alive long enough to be read at all.
    const auto bindings = store_.realise(*prepared->plan, context);
    // The parameter table travels inside the values (#2117), and the executor
    // needs it here rather than at the first block: it is what the per-op
    // windows and the block's own room are sized from. A table published later
    // for the same plan has the same shape by construction, since both were
    // resolved from one model against one plan.
    auto messages = prepared->executor.prepare(*prepared->plan, bindings, context,
                                               live_ == nullptr ? nullptr : &live_->executor,
                                               &prepared->values);
    if (!prepared->executor.isPrepared())
        return {false, std::move(messages)};

    // Values the executor would not apply are refused rather than published,
    // because what it does with them instead is render at unity: the caller
    // would have asked for a fader and got 0 dB, with nothing anywhere saying
    // why. Asked of the executor rather than worked out here, so that the
    // answer cannot differ from the one the block itself will get.
    if (!prepared->executor.appliesValues(prepared->values)) {
        messages.emplace_back(
            "the values published with this plan are not values it can render: they were "
            "resolved against a different plan, or against this one before it was whole. "
            "It is not published, because it would have rendered at unity");
        return {false, std::move(messages)};
    }

    // The epoch's first block renders whole, which seeds them (AheadLaunches).
    if (renderAhead_ != nullptr) {
        static const LaunchHandleTable kNoHandles;
        prepared->launches = std::make_unique<AheadLaunches>(
            handleTable_ != nullptr ? *handleTable_ : kNoHandles,
            prepared->executor.reference().aheadTracks(), handles_, clips_);
        prepared->executor.setAheadState(prepared->launches.get());
    }

    prepared->outputChannels = std::max(1, context.numChannels);
    for (const auto output : prepared->plan->outputOps) {
        if (output < 0 || output >= static_cast<OpId>(prepared->plan->ops.size()))
            continue;
        const auto& route = prepared->plan->ops[static_cast<std::size_t>(output)].hardwareOutput;
        prepared->outputChannels =
            std::max(prepared->outputChannels, std::max(route.leftChannel, route.rightChannel) + 1);
    }
    prepared->segmentOutput.setSize(prepared->outputChannels, 1);
    for (const auto output : prepared->plan->outputOps)
        if (output >= 0 && output < static_cast<OpId>(prepared->plan->ops.size()) &&
            isMasterOutput(prepared->plan->ops[static_cast<std::size_t>(output)]))
            prepared->masterRoute =
                prepared->plan->ops[static_cast<std::size_t>(output)].hardwareOutput;
    prepared->master.prepare(kMasterTapChannels, std::max(1, context.maxBlockSize));
    prepared->segmentMaster.setSize(kMasterTapChannels, 1);
    prepared->executor.setMasterTap(&prepared->segmentMaster);

    // The epoch's values become the ones in flight as well. Matching
    // fingerprints say two tables fit the same structure, which is not the same
    // as saying which of them is newer: republishing a plan whose structure did
    // not change (a latency re-prepare is exactly that) leaves a table from
    // before it still matching, and selecting on compatibility alone would keep
    // choosing it and ignore what this publish carries. Replacing it here is
    // what makes the bundled table the newest thing there is at the moment it
    // goes live.
    values_.nonRealtimeReplace(prepared->values);

    // The panics this plan owes devices it rerouted, written now that nothing
    // can refuse it and before it renders a block. The epoch is what keeps the
    // one still playing from spending them: it is carrying the old route, and
    // a note played through that route between here and the swap is released
    // by this plan rather than by that one (#2418).
    prepared->epoch = ++planEpoch_;
    prepared->executor.commitReroutes(prepared->epoch);

    // The swap. This blocks until the audio thread is out of the block it was
    // in, then hands the previous epoch back here, where its destructor runs.
    // Modelled in specs/tla/plan_swap.
    // The ahead thread lets go of the epoch it renders first: the new one shares that epoch's
    // carried state, and the callback is about to render it. Then the callback plays out what
    // was rendered ahead, since that state is already past it. Not while no callback is attached,
    // and bounded for one that has stopped calling back: what it never played is skipped when it
    // resumes.
    if (renderAhead_ != nullptr && live_ != nullptr) {
        renderAhead_->setEpoch({});
        const auto attached = [this] {
            return callbackRunning_ == nullptr || callbackRunning_->load(std::memory_order_acquire);
        };
        const auto deadline = std::chrono::steady_clock::now() + kRenderAheadDrainLimit;
        while (attached() && !live_->executor.reference().handoffsDrained() &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    published_.nonRealtimeReplace(prepared);

    // Only now: until the swap, the epoch this replaces was the one rendering,
    // and anything the new one took over from it is shared rather than copied.
    // Guarded because the escalation path in publishValues() passes this very
    // set back in.
    if (&modelIds != &lastModelIds_)
        lastModelIds_ = modelIds;
    live_ = std::move(prepared);
    livePlan_ = live_->plan;
    handRenderAheadEpoch();

    // Values this plan has nowhere to publish from, taken back now that it is
    // the one rendering. Here rather than at prepare, because until the swap
    // the epoch being replaced was still writing them, and a tap cleared under
    // it would be counting from one again by its next block (#2122).
    live_->executor.clearUnboundValueTaps();

    if (betweenPlanAndTakesForTest)
        betweenPlanAndTakesForTest();

    // The takes this edit ended (#2465). After the swap, since the edit only
    // counts once its plan is playing.
    closeUnnamedTakes(modelIds);

    // Safe only now: before the swap, everything about to be destroyed was
    // still reachable from the plan the audio thread was rendering. The plan
    // that is live goes in as well, so what it names survives however stale
    // the caller's model IDs turn out to be. The table goes in beside it,
    // because a plan does not name a parameter and the value taps are keyed by
    // one: it is what says which of them the audio thread can now reach.
    store_.releaseDeleted(*livePlan_, modelIds, live_->values.params.get());

    return {true, std::move(messages)};
}

void EngineSession::publishTakes() {
    recording_.publish(std::make_shared<const RecordingTakes>(store_.liveTakes()));
}

void EngineSession::startTake(const TakeKey& key, const RecordTapSettings& settings,
                              const std::function<std::unique_ptr<TakeCapture>(RecordTap&)>& make) {
    // Whatever this key was already recording, closed first. Its tap leaves
    // with it, so the take built below gets a fresh one.
    if (auto displaced = stopTake(key); displaced.take != nullptr)
        closed_.push_back(std::move(displaced));

    auto take = make(store_.realiseTakeTap(key, settings));
    if (take == nullptr)
        return;

    store_.holdTake(key, std::move(take));
    publishTakes();
}

ClosedTake EngineSession::stopTake(const TakeKey& key) {
    deferredTakes_.erase(key);
    auto released = store_.releaseTake(key);
    if (released.take == nullptr)
        return {};

    // The set without it, published before the caller has it. Once this
    // returns the callback is out of the take, so finishing it is safe.
    publishTakes();
    return ClosedTake{key, std::move(released.take), std::move(released.tap)};
}

EngineSession::StopTakeResult EngineSession::stopTakeAfterPostRoll(const TakeKey& key) {
    auto* take = store_.take(key);
    if (take == nullptr)
        return {};

    if (take->requestPostRoll()) {
        deferredTakes_.insert(key);
        return {.deferred = true};
    }

    return {.closed = stopTake(key)};
}

void EngineSession::closeCompletedTakes() {
    std::vector<TakeKey> completed;
    for (const auto& key : deferredTakes_)
        if (const auto* take = store_.take(key); take == nullptr || take->readyToClose())
            completed.push_back(key);

    if (completed.empty())
        return;

    std::vector<ClosedTake> closed;
    closed.reserve(completed.size());
    for (const auto& key : completed) {
        deferredTakes_.erase(key);
        auto released = store_.releaseTake(key);
        if (released.take != nullptr)
            closed.push_back(ClosedTake{key, std::move(released.take), std::move(released.tap)});
    }

    publishTakes();
    for (auto& take : closed)
        closed_.push_back(std::move(take));
}

std::vector<ClosedTake> EngineSession::takeClosedTakes() {
    takeCompletionPending_.store(false, std::memory_order_release);
    closeCompletedTakes();
    return std::exchange(closed_, {});
}

void EngineSession::closeUnnamedTakes(const RuntimeStateIds& modelIds) {
    const auto unnamed = store_.unnamedTakes(modelIds);
    if (unnamed.empty())
        return;

    // All immediate closes out of the store, then one publish: a scene of
    // armed tracks deleted together costs one wait rather than one each.
    std::vector<ClosedTake> closed;
    closed.reserve(unnamed.size());
    for (const auto& key : unnamed) {
        if (deferredTakes_.contains(key))
            continue;
        if (auto* take = store_.take(key); take != nullptr && take->requestPostRoll()) {
            deferredTakes_.insert(key);
            continue;
        }
        auto released = store_.releaseTake(key);
        closed.push_back(ClosedTake{key, std::move(released.take), std::move(released.tap)});
    }

    if (!closed.empty())
        publishTakes();

    for (auto& take : closed)
        closed_.push_back(std::move(take));
}

EngineSession::Result EngineSession::publishValues(PlanValues values) {
    // Nothing playing: there is nothing to check against and nothing rendering
    // them yet, and the plan that arrives next brings its own.
    if (live_ == nullptr) {
        values_.nonRealtimeReplace(std::move(values));
        return {true, {}};
    }

    if (!live_->executor.appliesValues(values))
        return {false,
                {"these values were resolved against a different plan, so they are not "
                 "published: the plan they belong to has to be published with them"}};

    if (live_->executor.fitsParameters(values)) {
        // Asked before the swap and of the values themselves: a switch that
        // makes an input audible arrives here, with no prepare to notice that
        // nothing is bound to it (#2612).
        auto messages = live_->executor.reportUnboundInputs(&values);
        if (renderAhead_ != nullptr)
            renderAhead_->setValues(std::make_shared<const PlanValues>(values));
        values_.nonRealtimeReplace(std::move(values));
        return {true, std::move(messages)};
    }

    // The parameter set changed without the plan changing. See the header: this
    // is a structural publish wearing a mixer-speed call, and the live plan is
    // the plan it is published on.
    auto result = publish(livePlan_, live_->context, lastModelIds_, std::move(values));
    result.messages.emplace_back(
        "the parameters changed shape without the plan changing, so this values publish was "
        "republished as a structural one");
    return result;
}

void EngineSession::publishTransport(TransportSnapshot transport) {
    if (voices_ != nullptr)
        voices_->setTransport(transport.loop, transport.tempo);

    // A tempo or click change lands where nothing was rendered ahead yet, as a knob's does;
    // a request, a loop or a punch is a jump the queued blocks did not predict.
    const auto movesNothing = lastTransport_.request.generation == transport.request.generation &&
                              lastTransport_.loop == transport.loop &&
                              lastTransport_.punch == transport.punch;
    // A start from stopped waits behind the stopped blocks already rendered, about the
    // look-ahead, so its first blocks are rendered ahead too (#3400).
    const auto primesStart = !lastTransport_.request.playing && transport.request.playing &&
                             lastTransport_.loop == transport.loop &&
                             lastTransport_.punch == transport.punch && rendersStartAhead();
    const auto steps = movesNothing || primesStart;
    lastTransport_ = transport;
    if (renderAhead_ == nullptr || !steps) {
        sequenced_.steps.clear();
        sequenced_.steps.push_back({0, std::move(transport)});
    }
    if (renderAhead_ == nullptr) {
        transport_.nonRealtimeReplace(sequenced_);
        return;
    }
    renderAhead_->whileIdle([&] {
        if (steps)
            sequenced_.stepTo(std::move(transport), renderAhead_->firstUnrendered(),
                              renderAhead_->firstPending());
        renderAhead_->setTransport(std::make_shared<const SequencedTransport>(sequenced_));
        transport_.nonRealtimeReplace(sequenced_);
    });
}

bool EngineSession::rendersStartAhead() const {
    // A phase holds the start at the callback, which the ahead side cannot predict.
    return renderAhead_ != nullptr && live_ != nullptr && live_->launches != nullptr &&
           !live_->launches->holdsLaunches() && !followsPhase_.load(std::memory_order_relaxed);
}

void EngineSession::publishClips(std::shared_ptr<const ClipSnapshot> clips) {
    // Both sides of the clip layer, from one call. The callback plays what the
    // snapshot says and the pool opens readers for it, and the two disagreeing
    // is a clip that is audible with nothing to read: exactly the sync problem
    // that keeping one representation was supposed to have made impossible.
    if (voices_ != nullptr)
        voices_->setSnapshot(clips);

    // Handles first: a table naming slots the callback cannot see yet is
    // silent, while a snapshot naming a slot with no handle is a launch the
    // block in between cannot honour.
    //
    // A null snapshot publishes an empty table rather than skipping, or the
    // previous one would keep handles for slots the engine no longer knows.
    static const ClipSnapshot kNothing;
    handleTable_ =
        store_.publishHandles(clips != nullptr ? *clips : kNothing, handles_, requests_, &retired_);

    // A slot of a track rendered ahead came, went or changed hands: its copies follow before the
    // snapshot naming it goes live, with neither side inside them (#3316).
    if (live_ != nullptr && live_->launches != nullptr && handleTable_ != nullptr)
        if (auto reshape = live_->launches->reshapeFor(*handleTable_))
            renderAhead_->whileIdle(
                [&] { live_->executor.withAheadClaim([&] { live_->launches->adopt(*reshape); }); });

    if (renderAhead_ != nullptr)
        renderAhead_->setClips(clips);
    clips_.publish(std::move(clips));
}

void EngineSession::process(int numSamples, juce::AudioBuffer<float>& output,
                            const LiveInputBlock& input, const PhaseReference* phase,
                            juce::AudioBuffer<float>* master) {
    // The executor asserts on a block longer than the plan was prepared for.
    // Here the same number also says how much buffer there is to write into, so
    // it is held to what the caller actually provided rather than trusted: the
    // pieces of a split callback are views onto this, and a view past the end
    // of it is not a wrong answer, it is someone else's memory.
    jassert(numSamples <= output.getNumSamples());
    numSamples = std::min(numSamples, output.getNumSamples());
    render_probe::setRole(render_probe::Role::callback);
    followsPhase_.store(phase != nullptr, std::memory_order_relaxed);
    lastCallback_ = {};

    // Before the clear, and before anything else touches the output: a host may
    // hand the same memory for input and output, and the feed's copy is what
    // makes that the caller's business rather than a silent loss of the take.
    liveInputs_.beginCallback(input, numSamples);
    const ScopedLiveInput scopedInput(liveInputs_);
    const ScopedLiveOutput scopedOutput(liveOutputs_);
    liveOutputs_.beginCallback(output);

    output.clear();
    if (master != nullptr)
        master->clear();

    PublishedRender::ScopedAccess<farbot::ThreadType::realtime> render(published_);

    // Nothing to launch into. Dropped rather than kept: holding a request until
    // a plan appeared would start a clip at whatever moment that turned out to
    // be.
    if (*render == nullptr) {
        requests_.drain([](const LaunchRequest&) {});
        return;
    }

    // The host prepares this width with the plan. Refuse a narrower callback
    // rather than growing the segment view on the realtime thread.
    if (output.getNumChannels() < (*render)->outputChannels) {
        jassertfalse;
        return;
    }

    // A callback of no samples is not a block, so whatever has been asked is
    // still asked at the next real one.
    if (numSamples <= 0)
        return;
    auto& masterTap = (*render)->master;
    const auto tapped = std::min(numSamples, masterTap.getNumSamples());
    masterTap.clear(0, tapped);
    if (load_ != nullptr)
        load_->addBudget(numSamples, (*render)->context.sampleRate);
    lastCallback_.published = std::exchange(lastEpoch_, (*render)->epoch) != (*render)->epoch;

    // Values and plans travel separately and are swapped one after the other,
    // so for the moment between the two the ones in flight can belong to the
    // plan this replaced. The epoch's own are the floor for exactly that
    // window, and the difference between a fader holding its position through a
    // structural edit and jumping to unity for a block.
    //
    // Compatibility is all this can ask. Which of two tables is newer is
    // settled by publish, which replaces the one in flight with the epoch's as
    // it goes live, so anything still matching afterwards arrived after it.
    PublishedValues::ScopedAccess<farbot::ThreadType::realtime> values(values_);
    const auto& table = (*render)->executor.appliesValues(*values) ? *values : (*render)->values;

    PublishedTransport::ScopedAccess<farbot::ThreadType::realtime> sequenced(transport_);
    // The callback's first block decides, as it does for the ahead side's prediction of it.
    const auto* transport = &sequenced->at(blockSequence_);

    // Held for the callback rather than fetched per block: what is being
    // recorded cannot change in the middle of one.
    const RecordingFeed::Reader takes(recording_);

    // One callback is one or more stretches of timeline. It is more than one
    // exactly when a loop wraps inside it, and the pieces are rendered as
    // separate blocks so that nothing downstream has to know a wrap can happen
    // in the middle of a buffer. Everything below the plan is block-size
    // independent already, which is what makes cutting a callback free.
    const auto segments = clock_.advance(*transport, (*render)->context.sampleRate, numSamples,
                                         phase, (*render)->executor.reference().inputDelays());
    const auto callbackEnd = clock_.syncPoint();
    const std::span<const TrackId> renderedAhead =
        renderAhead_ != nullptr
            ? std::span<const TrackId>{(*render)->executor.reference().aheadTracks()}
            : std::span<const TrackId>{};
    for (std::size_t index = 0; index < segments.size(); ++index) {
        const auto& segment = segments[index];
        if (transport->punch.recordingGeneration != punchCaptureGeneration_) {
            punchCaptureEnded_ = false;
            punchCaptureActive_ = false;
        }
        const auto afterPunch = transport->punch.valid() && transport->punch.punchOutEnabled &&
                                !segment.insidePunch &&
                                segment.block.openingBeat() >= transport->punch.endBeat;
        if (transport->punch.recordingRequested && afterPunch)
            punchCaptureEnded_ = true;
        const auto captureWanted = transport->punch.recordingRequested && segment.block.playing &&
                                   !segment.countingIn && !punchCaptureEnded_ &&
                                   (segment.insidePunch || punchCaptureActive_);
        if (captureWanted != punchCaptureActive_ ||
            transport->punch.recordingGeneration != punchCaptureGeneration_) {
            runs_.push({.kind = captureWanted ? SlotRunEvent::Kind::captureBegan
                                              : SlotRunEvent::Kind::captureEnded,
                        .at = segment.block.monotonicSamples.start,
                        .timelineBeat = segment.block.beats.start,
                        .monotonicBeat = segment.block.monotonicBeats.start,
                        .recordingGeneration = transport->punch.recordingGeneration});
            punchCaptureActive_ = captureWanted;
            punchCaptureGeneration_ = transport->punch.recordingGeneration;
        }
        if (transport->punch.recordingRequested && afterPunch)
            punchOutGeneration_.store(transport->punch.recordingGeneration,
                                      std::memory_order_release);
        auto& piece = (*render)->segmentOutput;
        piece.setDataToReferTo(output.getArrayOfWritePointers(), (*render)->outputChannels,
                               segment.startSample, segment.block.numSamples);
        // Held to the tap's room: a caller may pass more than the plan was prepared for.
        const auto tapRoom = std::clamp(tapped - segment.startSample, 0, segment.block.numSamples);
        auto& segmentMaster = (*render)->segmentMaster;
        segmentMaster.setDataToReferTo(masterTap.getArrayOfWritePointers(),
                                       masterTap.getNumChannels(),
                                       tapRoom > 0 ? segment.startSample : 0, tapRoom);

        liveInputs_.beginSegment(segment.startSample, segment.block.numSamples);
        liveOutputs_.beginSegment(segment.startSample, segment.block.numSamples);

        // Before the plan, and over every handle rather than the ones this plan
        // renders: a handle must see each block exactly once and a slot has two
        // sources reading it. What has been asked since the last block is
        // applied in the same pass, ahead of every advance (SessionLauncher.hpp).
        //
        // Before the takes as well, because a take following a slot starts on
        // the sample its launch fired on and that is decided here (#2464).
        // The block's one acquisition of the clips, held while it renders
        // (#2490): a track's two sources play one publish rather than each
        // taking whichever was live when it happened to read. Pinned before
        // the handles advance so a live edit changes a slot's cycle and its
        // material together for this block.
        const ClipSnapshotFeed::BlockScope clips(clips_);
        const LaunchHandleFeed::BlockScope handles(handles_);
        std::optional<ClipStreamFeed::BlockScope> streams;
        if (voices_ != nullptr)
            streams.emplace(voices_->feed(), renderedAhead);
        const auto boundary =
            index + 1 < segments.size()
                ? SlotRunBoundary{.at = segment.block.monotonicSamples.end,
                                  .timelineBeat = segments[index + 1].block.beats.start,
                                  .monotonicBeat = segments[index + 1].block.monotonicBeats.start}
                : SlotRunBoundary{.at = segment.block.monotonicSamples.end,
                                  .timelineBeat = callbackEnd.beat,
                                  .monotonicBeat = callbackEnd.monotonicBeat};
        // A launch from stopped is due at once; held for the phase, it is due on the downbeat.
        if (!segment.waitingForPhase) {
            const auto ahead = aheadRequests(**render, segment.block, numSamples);
            advanceLaunchHandles(handles_, requests_, segment.block, &runs_, clips_.live(),
                                 &boundary, ahead.slots != nullptr ? &ahead : nullptr);
        }

        if (transport->punch.recordingRequested && afterPunch && takes)
            for (const auto& entry : *takes.get())
                if (std::binary_search((*render)->takes.begin(), (*render)->takes.end(), entry.key))
                    entry.take->punchOut();

        // Before the plan and outside it: a take holds the input the device
        // captured, not what the track's chain went on to make of it.
        //
        // The set says which takes exist and the epoch says which may record,
        // and the epoch is the one this block is rendering. So an edit that
        // ended a take stops feeding it on the block that first renders its
        // plan, rather than on whichever later block the publishing thread got
        // the reduced set out by (#2465).
        const auto captureTakes = [&](bool afterPlan) {
            if (!takes)
                return;
            for (const auto& entry : *takes.get()) {
                if (entry.take->capturesAfterPlan() != afterPlan)
                    continue;
                const auto named =
                    std::binary_search((*render)->takes.begin(), (*render)->takes.end(), entry.key);
                if (named || entry.take->capturesPostRoll()) {
                    entry.take->capture(segment.block,
                                        segment.countingIn ||
                                            (entry.take->followsArrangement() &&
                                             transport->punch.recordingRequested && !captureWanted),
                                        transport->loop);
                    if (entry.take->readyToClose())
                        takeCompletionPending_.store(true, std::memory_order_release);
                }
            }
        };
        captureTakes(false);

        const auto reachesPunchOut = transport->punch.recordingRequested &&
                                     transport->punch.valid() && transport->punch.punchOutEnabled &&
                                     segment.insidePunch && !punchCaptureEnded_ &&
                                     segment.block.beats.end >= transport->punch.endBeat;
        const auto punchOutTakes = [&](bool afterPlan) {
            if (takes)
                for (const auto& entry : *takes.get())
                    if (entry.take->capturesAfterPlan() == afterPlan &&
                        std::binary_search((*render)->takes.begin(), (*render)->takes.end(),
                                           entry.key))
                        entry.take->punchOut();
        };
        if (reachesPunchOut) {
            punchOutTakes(false);
            runs_.push({.kind = SlotRunEvent::Kind::captureEnded,
                        .at = segment.block.monotonicSamples.end,
                        .timelineBeat = segment.block.beats.end,
                        .monotonicBeat = segment.block.monotonicBeats.end,
                        .recordingGeneration = transport->punch.recordingGeneration});
            runs_.reached({.at = segment.block.monotonicSamples.end,
                           .timelineBeat = segment.block.beats.end,
                           .monotonicBeat = segment.block.monotonicBeats.end});
            punchCaptureActive_ = false;
            punchCaptureEnded_ = true;
            punchOutGeneration_.store(transport->punch.recordingGeneration,
                                      std::memory_order_release);
        }

        // Where the transport is, for the thread that reads ahead of it. A
        // relaxed store of a double, before the block rather than after: the
        // pool's window starts here, and a clip inside it has until the next
        // round to be given a reader.
        if (voices_ != nullptr)
            voices_->setPosition(segment.block.seconds.start, segment.block.playing);

        // Beside the handles and for the same reason: what gates a track's
        // arrangement is resolved once, before either of its sources renders.
        advanceTrackSections(clips_.sections(), clips_.live(), &handles_, segment.block);
        if (voices_ != nullptr)
            voices_->announceHandBacks(clips_.sections(), segment.block);

        if (renderAhead_ != nullptr) {
            const ProfileScope timed(
                [](auto elapsed) { BlockProfile::addPhase(BlockProfile::CallbackSide, elapsed); });
            (*render)->executor.processSide(1, blockSequence_++, table, segment.block, piece);
            const auto tally = (*render)->executor.takeCallbackTally();
            lastCallback_.wholeBlocks += tally.wholeBlocks;
            lastCallback_.missedBlocks += tally.missedBlocks;
            lastCallback_.writerWait += tally.writerWait;
        } else {
            (*render)->executor.process(table, segment.block, piece);
        }

        // A take of another track's output records what the plan just made of this block (#3632).
        captureTakes(true);
        if (reachesPunchOut)
            punchOutTakes(true);

        ++lastCallback_.blocks;
        lastCallback_.started |= segment.block.started;
        lastCallback_.jumped |= segment.block.playing && segment.block.owesPanic();

        if (captureRing_ != nullptr) {
            captureRing_->writeMidi(input.midi, segment.startSample, segment.block.numSamples);
            captureRing_->write(segmentMaster, segment.block.beats, segment.block.playing,
                                segment.block.monotonicSeconds.start);
        }

        // After the plan and outside it. The metronome is not in the graph: it
        // is never recorded, never routed, and not the master fader's to
        // attenuate. It plays where the master does.
        if ((*render)->click != nullptr) {
            const auto& route = (*render)->masterRoute;
            std::array<float*, kMasterTapChannels> clickPointers{};
            auto clickChannels = 0;
            for (const auto channel : {route.leftChannel, route.rightChannel})
                if (channel >= 0 && channel < output.getNumChannels() &&
                    clickChannels < (*render)->context.numChannels)
                    clickPointers[static_cast<std::size_t>(clickChannels++)] =
                        output.getArrayOfWritePointers()[channel];
            if (clickChannels > 0) {
                juce::AudioBuffer<float> clickOutput(clickPointers.data(), clickChannels, 0,
                                                     output.getNumSamples());
                (*render)->click->render(transport->tempo, transport->click,
                                         segment.countingIn ? segment.count : segment.block,
                                         segment.countingIn, clickOutput, segment.startSample);
            }
        }

        midiClock_.render(segment, transport->midiClock);
    }

    if (master != nullptr)
        for (auto channel = 0; channel < std::min(master->getNumChannels(), kMasterTapChannels);
             ++channel)
            master->copyFrom(channel, 0, masterTap, channel, 0,
                             std::min(tapped, master->getNumSamples()));

    // After the blocks are released, so the ring has room for what the thread renders next.
    if (renderAhead_ != nullptr)
        renderAhead_->advanced(clock_.core(), blockSequence_, numSamples,
                               (*render)->context.sampleRate, (*render)->epoch);
}

}  // namespace magda::engine
