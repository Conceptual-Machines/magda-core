// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <magda/sdk/audio/BufferView.hpp>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "exec/BandSplitter.hpp"
#include "exec/ChokeGate.hpp"
#include "exec/HandoffRing.hpp"
#include "exec/HitRouter.hpp"
#include "exec/InputTimeline.hpp"
#include "exec/KeyFilter.hpp"
#include "exec/NoteDelayLine.hpp"
#include "exec/PlanBindings.hpp"
#include "exec/PlanLayout.hpp"
#include "exec/PlanValues.hpp"
#include "exec/RenderContext.hpp"
#include "exec/RenderLoad.hpp"
#include "exec/ResidentBuffers.hpp"
#include "param/ParamResolve.hpp"
#include "plan/PlanDiff.hpp"
#include "plan/RenderPlan.hpp"

/**
 * @file PlanExecutor.hpp
 * @brief The reference executor: one plan, one thread, one op at a time.
 *
 * This is not the engine that ships. The parallel executor is, and it
 * renders the same plans through the same ops; this one exists to be
 * obviously correct and is the arbiter when the two disagree. It stays a
 * straight walk of the op vector with no scheduling: ops are already in
 * dependency order, so running them in order is enough.
 *
 * "Through the same ops" is literal: preparing a plan against its bindings,
 * the buffers it renders through, and the body of every op all live here and
 * both executors use them. The parallel executor only replaces the loop,
 * which is why its output is bit-identical to this one's rather than close
 * to it.
 */

namespace magda::engine {

/**
 * @brief A fixed delay on one audio port, in samples.
 *
 * Reads and writes the same block: the input is captured before the delayed
 * output is read back, so a delay whose output shares its input's buffer
 * behaves no differently from one that doesn't.
 */
class AudioDelayLine {
  public:
    void prepare(int numChannels, int delaySamples, int maxBlockSize);
    void process(juce::dsp::AudioBlock<float> block, int numSamples);

    /// Whether a running line could adopt this configuration rather than be
    /// rebuilt. Everything here changes what the ring means, so any
    /// difference means a fresh start.
    bool hasConfiguration(int numChannels, int delaySamples, int maxBlockSize) const {
        return delay_ == delaySamples && ring_.getNumChannels() == numChannels &&
               ring_.getNumSamples() == delaySamples + maxBlockSize;
    }

  private:
    LockedAudioBuffer ring_;
    int delay_ = 0;
    int writePosition_ = 0;
};

/**
 * @brief One block of audio between the two halves of a cut routing loop.
 *
 * The return reads before the send writes, because a return has no
 * dependencies and its send waits on the source track, so what comes out is
 * always the block before (#2612).
 *
 * Audio only. A block of delay makes an audio loop renderable because whatever
 * gain is in the loop scales what goes round, so it dies away; a note carries
 * no gain, so a MIDI loop would send every event round again for ever and no
 * reservation would be large enough. The compiler refuses those instead.
 */
class FeedbackCarry {
  public:
    void prepare(int numChannels, int maxBlockSize);

    /// What the send left last block, into @p block.
    void read(juce::dsp::AudioBlock<float> block, int numSamples) const;
    void write(juce::dsp::AudioBlock<const float> block, int numSamples);

    void clear();

    bool hasConfiguration(int numChannels, int maxBlockSize) const {
        return audio_.getNumChannels() == numChannels && audio_.getNumSamples() == maxBlockSize;
    }

  private:
    LockedAudioBuffer audio_;
};

/**
 * @brief The same delay for one MIDI port.
 *
 * Events move by sample position, and ones falling past the end of a block
 * are held for the next, so storage must cover the whole delay span rather
 * than one block's worth. That span is what kMaxMidiBytesPerPort budgets
 * over -- measured per callback it would vary with the host's block size.
 */
class MidiDelayLine {
  public:
    void prepare(int delaySamples, int capacityBytes);
    void process(const juce::MidiBuffer& in, const NoteFractions& inFractions,
                 juce::MidiBuffer& out, NoteFractions& outFractions, int numSamples);

    /// Whether more has ever been in flight than prepare() reserved room for.
    /// Reported rather than only asserted: past the reservation the buffer
    /// grows on the callback, which a release build would do silently.
    ///
    /// Safe to read while rendering. The per-write asserts only see one
    /// callback's worth (looser than the budget for short callbacks), so
    /// this is where the budget is actually enforced.
    bool hasOverflowed() const {
        return overflowed_.load(std::memory_order_relaxed);
    }

    /// As AudioDelayLine::hasConfiguration. The reservation counts too: a
    /// line whose port now carries more would be adopted with too little room.
    bool hasConfiguration(int delaySamples, int capacityBytes) const {
        return delay_ == delaySamples && capacity_ == capacityBytes;
    }

  private:
    juce::MidiBuffer pending_, scratch_;
    NoteFractions pendingFractions_, scratchFractions_;
    int delay_ = 0;
    /// What prepare() reserved, kept so process() can tell when the
    /// reservation's budget has been exceeded.
    int capacity_ = 0;
    /// Written on the audio thread, read from anywhere. Relaxed both ways:
    /// it orders nothing and guards nothing.
    std::atomic<bool> overflowed_{false};
};

/**
 * @brief How long an edge takes to become the edge that replaced it.
 *
 * Long enough that the step is a slope, short enough that dragging a device
 * around doesn't sound like a fader move. A time rather than a block count,
 * since the executor is block-size invariant everywhere else and a fade
 * lasting longer at 64 samples than at 512 would be the one exception.
 */
inline constexpr double kCrossfadeSeconds = 0.005;

/**
 * @brief The ramp from one side of a changed edge to the other.
 *
 * Equal gain, linearly: the two sides are the same material a moment apart,
 * so they're correlated and sum to full amplitude. A constant-power law
 * (right for uncorrelated material) would bulge in the middle of every
 * device insert.
 *
 * Position is counted off what's left rather than off blocks, so the fade
 * is the same length regardless of callback size, and finishes mid-block
 * rather than waiting for the next boundary.
 */
class CrossfadeRamp {
  public:
    void prepare(int lengthSamples);

    /// Whether a running ramp could adopt this configuration. A different
    /// length is a different fade.
    bool hasConfiguration(int lengthSamples) const {
        return length_ == lengthSamples;
    }

    /// Whether the fade has finished. Safe to read from anywhere, which is
    /// what the thread publishing the next plan asks to know when to let it go.
    bool spent() const {
        return remaining_.load(std::memory_order_relaxed) <= 0;
    }

    /**
     * @brief Write @p numSamples of the fade into @p dest.
     *
     * On the audio thread. @p dest may be the same buffer as @p newSide: every
     * sample is read before the same index is written.
     */
    void process(juce::dsp::AudioBlock<float> dest, juce::dsp::AudioBlock<float> oldSide,
                 juce::dsp::AudioBlock<float> newSide, int numSamples);

  private:
    int length_ = 0;

    /// Samples of fade left. Written on the audio thread, read from the
    /// thread publishing the next plan; relaxed both ways.
    std::atomic<int> remaining_{0};
};

/// How long an output select fades between two inputs (#3081).
inline constexpr double kOutputSelectFadeSeconds = 0.015;

/**
 * @brief Which input an OutputSelect lets through, and the fade when that changes (#3081).
 *
 * Constant power, because the inputs are different material. A switch asked for during a fade
 * waits for it to finish. Audio thread only once prepared.
 */
class OutputSelectFade {
  public:
    void prepare(int lengthSamples);

    bool hasConfiguration(int lengthSamples) const {
        return length_ == lengthSamples;
    }

    /// Starts a fade to @p wanted unless one is running. A select with fewer than the
    /// @p inputs heard before is back on the master at once.
    void retarget(int wanted, int inputs);

    bool fading() const {
        return remaining_ > 0;
    }
    int heard() const {
        return heard_;
    }
    int fadingFrom() const {
        return from_;
    }

    /// The fade from @p oldSide to @p newSide into @p dest, then @p newSide for the rest.
    void process(juce::dsp::AudioBlock<float> dest, juce::dsp::AudioBlock<float> oldSide,
                 juce::dsp::AudioBlock<float> newSide, int numSamples);

  private:
    int length_ = 0;
    int remaining_ = 0;
    int heard_ = 0;
    int from_ = 0;
};

class PlanExecutor {
  public:
    /**
     * @brief Bind a plan to its runtime objects and allocate everything.
     *
     * Off the audio thread. Returns one message per thing the executor
     * can't honour (an unbound op, a plan that fails validation); a plan
     * that fails validation is not prepared at all, and process() renders
     * silence until a good one arrives.
     *
     * @p bindings arrive already prepared for @p context. The executor does
     * not own those objects and must not prepare them itself: they're
     * shared with the epoch still rendering, and preparing a device the
     * audio thread is inside is both a race and a loss of the state a swap
     * exists to keep. Whoever owns them prepares them when made, the one
     * moment nothing can reach them.
     *
     * This is also where everything depending on the bound instances is
     * settled: how many samples each delay holds, and which ports can
     * therefore share a buffer. A plugin changing its reported latency is a
     * re-prepare of the same plan, not a recompile of a new one.
     *
     * @p previous is the executor this one is replacing, if any. Ops the
     * differ matches adopt its state rather than restarting, which keeps a
     * structural edit from cutting off whatever was in flight. Nothing it
     * owns is written to here -- the audio thread is still rendering
     * through it until the swap, so a carried object is shared, never
     * reset, and one that can't be shared is rebuilt beside it instead.
     * @p previous must still be prepared and its plan must still exist,
     * which is why the session holds its own handle on the rendering epoch
     * rather than reaching for whatever is currently published.
     */
    /// @p values is what the plan will render with. The parameter table inside
    /// it sizes the per-op windows, and the op values say which inputs the
    /// model is asking to hear, which is what makes an unbound one worth
    /// reporting (#2612). Null where a caller has neither.
    std::vector<std::string> prepare(const RenderPlan& plan, const PlanBindings& bindings,
                                     const RenderContext& context,
                                     const PlanExecutor* previous = nullptr,
                                     const PlanValues* values = nullptr);

    /**
     * @brief What @p values make audible with nothing bound to it.
     *
     * An input op is compiled whether or not the track is monitoring, so an
     * unbound one is only worth reporting once the model asks to hear it --
     * and that can arrive as values, long after the prepare that bound
     * nothing (#2612). So the session asks again for every set it publishes.
     *
     * Each op is reported once per prepared plan: the switch is flipped once,
     * while values arrive for every fader move. On the publishing thread,
     * like prepare; the audio thread reads none of this.
     */
    std::vector<std::string> reportUnboundInputs(const PlanValues* values);

    /**
     * @brief Publish the panics this plan owes devices it rerouted (#2418).
     *
     * At the swap and nowhere earlier: a plan can still be refused after it
     * prepares, and until it is rendering, the epoch it replaces is -- which
     * must not spend a debt raised for a route it is not the one carrying, or
     * a note played through the old route in that window is never released.
     *
     * @p epoch is this publish's, and rises with every one. Idempotent for a
     * plan published twice, since it writes rather than counts.
     */
    void commitReroutes(std::uint64_t epoch);

    /// Forget the prepared plan and everything sized for it. Off the audio
    /// thread. Every prepare starts here, so a refused plan leaves nothing
    /// behind that could still be rendered.
    void reset();

    /**
     * @brief Render one block into @p output.
     *
     * Audio-thread code: no allocation, no locks, no logging. @p values must
     * have been resolved against the prepared plan; anything else is ignored
     * and the block renders at unity.
     */
    void process(const PlanValues& values, const BlockInfo& block,
                 juce::AudioBuffer<float>& output);

    /**
     * @brief Render one side of block @p sequence (#1898): 0, what may be rendered ahead, or 1,
     *        what the callback runs, into @p output.
     *
     * The same ops process() runs, split where the plan's handoffs split them. The ahead side
     * writes each handoff into the ring entry for @p sequence; the callback side reads that
     * entry back, so the ahead side may run up to the ring's depth of blocks early. Each side
     * resolves only its own parameters and advances only its own modifiers.
     *
     * A plan without its handoffs, or a table without sides or where an op reads the other
     * side's values, is not split: the ahead side marks the block whole and the callback renders
     * all of it, and no later block is rendered ahead until it has. The callback also renders
     * whole a block the ahead side never reached. Returns whether the side ran; the ahead side
     * does not while its entry for @p sequence is unreleased. A block the ahead side passed
     * without rendering hears silence from its handoffs, and is silent altogether when the
     * callback's values cannot split (handoffMisses).
     */
    /// @p underClaim runs on the ahead side once it owns the block, before anything renders;
    /// false abandons the block.
    bool processSide(int side, std::uint64_t sequence, const PlanValues& values,
                     const BlockInfo& block, juce::AudioBuffer<float>& output,
                     const std::function<bool()>& underClaim = {});

    /// What renders the callback's side of processSide across threads (ParallelPlanExecutor).
    class CallbackRenderer {
      public:
        virtual ~CallbackRenderer() = default;
        /// The whole block, as process() renders it.
        virtual void renderWhole(const PlanValues& values, const BlockInfo& block,
                                 juce::AudioBuffer<float>& output) = 0;
        /// The callback side's ops, once its MIDI prefix and parameters are resolved.
        virtual void renderCallbackSide(const PlanValues& values, const BlockInfo& block,
                                        juce::AudioBuffer<float>& output, bool applyValues) = 0;
        /// The ahead side's, likewise, published or given up through finishAheadBlock. False
        /// when the callback's claim stopped it between ops.
        virtual bool renderAheadSide(const PlanValues& values, const BlockInfo& block,
                                     juce::AudioBuffer<float>& output, bool applyValues) = 0;
        /// Callback: renders an op of the ahead side's block in hand on this thread. False when
        /// none is ready.
        virtual bool helpAheadSide() = 0;
    };

    /// The ahead block in hand is done: published when @p rendered, given up otherwise, and the
    /// writer's claim let go. On whichever thread finished its last op (#3366).
    void finishAheadBlock(bool rendered);

    /// Whether the callback is waiting to claim the block the ahead side is writing.
    bool callbackWaiting() const {
        return handoffs_.callbackWaiting();
    }

    /// Null renders the callback's side here, one op after another.
    void setCallbackRenderer(CallbackRenderer* renderer) {
        callbackRenderer_ = renderer;
    }

    /** @brief What the ahead side keeps beside its ops, and the callback resyncs (#3316). */
    class AheadState {
      public:
        virtual ~AheadState() = default;
        /// The ahead side, holding the claim, is about to render @p block split.
        virtual void beginAheadBlock(const BlockInfo& block) = 0;
        /// The callback, holding the claim, has rendered a block whole.
        virtual void renderedWhole() = 0;
        /// Session slots the ahead side plays, which a roll's first block seeds. Any thread.
        virtual bool holdsLaunches() const = 0;
    };

    /// Off the audio thread, before either side renders; null for none.
    void setAheadState(AheadState* state) {
        aheadState_ = state;
    }

    /// Run @p fn holding the ahead side's claim, so the callback is not inside the ahead state.
    /// Off the audio thread, with the ahead side idle: the claim is held only as long as @p fn.
    template <typename Fn> void withAheadClaim(Fn&& fn) {
        while (!handoffs_.claimForWriter())
            std::this_thread::yield();
        fn();
        handoffs_.releaseClaim();
    }

    /// 1 for an op the callback runs, 0 for one that may be rendered ahead.
    int sideOf(OpId op) const {
        return runSide_[static_cast<std::size_t>(op)];
    }

    /// Whether every block rendered ahead has been taken by the callback.
    bool handoffsDrained() const {
        return handoffs_.drained();
    }

    /// Blocks each handoff holds between the two sides. Off the audio thread, before prepare.
    void setRenderAheadDepth(int blocks) {
        renderAheadDepth_ = std::max(blocks, 1);
    }

    /// Tracks whose clips the ahead side renders, sorted: the streams it reads and cues.
    const std::vector<TrackId>& aheadTracks() const {
        return aheadTracks_;
    }

    /// Callback blocks that could not be rendered: the ahead side was inside its ops.
    int handoffMisses() const {
        return handoffMisses_.load(std::memory_order_relaxed);
    }

    /// Times the callback forgot what was rendered ahead and rendered a block itself.
    std::uint64_t handoffDiscards() const {
        return handoffs_.discards();
    }

    /** @brief The callback side's handoff costs since the last take, for the xrun record. */
    struct CallbackTally {
        int wholeBlocks = 0;
        int missedBlocks = 0;
        std::chrono::steady_clock::duration writerWait{};
    };

    /// Callback thread, after its blocks: what they cost, and a fresh tally for the next.
    CallbackTally takeCallbackTally() {
        return std::exchange(callbackTally_, {});
    }

    /** @brief Where one block's render starts, before any op has run. */
    struct BlockStart {
        /// The block as this plan will actually render it: what was asked
        /// for, clipped to what it was prepared for.
        BlockInfo block;

        /// Whether the values belong to this plan. When they don't, every
        /// op renders at unity rather than at whatever the table says.
        bool applyValues = false;

        /// False when there is nothing to render at all: no plan prepared,
        /// or no samples asked for. The output has been cleared either way.
        bool render = false;
    };

    /**
     * @brief Settle what a block is, and clear @p output.
     *
     * Shared with the parallel executor since the two must agree on how
     * much of the block this plan can render and whether the values were
     * resolved against it -- a second copy of that reasoning is a second
     * answer.
     */
    BlockStart beginBlock(const PlanValues& values, const BlockInfo& requested,
                          juce::AudioBuffer<float>& output) const;

    /**
     * @brief Resolve the block's parameters, before any op runs (#2117).
     *
     * On the audio thread, after beginBlock and before anything renders,
     * from both executors: a device reads what its parameters are and the
     * answer has to be there when it does.
     *
     * The table travels with the values, so what makes one applicable makes
     * the other applicable. A table that doesn't belong to this plan leaves
     * every parameter empty rather than resolved against the wrong
     * addresses, handing a device the same window of nothing it would have
     * had before any table was published.
     */
    void resolveParameters(const PlanValues& values, const BlockInfo& block, int only = -1);

    /**
     * @brief Render the MIDI a block has before it has any audio (#2120).
     *
     * On the audio thread, after beginBlock and before resolveParameters,
     * from both executors. Renders every op whose outputs are all MIDI and
     * whose producers are all in that same set -- clip readers, live input
     * queues, the merges that gather them, and the delays on those edges.
     * None of it reads a parameter or audio, so running it early is the
     * same schedule seen from a different place.
     *
     * That buys the one block a note-triggered modifier would otherwise be
     * late by: parameters resolve at the top of a block, so a trigger fired
     * by an op during the walk isn't spent until the next block's resolve,
     * while a trigger read off a MIDI buffer that already exists is spent
     * in this one.
     *
     * MIDI a device makes is not in the prefix and cannot be: an
     * arpeggiator's notes are work that hasn't happened yet at resolve
     * time. A modifier triggered from those is a block late, the same lag
     * an audio trigger has (ModFollower.hpp).
     *
     * The caller must not render these ops again -- they stay in the
     * schedule so their consumers are released as usual, but both executors
     * skip re-running them, since a live input queue rendered twice is a
     * queue read twice.
     */
    void renderMidiPrefix(const PlanValues& values, const BlockInfo& block, int only = -1);

    /// Whether @p op was already rendered by @ref renderMidiPrefix this block.
    bool inMidiPrefix(OpId op) const {
        const auto i = static_cast<std::size_t>(op);
        return i < inMidiPrefix_.size() && inMidiPrefix_[i] != 0;
    }

    /**
     * @brief Render one op of the prepared plan.
     *
     * Every op the engine renders passes through here, from both executors
     * -- what makes their output bit-identical rather than merely close:
     * the arithmetic lives in one place, and scheduling is the only thing
     * the parallel executor changes. Anything that sums does so in compiled
     * order, regardless of what order its inputs arrived in.
     *
     * The caller owes it a schedule: everything this op reads has finished,
     * and nothing that reads what it writes has started; ports share
     * buffers on exactly that promise (see assignBuffers).
     *
     * @p output is touched by Output ops alone. Those accumulate into a
     * buffer every one of them shares, so whoever drives the block runs
     * them itself, in plan order, rather than letting a schedule decide
     * what adds to what first.
     */
    void renderOp(OpId op, const OpValue& value, const BlockInfo& block,
                  juce::AudioBuffer<float>& output);

    /// Where the master's Output op also adds the master's own stereo signal (#3424); null for
    /// none. The caller clears it and points it at each block's samples.
    void setMasterTap(juce::AudioBuffer<float>* tap) {
        masterTap_ = tap;
    }

    /// Where each op's render time goes (#3357); null for an executor that does not play live.
    /// Off the audio thread, before either side renders.
    void setRenderLoad(RenderLoad* load) {
        load_ = load;
    }

    /// Meter ops whose tap the bindings filled. The rest still render; they
    /// just publish nothing, since nothing is reading them.
    int boundMeterCount() const {
        return boundMeterCount_;
    }

    /// Value taps this plan's table found a home for (#2122): a parameter
    /// the table carries, or a modifier the runtime holds. A key the
    /// bindings offered that the table doesn't have isn't one of these and
    /// isn't an error -- it's a host asking about a value this project
    /// doesn't move.
    int boundValueTapCount() const {
        return static_cast<int>(paramTaps_.size() + modTaps_.size());
    }

    /**
     * @brief Take back what this plan no longer publishes (#2122).
     *
     * Off the audio thread, only after the swap that made this plan live.
     * Every tap the bindings offered that this table found no home for is
     * cleared, so a host reads no writes at all rather than a value frozen
     * where the last plan left it.
     *
     * Not a rare case: a lane deleted off a fader takes that fader out of
     * the parameter table, since a mixer value is carried only while
     * something reaches it. Without this the tap would sit at the last
     * automated position under a count that never moves again, which the
     * header tells hosts to read as an engine that has stopped.
     *
     * Called after the swap rather than at prepare, since until the swap
     * the epoch being replaced is still rendering -- a tap cleared while
     * still being written would be counting from one again by the next block.
     */
    void clearUnboundValueTaps();

    /// Modulation taps that took over the detector of the executor they
    /// replaced rather than starting again -- the same thing ModRuntime's
    /// carry buys: an edit during playback doesn't restate a gate the
    /// source never changed.
    int carriedTriggerDetectors() const {
        return carriedTriggerDetectors_;
    }

    /// Detectors no two taps share. Every modulation tap owns its own level
    /// and gate, so this is the number of taps: a track read at both its
    /// points has two, since one detector between them would let a level at
    /// one point work the gate at the other.
    int distinctTriggerDetectors() const {
        std::set<const TriggerDetector*> seen;
        for (const auto& detector : triggerForOp_)
            if (detector != nullptr)
                seen.insert(detector.get());
        return static_cast<int>(seen.size());
    }

    /// Offsets at which a loop wrap reaches downstream devices and controls.
    std::span<const int> inputDelays() const {
        return inputDelays_;
    }

    /// Samples the prepared plan's output is delayed by: what the devices
    /// along its longest path to the output report between them.
    int latencySamples() const {
        return latencySamples_;
    }

    /// Audio and MIDI buffers the prepared plan renders through. One per
    /// output port would always work; sharing is what the assignment pass
    /// is for, so these are how much it saved.
    int audioBufferCount() const {
        return static_cast<int>(audioSlots_.size());
    }
    int midiBufferCount() const {
        return static_cast<int>(midiSlots_.size());
    }

    /// MIDI delay lines that have held more than they reserved room for --
    /// a producer wrote past the budget every reservation is computed from.
    /// Zero on anything that keeps to it.
    int midiDelayOverflows() const {
        int overflows = 0;
        for (const auto& line : midiDelays_)
            overflows += line->hasOverflowed() ? 1 : 0;
        return overflows;
    }

    /// Events the chain note delays dropped for want of room (#3578).
    std::uint32_t noteDelayDrops() const {
        std::uint32_t drops = 0;
        for (const auto& line : noteDelayForOp_)
            if (line != nullptr)
                drops += line->dropped();
        return drops;
    }

    /// Delay lines this executor took over from the one it replaced, rather
    /// than building fresh -- what the differ bought.
    int carriedDelayLines() const {
        return carriedDelayLines_;
    }

    /**
     * @brief Per op of the prepared plan: 1 where a fade is still running.
     *
     * Off the audio thread; the whole of the retirement protocol. The pass
     * compiling the next plan asks this: a fade whose edge has arrived is
     * re-emitted while it says 1 and dropped once it doesn't, so a spent
     * fade leaves at the next publish and nothing on the callback ever
     * removes an op from a plan the audio thread can see.
     */
    std::vector<char> unfinishedCrossfades() const;

    /// Fades still running. What unfinishedCrossfades() counts, for tests.
    int activeCrossfades() const;

    /// Fades this executor took over mid-ramp from the one it replaced,
    /// rather than starting again.
    int carriedCrossfades() const {
        return carriedCrossfades_;
    }

    /// Routing loops whose carry this executor took over from the one it
    /// replaced, rather than restarting them from silence.
    int carriedFeedbackCarries() const {
        return carriedFeedbackCarries_;
    }

    /// Modifiers this executor took over mid-cycle from the one it replaced
    /// -- an LFO that didn't restart because a device was inserted
    /// elsewhere in the project (#2119).
    int carriedModifiers() const {
        return paramSides_[0].mods.carried();
    }

    /// True once a valid plan has been prepared.
    bool isPrepared() const {
        return plan_ != nullptr;
    }

    /**
     * @brief The device properties the prepared plan was prepared for.
     *
     * Readable because anything driving the executor has to agree with it,
     * and the disagreement is silent where it matters: process() renders at
     * most maxBlockSize samples and only asserts otherwise, so a caller
     * sizing blocks from a different context prints the first maxBlockSize
     * samples of each one and silence for the rest -- a bounce full of
     * regular gaps, in release, from a build that passed every test.
     */
    const RenderContext& preparedContext() const {
        return context_;
    }

    /**
     * @brief Whether the table @p values carries fits what was prepared for it.
     *
     * The other half of "applicable" -- the half the plan's fingerprint
     * can't answer, since a link edit changes no op and no plan: a table
     * that gained a parameter, moved one, or grew the room a block gathers
     * contributions in still travels on a values publish, matches the
     * plan's fingerprint, and yet doesn't fit what was allocated for it.
     *
     * Three checks, three ways to not fit. The layout says the parameter at
     * an index is still the one that index was resolved for, which a count
     * can't: a macro dropped from one scope and picked up in another leaves
     * the count alone while moving every device window after it, and the
     * windows are cached here from the table the plan was prepared with.
     * The count says the answers are the right size. The link width says a
     * parameter's contributions all fit, since the block gathers them into
     * room found before it started.
     *
     * Asked here so the publisher and the block reach one answer: the
     * publisher escalates such a publish into a structural one, and a block
     * that meets one anyway renders empty rather than stale or half-applied.
     */
    bool fitsParameters(const PlanValues& values) const {
        return values.params == nullptr ||
               (values.params->layoutFingerprint == paramLayout_ &&
                values.params->size() == paramSides_[0].values.size() &&
                values.params->maxLinksPerParam <=
                    static_cast<int>(paramSides_[0].scratch.size()) &&
                values.params->modifierFingerprint == paramSides_[0].mods.fingerprint());
    }

    /**
     * @brief Whether process() would apply @p values rather than ignore them.
     *
     * The one definition of "applicable", so a caller deciding which table
     * to hand over and the block that reads it can't reach different
     * answers. A matching fingerprint says the table was resolved against
     * this structure; a matching op count says it's all there, which a
     * table assembled halfway can fail while still carrying the right
     * fingerprint. Anything else renders at unity, which is why whatever
     * publishes an epoch checks this before letting it play, not after.
     */
    bool appliesValues(const PlanValues& values) const {
        return plan_ != nullptr && values.planFingerprint == planFingerprint_ &&
               values.ops.size() == plan_->ops.size();
    }

  private:
    /// Where an op's output port keeps its buffer. Ports are flattened in
    /// op order so a PortRef resolves with two array reads and no branching.
    int slotFor(const PortRef& ref) const {
        return portSlots_[static_cast<std::size_t>(portOffsets_[static_cast<std::size_t>(ref.op)] +
                                                   ref.port)];
    }

    /// One audio slot, as an op sees it. Built from the cached channel
    /// pointers rather than the buffer, since making a block out of a
    /// juce::AudioBuffer writes the buffer's isClear flag: two ops reading
    /// the same port at once would be two threads writing one byte, benign
    /// in value but a data race in fact.
    juce::dsp::AudioBlock<float> audioBlock(std::size_t row, int numSamples) const;

    juce::dsp::AudioBlock<float> audioIn(const PortRef& ref, int numSamples) const;
    juce::dsp::AudioBlock<float> audioOut(OpId op, int port, int numSamples) const;

    /// @p in, folded to the tap's width, into the master tap.
    void tapMaster(juce::dsp::AudioBlock<float> in, int numSamples);

    /// An output port as the SDK's view, over the same cached pointer row as audioBlock().
    ConstBufferView audioOutView(OpId op, int port, int numSamples) const;
    const juce::MidiBuffer& midiIn(const PortRef& ref) const;
    juce::MidiBuffer& midiOut(OpId op, int port);

    /// Beside midiIn() and midiOut(): where the note-ons fall inside their
    /// samples (#2741). A writer clears its port's with the buffer.
    const NoteFractions& fractionsIn(const PortRef& ref) const;
    NoteFractions& fractionsOut(OpId op, int port);

    /// Where each device's owed all-notes-off lives, which is the store's
    /// (PlanBindings::deviceMidiPanicEpoch), not this executor's: a debt is
    /// about a retained instrument and outlives every plan the instrument
    /// does. Null for an op with no device bound.
    std::vector<std::atomic<std::uint64_t>*> midiPanicForOp_;

    /// Device ops this plan took a MIDI source away from, resolved at prepare
    /// and written to the store only by @ref commitReroutes.
    std::vector<std::size_t> reroutedOps_;

    /// An instrument that stopped hearing its own track's live input, as a selection moving
    /// off the track does (#1898): owed that input's held keys once, rather than a panic.
    struct HeldRelease {
        EngineMidiSource* source = nullptr;
        OpKey input;
        std::atomic<bool> owed{true};
        juce::MidiBuffer midi;
    };
    std::vector<std::unique_ptr<HeldRelease>> heldReleaseForOp_;

    /// The release @p previous still owes the device @p key, if that device is in it.
    static HeldRelease* owedRelease(const PlanExecutor& previous, const DeviceKey& key);

    /// The source bound to this plan's op of @p kind at @p key, if it has one.
    EngineMidiSource* midiSourceOfKind(OpKind kind, const OpKey& key) const;

    /// Which publish this executor is, or zero for one that never went live.
    /// What decides whose debt it may spend.
    std::uint64_t epoch_ = 0;

    /// Take the panic @p owed carries if it is this epoch's to deliver.
    bool takeOwedPanic(std::atomic<std::uint64_t>* owed) const;

    /// The panic flag beside a MIDI slot (#2418). False for a port the plan
    /// left unconnected, the way midiIn hands back an empty buffer for one.
    bool midiInPanic(const PortRef& ref) const;

    void setMidiOutPanic(OpId op, int port, bool panic);

    /// Whether an op's output port 0 is the buffer one of its inputs
    /// arrived in, so the copy that would fill it has already happened.
    bool writesInPlace(std::size_t op) const {
        return writesInPlace_[op] != 0;
    }

    /// The line an op of this executor's plan drives, for the executor
    /// replacing it to take over. Null where the op drives none.
    const std::shared_ptr<AudioDelayLine>& audioDelayFor(OpId op) const;
    const std::shared_ptr<MidiDelayLine>& midiDelayFor(OpId op) const;
    const std::shared_ptr<CrossfadeRamp>& crossfadeFor(OpId op) const;
    const std::shared_ptr<OutputSelectFade>& outputSelectFor(OpId op) const;
    const std::shared_ptr<FeedbackCarry>& feedbackCarryFor(OpId op) const;

    /// The flag a note gate of this executor's plan keeps, for the executor
    /// replacing it to share. Null where the op is not a note gate.
    const std::shared_ptr<std::atomic<char>>& notePassingFor(OpId op) const {
        return notePassing_[static_cast<std::size_t>(op)];
    }

    const RenderPlan* plan_ = nullptr;

    /// The unbound inputs reportUnboundInputs has already answered for, so a
    /// fader move does not say it again. Publishing thread only.
    std::set<OpId> reportedUnboundInputs_;

    /// PlanBindings::liveSession, kept from the prepare that read it: the
    /// values arrive again without one, and an offline render has nothing to
    /// say about a hardware input at any of them (#2628).
    bool liveSession_ = true;
    RenderContext context_;

    /// The arena. Ports share these where no schedule can want both at
    /// once, worked out in assignBuffers rather than here.
    std::vector<LockedAudioBuffer> audioSlots_;
    std::vector<juce::MidiBuffer> midiSlots_;
    std::vector<NoteFractions> midiFractions_;

    /// All-notes-off beside each MIDI slot, one byte per slot (#2418). Written
    /// by the op that owns the slot, every block, the way its buffer is: there
    /// is no stale flag to clear because nothing reads a slot its producer has
    /// not run.
    std::vector<char> midiSlotPanic_;

    /// Channel pointers into the arena, flattened: slot s, channel c is at
    /// s * numChannels + c, and the row past the last slot is silence_.
    /// Every audio block an op is handed is made from these, so nothing on
    /// the render path touches a juce::AudioBuffer (see audioBlock).
    std::vector<float*> slotChannels_;
    /// Encoded bytes each MIDI buffer can hold without growing, summed
    /// through the MIDI graph at prepare time. Checked in debug where
    /// producers write.
    std::vector<int> midiByteBounds_;
    std::vector<int> portOffsets_;
    std::vector<int> portSlots_;
    std::vector<char> writesInPlace_;

    /// Per op: the delay line it drives, or -1. Ops that need none are the
    /// common case, and a plan with no latency in it allocates nothing here.
    ///
    /// Held by shared pointer because a line can outlive the executor that
    /// built it: the one replacing this takes a reference to every line it
    /// adopts, and the rest go when this does. Nothing else shares them, and
    /// only one epoch renders at a time, so there's an owner to outlive but
    /// no concurrent use to guard against.
    std::vector<int> audioDelayForOp_;
    std::vector<int> midiDelayForOp_;
    std::vector<std::shared_ptr<AudioDelayLine>> audioDelays_;
    std::vector<std::shared_ptr<MidiDelayLine>> midiDelays_;
    int latencySamples_ = 0;
    int carriedDelayLines_ = 0;

    /// Per op: the ramp a Crossfade op runs, or -1. Held by shared pointer
    /// for the same reason the delay lines are: a fade the next plan
    /// re-emits is still running while the audio thread is inside the
    /// executor that owns it, so the one taking over shares it rather than
    /// copying where it had got to. A fade whose two sides don't arrive at
    /// the same latency has no ramp at all and passes the new side through
    /// (see prepare).
    std::vector<int> crossfadeForOp_;
    std::vector<std::shared_ptr<CrossfadeRamp>> crossfades_;
    int carriedCrossfades_ = 0;

    /// Per op: the OutputSelect's fade, shared with the executor it was carried from; null for
    /// every other op.
    std::vector<std::shared_ptr<OutputSelectFade>> outputSelectForOp_;

    /// Whether the master tap is filled at the output select, from the master path, rather
    /// than at the master's Output: what is heard there may be an audition source (#3081).
    bool tapsMasterAtSelect_ = false;

    /// Per op: the carry a FeedbackSend fills or a FeedbackReturn reads, or
    /// -1. Both halves of one cut route index the same carry. Shared with the
    /// executor taking over for the reason the delay lines are: a loop that
    /// survives a recompile should not restart from silence.
    std::vector<int> feedbackForOp_;
    std::vector<std::shared_ptr<FeedbackCarry>> feedbackCarries_;
    int carriedFeedbackCarries_ = 0;

    /// Per op: whether a note gate passed anything last block, or null for an
    /// op that is not one. A gate that stops has to raise an all-notes-off,
    /// since the note-offs for what it already let through will never arrive.
    ///
    /// Shared with the executor taking over rather than copied out of it, the
    /// way a delay line is: prepare runs while the executor it replaces may
    /// still be rendering, so reading its flag would be a race.
    std::vector<std::shared_ptr<std::atomic<char>>> notePassing_;

    /** @brief Where a zone split sent each sounding note. */
    struct ZoneSplitState {
        /// Output mask per (channel, note), so a note-off follows its note-on.
        std::array<std::uint64_t, 16 * 128> routed{};
    };

    /// Per MidiZoneSplit op, else null. Not carried across a swap: a note-off
    /// the new table has no entry for goes to every output instead.
    std::vector<std::unique_ptr<ZoneSplitState>> zoneSplitForOp_;

    /// Per MidiZoneSplit op with variations (#3915), else null. Shared with the executor taking
    /// over by the rack alone, so a chain added or removed does not restart the turns.
    std::vector<std::shared_ptr<HitRouter>> hitRouterForOp_;
    void renderHits(std::size_t op, const OpValue& value, const BlockInfo& block);
    /// The selector a split with variations reads its chains' selector zones at; negative for none.
    float chainSelectorFor(std::size_t op, const OpValue& value) const;

    /// Per BandSplit op, else null. Carried across a swap the way a delay line is, so a moved
    /// plan does not restart the filters from silence.
    std::vector<std::shared_ptr<BandSplitter>> bandSplitForOp_;

    /// Per KeyFilter op, else null; carried across a swap like a band split.
    std::vector<std::shared_ptr<KeyFilter>> keyFilterForOp_;

    /// Per NoteDelay op, else null; carried across a swap, so the notes in flight still land.
    std::vector<std::shared_ptr<NoteDelayLine>> noteDelayForOp_;

    /// Per choked pad fader (#3534), else null; carried across a swap, so a choked pad stays so.
    std::vector<std::shared_ptr<ChokeGate>> chokeForOp_;

    /// The samples a NoteDelay op delays by this block, from its value or its parameter.
    int noteDelaySamplesFor(std::size_t op, const OpValue& value, const BlockInfo& block) const;

    /// Identity of the prepared plan; values not carrying the same one were
    /// resolved against something else and are not applied.
    std::uint64_t planFingerprint_ = 0;

    // Bindings resolved per op, so the audio thread never hashes anything.
    std::vector<EngineDevice*> deviceForOp_;

    /// The outside world behind each InsertSend and InsertReturn op
    /// (#2245). Both halves of one insert hold the same pointer, since a
    /// round trip is one object.
    std::vector<EngineInsert*> insertForOp_;
    std::vector<EngineAudioSource*> audioSourceForOp_;
    /// A ClipAudio op's session source, added through its own scratch so that two tracks
    /// rendering on two threads never share one.
    std::vector<EngineAudioSource*> sessionSourceForOp_;
    std::vector<LockedAudioBuffer> sessionScratch_;
    std::vector<EngineMidiSource*> midiSourceForOp_;

    /// Handed to ops whose input slot the plan left unconnected. Kept
    /// zeroed: nothing writes to it.
    LockedAudioBuffer silence_;
    juce::MidiBuffer noMidi_;
    NoteFractions noFractions_;

    /// Per op: where a Meter op publishes, or null for one nobody reads.
    /// Bound once here so the audio thread never looks a key up.
    std::vector<LevelTap*> meterForOp_;
    std::vector<MeasureTap*> measureForOp_;
    std::vector<TrackInputTap*> trackInputForOp_;
    std::vector<TrackMidiTap*> trackMidiForOp_;
    int boundMeterCount_ = 0;

    /// Where a MergeMidi, MidiNoteGate or ModSource op publishes the MIDI it read, or
    /// nullptr. See PlanBindings::midiTaps.
    std::vector<MidiTap*> midiTapForOp_;

    /// Per op: the watched device and rack outputs its ports are, in midiOutTaps_ (#3798).
    struct MidiOutTap {
        int port = 0;
        MidiTap* tap = nullptr;
        OpId chainFader = INVALID_OP_ID;  ///< Silent while the rack chain it sits in is.
    };
    std::vector<std::vector<MidiOutTap>> midiOutTapsForOp_;
    void tapMidiOut(OpId id, const BlockInfo& block);

    /** @brief One value the block publishes for whoever is drawing it (#2122). */
    struct BoundValueTap {
        /// A ParamId, or an index into the modifier runtime.
        int index = 0;
        ValueTap* tap = nullptr;
        /// For a modifier, which of its readings: kModifierOutput and the ones beside it.
        int reading = kModifierOutput;
    };

    /// Compact rather than one slot per parameter, the difference between
    /// these and the per-op bindings above: a plan has hundreds of ops and
    /// a host binds a good fraction of the meters, while a table has a
    /// parameter per parameter of every device in the project and a host
    /// draws only the few dozen on screen. A vector the length of the table
    /// would be thousands of nulls walked every block to find the few bound
    /// ones.
    ///
    /// Resolved at prepare against the table the plan was prepared with, so
    /// the block never looks a key up, and safe to hold by index for
    /// exactly as long as the windows are -- a table whose layout differs
    /// is refused whole (see fitsParameters).
    std::vector<BoundValueTap> paramTaps_;
    std::vector<BoundValueTap> modTaps_;

    /// The other side of those two: taps the bindings offered that this
    /// table has nowhere to publish from. Kept so the swap can clear them,
    /// the only thing anything does with them.
    std::vector<ValueTap*> unboundTaps_;

    // One clock per distinct input delay, shared by the consumers at that delay.
    // Ahead and callback sides can be rendering different blocks concurrently.
    struct InputTime {
        int delay = 0;
        BlockInfo block;
        std::vector<InputModulation> modulation;
    };
    std::vector<std::size_t> timeForOp_;
    std::vector<int> paramDelays_, inputDelays_;

    /**
     * @brief One side's parameters and modifiers (#1898): index 0 for what may be rendered
     *        ahead, 1 for the callback.
     *
     * A modulation component is wholly one side (ModulationLiveness.hpp), so each side resolves
     * its own share of the table's order into values of its own, and advances its own modifiers
     * through a runtime of its own. The two runtimes hold the same state objects, carried from
     * the executor being replaced so a device insert doesn't restart every LFO (#2119), and each
     * only ever advances the ones on its side.
     */
    struct ParamSide {
        InputTimeline timeline;
        std::vector<SampleHistory<float>> randomHistory;
        std::vector<InputTime> times;
        ResolvedParams delayed;

        /// This block's values, and the room the resolver gathers one parameter's links and
        /// bakes one curve in. Sized at prepare, so filling them allocates nothing.
        ResolvedParams values;
        std::vector<ModContribution> scratch;
        std::vector<ParamSegment> segments;
        ModRuntime mods;
    };
    std::array<ParamSide, 2> paramSides_;

    /// Per op, the side that runs it: 1 when it runs at the callback (PlanHandoff.hpp).
    std::vector<std::uint8_t> runSide_;

    /// Whether the prepared plan carries every handoff its boundary needs.
    bool guarded_ = false;

    HandoffRing handoffs_;
    std::vector<TrackId> aheadTracks_;

    /// What the ahead side's block clears in place of the callback's buffer; nothing reads it.
    LockedAudioBuffer aheadOutput_;
    int renderAheadDepth_ = 1;
    CallbackRenderer* callbackRenderer_ = nullptr;
    AheadState* aheadState_ = nullptr;
    RenderLoad* load_ = nullptr;
    juce::AudioBuffer<float>* masterTap_ = nullptr;

    /// The block the ahead side is rendering, while it is: a Handoff op writes into its entry.
    std::optional<std::uint64_t> aheadBlock_;
    BlockStamp aheadStamp_;

    std::atomic<int> handoffMisses_{0};
    /// Callback thread only.
    CallbackTally callbackTally_;

    /// While the callback renders a block whole after discarding: the ahead side's ops see it as
    /// a jump, and each MIDI handoff ends the notes that crossed it.
    bool discontinuousAhead_ = false;

    /// Per MIDI handoff, what crossed it to the callback; callback thread only. Shared with
    /// the executor taking over, like a delay line, and used by one epoch at a time.
    std::vector<int> crossedForOp_;
    std::vector<std::shared_ptr<CrossedNotes>> crossed_;
    CrossedNotes* crossedFor(std::size_t op) {
        return op < crossedForOp_.size() && crossedForOp_[op] >= 0
                   ? crossed_[static_cast<std::size_t>(crossedForOp_[op])].get()
                   : nullptr;
    }
    void trackCrossing(std::size_t op, const juce::MidiBuffer& midi, bool panic);

    /// Handoff @p op's input into the ahead block's entry; silence when not @p required.
    /// Callback: helps the writer holding @p sequence finish it, idling no later than
    /// @p finishBy. Answers what the block's entry then holds.
    HandoffRing::Published helpWriter(std::uint64_t sequence, const BlockStamp& stamp,
                                      std::chrono::steady_clock::time_point finishBy);
    void writeHandoff(std::size_t op, int numSamples, bool required);

    /// renderOp without the timing.
    void renderOpUntimed(OpId id, const OpValue& published, const BlockInfo& block,
                         juce::AudioBuffer<float>& output);

    /// Every handoff's output slot from @p sequence's entry, or silence when it is not @p ready.
    void deliverHandoffs(std::uint64_t sequence, int numSamples, bool ready);

    /// Which side of this block's table an op, parameter or modifier is on. A table resolved
    /// without a plan has no sides and resolves whole on the first.
    static std::uint8_t sideIn(const std::vector<std::uint8_t>& sides, std::size_t index) {
        return index < sides.size() ? sides[index] : 0;
    }
    ParamSide& sideOfOp(std::size_t op) {
        const auto* table = tableFor(op);
        return paramSides_[table == nullptr ? 0 : sideIn(table->opSide, op)];
    }
    const ParamSide& sideOfOp(std::size_t op) const {
        const auto* table = tableFor(op);
        return paramSides_[table == nullptr ? 0 : sideIn(table->opSide, op)];
    }

    /**
     * @brief Ops that can run before the block's parameters are resolved.
     *
     * Every op whose outputs are all MIDI and whose producers are all in
     * this set: clip readers, live input queues, the merges that gather
     * them, and the delays on those edges -- the MIDI a block has before
     * any audio exists. None of it reads a parameter or audio, so running
     * it first is the same schedule seen from a different place, not a
     * reordering.
     *
     * That buys the one block a note-triggered modifier would otherwise be
     * late by: parameters resolve at the top of a block, so a trigger fired
     * by an op isn't spent until the next block's resolve, while a trigger
     * read off a MIDI buffer that already exists is spent in this one.
     *
     * MIDI a device makes is not in here and cannot be: an arpeggiator's
     * notes are audio-thread work that hasn't happened yet at resolve time.
     * A modifier triggered from those is a block late, the same lag an
     * audio trigger has, documented in the same place.
     */
    std::vector<OpId> midiPrefix_;

    /// Per op: whether it belongs to @ref midiPrefix_, so the block's main
    /// walk leaves alone what the prefix already rendered.
    std::vector<char> inMidiPrefix_;

    /// Per op: the modifiers a ModSource op feeds, or an empty span.
    /// Resolved at prepare from the table's own record of what listens to what.
    std::vector<std::span<const int>> modSourceForOp_;

    /// One block of the source's audio, downmixed to mono, which is what a
    /// detector reads. One per side, since the two may render at once. Sized at prepare.
    std::array<std::vector<float>, 2> detectMono_;

    /// Per follower: what its own detection needs to know about the level
    /// its audio trigger is at, kept out of the modifier states since it
    /// belongs to the source rather than the modifier.
    struct TriggerDetector {
        float envelope = 0.0f;
        bool open = false;
    };

    /// Per ModSource op, indexed the same way the ops are. Held by shared
    /// pointer for the reason the delay lines are: a tap the next plan also
    /// has is the same detector rather than a copy read at some instant,
    /// and only one epoch renders at a time so there's an owner to outlive
    /// and no concurrent use to guard against.
    std::vector<std::shared_ptr<TriggerDetector>> triggerForOp_;

    int carriedTriggerDetectors_ = 0;

    /**
     * @brief The table each side's block resolved against, or null.
     *
     * Set at the top of the block and read by ops that need to name a modifier: a modulation
     * tap runs inside the walk and the values it was given don't reach renderOp. Per side, since
     * the two may render different blocks at once; a whole block sets both.
     */
    std::array<const ParamTable*, 2> blockTables_{};
    /// The values of the block each side is rendering, or null while they do not fit the plan.
    std::array<const PlanValues*, 2> blockValues_{};

    /// The table @p op's side resolved against.
    const ParamTable* tableFor(std::size_t op) const {
        return blockTables_[runSide_[op]];
    }

    /// Settle @ref blockTables_ for side @p only, or both. Called by whichever of the two entry
    /// points runs first, and idempotent, since the prefix needs the answer before the resolve.
    void settleBlockTable(const PlanValues& values, int only);

    /// What the device behind @p window reads this block: one (slot, value)
    /// pair per parameter the table carries for it.
    DeviceParams deviceParams(std::size_t op, const ParamTable::DeviceWindow& window) const {
        const auto* table = tableFor(op);
        if (table == nullptr)
            return {};

        return sideOfOp(op).values.device(window.first, window.count, table->slotsIn(window),
                                          table->drivenIn(window));
    }

    /// Play device op @p id's level curve against its key, and say where the curve is.
    magda::CurveClock playLevelCurve(OpId id, const juce::dsp::AudioBlock<const float>& input,
                                     const juce::dsp::AudioBlock<const float>& sidechain,
                                     const BlockInfo& block, int numSamples);

    /// Read one modulation tap: hand the source's level to the followers
    /// listening to it, and its rises and falls to the triggered ones.
    void renderModSource(OpId id, const BlockInfo& block);

    /**
     * @brief Publish what this block settled, to whoever is watching (#2122).
     *
     * On the audio thread, at the end of the resolve and nowhere else --
     * the moment both numbers exist and the last moment they're still the
     * block's own rather than something a device has since been handed.
     *
     * A block that resolved no table publishes nothing at all, rather than
     * the zeros an empty table would answer with. The values a host is
     * drawing then hold, as they do whenever nothing is rendering --
     * slamming every watched knob to zero for the one block a mismatched
     * table takes to be replaced would be a visible fault reporting an
     * invisible one.
     */
    void publishValueTaps(const ParamTable& table, int only);

    /// Spend the notes in @p midi on the modifiers listening to @p op's track.
    void feedNoteTriggers(std::size_t op, const juce::MidiBuffer& midi, const BlockInfo& block);

    /** @brief The parameters a mixer op reads instead of the published value. */
    struct OpMixerParams {
        /// A fader's volume or a send's level, in dB. Invalid where nothing
        /// reaches the value and the published one stands.
        ParamId gain = INVALID_PARAM_ID;

        /// A fader's pan. Invalid on a send, which has none.
        ParamId pan = INVALID_PARAM_ID;

        /// A rack chain fader's rack chain selector, 0-127.
        ParamId selector = INVALID_PARAM_ID;

        /// A NoteDelay's delay, in milliseconds or a note value's index.
        ParamId noteDelay = INVALID_PARAM_ID;
    };

    /// Per op, resolved at prepare so the audio thread never looks a key up.
    std::vector<OpMixerParams> mixerParamForOp_;

    /// The gains @p op renders with: what the publisher resolved, unless a
    /// lane or a link reaches the value it stands for, in which case what
    /// the block resolved wins. A fader is the one value both layers can
    /// have an opinion about, and the block's is the newer one by exactly
    /// the amount a lane moves inside it.
    OpValue mixerValueFor(std::size_t op, const OpValue& published) const;

    /// Per op: the window of the table a Device op's device reads, resolved
    /// once here so the audio thread never hashes a DeviceKey. Cached from
    /// one table's layout, which is what paramLayout_ below is for.
    std::vector<ParamTable::DeviceWindow> paramWindowForOp_;

    /// Per Device op, the level curve among the device's own modifiers, or -1.
    std::vector<int> levelCurveForOp_;

    /// Identity of the layout those windows were cached from. A table with
    /// another one puts different parameters at the same indices, and the
    /// windows would hand a device its neighbour's slots.
    std::uint64_t paramLayout_ = 0;
};

}  // namespace magda::engine
