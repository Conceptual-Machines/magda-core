// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <span>

#include "exec/RenderContext.hpp"
#include "transport/TransportState.hpp"

/**
 * @file TransportClock.hpp
 * @brief The sample clock: where the timeline is, and how far it moved.
 *
 * The audio device counts samples, the model counts beats, and this is the one
 * place the two meet. It holds an anchor (a position on the timeline, and the
 * sample count at which the cursor was there) and derives everything else from
 * the samples since: the cursor is a function of the sample count, never a sum
 * of per-block steps, so it cannot drift and a block cut in half lands in
 * exactly the same place as the whole one would have.
 *
 * It also decides where a callback stops being one stretch of timeline. A loop
 * wrap is a discontinuity, so the callback is cut at it and each piece is
 * rendered as its own block; ops therefore never see a block that jumps in the
 * middle, and never have to work out which of their samples came from where.
 *
 * Audio thread, one caller. The position it publishes is readable from
 * anywhere.
 */

namespace magda::engine {

/**
 * @brief The clock's state and arithmetic, with nothing published.
 *
 * A value: a copy advances on its own without telling the playhead, launch quantization or a
 * waiting request anything, which is how the render-ahead predicts the blocks to come (#1898).
 * Deterministic in the snapshots and sample counts it is handed.
 */
class ClockCore {
  public:
    /// One stretch of a callback that the timeline runs through in one piece.
    struct Segment {
        BlockInfo block;

        /// Where it begins in the callback's buffer.
        int startSample = 0;

        /// A count-in: the timeline holds at the play position and only the
        /// metronome runs, over @ref count, whether or not it is switched on
        /// (#2949). The monotonic count still advances.
        bool countingIn = false;

        /// The bars counted in, as beats before the play position. Valid only
        /// while @ref countingIn.
        BlockInfo count;

        /// Whether Arrangement takes may consume this segment.
        bool insidePunch = true;

        /// A start held until the session's phase comes round (#3188). The timeline stands
        /// still, as it does stopped.
        bool waitingForPhase = false;
    };

    /// Further out than this, the clock jumps into phase rather than waiting to be nudged.
    static constexpr double kPhaseJumpSeconds = 0.025;

    /// @copydoc TransportClock::advance
    std::span<const Segment> advance(const TransportSnapshot& snapshot, double sampleRate,
                                     int numSamples, const PhaseReference* phase = nullptr,
                                     std::span<const int> inputDelays = {});

    /// Where the cursor is, in beats.
    double positionBeat() const {
        return positionBeat_;
    }
    bool playing() const {
        return playing_;
    }
    /// The generation of the last request applied.
    std::uint64_t generation() const {
        return generation_;
    }
    /// Whether the last advance found a loop too short to be honoured.
    bool overflowedLoop() const {
        return overflowedLoop_;
    }
    bool waitingForPhase() const {
        return phaseWaitLeft_ > 0;
    }
    /// Beats the session is ahead of the cursor at the last measured block; NaN when none was.
    double phaseError() const {
        return phaseError_;
    }
    /// @copydoc TransportClock::monotonicBeat
    double monotonicBeat() const {
        return monotonicBeat_;
    }
    /// @copydoc TransportClock::monotonicSeconds
    double monotonicSeconds() const {
        return monotonicSeconds_;
    }
    /// @copydoc TransportClock::monotonicSamples
    SamplePosition monotonicSamples() const {
        return monotonicSamples_;
    }

  private:
    /// How many pieces one callback may be cut into. A loop shorter than a
    /// block is a stutter effect rather than a mistake, so several wraps in a
    /// callback are rendered rather than refused; past this the loop is shorter
    /// than the render can express and the overflow count says so.
    static constexpr int kMaxSegmentsPerBlock = 32;

    /// The timeline position, in seconds, that @ref samplesSinceAnchor_ counts
    /// from.
    void anchorTo(const TempoMap& tempo, double beat);

    /// Where the cursor would be @p samples after the anchor, in seconds and
    /// in beats. The seconds are the primitive: the anchor is a position in
    /// seconds and the device counts samples, so this is the whole of the
    /// conversion and the beats are that answer read through a tempo map.
    double secondsAfter(std::int64_t samples) const;
    double beatAfter(const TempoMap& tempo, std::int64_t samples) const;

    /// Whole samples from the cursor until the timeline reaches @p beat, so a
    /// cut at the answer lands on or before the beat, never past it. Negative
    /// when it is already behind.
    std::int64_t samplesUntil(const TempoMap& tempo, double beat) const;

    /// Samples through a boundary, so the next segment opens on its far side.
    std::int64_t samplesThrough(const TempoMap& tempo, double beat) const;

    /// Samples of count-in left before the timeline starts to roll.
    std::int64_t countInLeft(const TempoMap& tempo) const;

    /// Add a segment of @p samples of count-in at @p offset in the callback.
    void countSegment(const TempoMap& tempo, std::int64_t samples, int offset);

    void applyRequest(const TransportSnapshot& snapshot);
    void followPhase(const TempoMap& tempo, const PhaseReference& phase);
    void waitSegment(const TempoMap& tempo, std::int64_t samples, int offset);
    void followTempo(const TempoMap& tempo);

    double sampleRate_ = 44100.0;

    std::array<Segment, kMaxSegmentsPerBlock> segments_{};
    int segmentCount_ = 0;

    /// The request that put the cursor where it is. A snapshot carrying this
    /// same generation is a republication, not a new instruction.
    std::uint64_t generation_ = 0;
    std::uint64_t appliedLocateId_ = 0;

    // Samples since the last actual wrap. Negative before the first pass.
    std::int64_t sinceWrap_ = -1;
    std::int64_t wrapPeriod_ = 0;
    bool playing_ = false;
    double anchorSeconds_ = 0.0;
    std::int64_t samplesSinceAnchor_ = 0;

    /// The tempo map the anchor was computed against. A different one means
    /// the seconds under the cursor moved while the beat it stands on did not.
    std::uint64_t tempoFingerprint_ = 0;

    /// Where the cursor is, kept here as well as published because re-anchoring
    /// onto an edited tempo map needs the beat and can no longer ask the map
    /// that produced it.
    double positionBeat_ = 0.0;

    /// A count-in runs its own seconds from @ref countFromBeat_ up to the
    /// cursor, which waits for it.
    bool countingIn_ = false;
    double countFromBeat_ = 0.0;
    std::int64_t samplesCounted_ = 0;

    /// Whether the next block continues the last one.
    bool continuous_ = false;

    /// Whether the last block rolled the timeline, so the next one is not a start.
    bool rolledLast_ = false;

    /// Whether the next block starts at the loop's wrap and nothing else moved the cursor.
    bool wrapped_ = false;

    /// Musical time rolled through since the clock began, never decreasing.
    /// Accumulated from what each playing segment covered rather than derived
    /// from the cursor, which is the only way it survives the wraps and
    /// locates that move the cursor backwards.
    double monotonicBeat_ = 0.0;

    /// The same for wall-clock time, accumulated from the samples. What it
    /// buys is what it refuses: two monotonic beats and a tempo map cannot
    /// produce elapsed seconds, because a map answers where a beat is.
    double monotonicSeconds_ = 0.0;

    /// Samples rolled since the clock began. What the two monotonic faces above
    /// are counted from, and the one coordinate a locate, a wrap, a tempo edit
    /// and a re-anchor all leave alone (#2332).
    SamplePosition monotonicSamples_;

    bool overflowedLoop_ = false;

    /// Set by a request that starts the transport, for the phase to act on once.
    bool startedNow_ = false;
    std::int64_t phaseWaitLeft_ = 0;
    double phaseError_ = std::numeric_limits<double>::quiet_NaN();
};

/**
 * @brief The audio thread's clock: a ClockCore whose position, request and sync point are
 *        published after every advance.
 */
class TransportClock {
  public:
    using Segment = ClockCore::Segment;

    /**
     * @brief Move the cursor over @p numSamples and say what they cover.
     *
     * On the audio thread. The returned segments cover the callback exactly,
     * in order, with no gaps. There is always at least one for a callback with
     * samples in it: a stopped transport renders a block that stands still
     * rather than no block at all.
     *
     * The sample rate arrives per call rather than through a prepare, because
     * everything else about the clock lives on this thread and a rate settled
     * from another one would be a race for the sake of an argument. A rate that
     * has changed re-anchors: the cursor is a position in seconds, which
     * survives it, plus a count of samples, which does not.
     *
     * The span points at storage owned by the clock and is valid until the next
     * call.
     *
     * With @p phase, a start waits for the session's phase and a cursor far out of it jumps in
     * (#3188); the small drift left is the tempo map's to nudge, read off @ref phaseError.
     */
    std::span<const Segment> advance(const TransportSnapshot& snapshot, double sampleRate,
                                     int numSamples, const PhaseReference* phase = nullptr,
                                     std::span<const int> inputDelays = {});

    /// Where the cursor is, in beats. Written on the audio thread, readable
    /// from anywhere: this is what a playhead is drawn from.
    double positionBeats() const {
        return positionBeats_.load(std::memory_order_relaxed);
    }

    /// Whether the transport is rolling, as the clock currently has it.
    bool isPlaying() const {
        return playingPublic_.load(std::memory_order_relaxed);
    }

    /// Whether a start is held for the session's phase. Any thread.
    bool isWaitingForPhase() const {
        return waitingForPhase_.load(std::memory_order_relaxed);
    }

    /// Beats the session is ahead of the cursor, NaN when not measured. Any thread.
    double phaseError() const {
        return phaseError_.load(std::memory_order_relaxed);
    }

    /// The generation of the last request the clock applied. Any thread: a publisher reads it to
    /// tell a request still waiting from one already taken.
    std::uint64_t appliedGeneration() const {
        return appliedGeneration_.load(std::memory_order_acquire);
    }

    /**
     * @brief The cursor and the monotonic count as one block left them. Any
     *        thread.
     *
     * What a launch is quantized against off the audio thread: the boundary is
     * a timeline beat and the request names a monotonic one (#2305). Both faces
     * come from one block, which is the whole point -- a wrap moves the cursor
     * back and leaves the monotonic beat where it was, so a pair taken from two
     * blocks is a whole loop out.
     */
    SyncPoint syncPoint() const;

    /// Musical time the transport has rolled through since the clock began,
    /// in beats that never go backwards. Audio thread, and the domain a
    /// queued launch names its position in (#2300).
    double monotonicBeat() const {
        return core_.monotonicBeat();
    }

    /// Wall-clock time rolled through since the clock began, in seconds that
    /// never go backwards. Audio thread. The domain a run's length is in (#2324).
    double monotonicSeconds() const {
        return core_.monotonicSeconds();
    }

    /// Where the transport has rolled to on its own sample count. Never goes
    /// back, and is not re-anchored by anything that moves the cursor.
    SamplePosition monotonicSamples() const {
        return core_.monotonicSamples();
    }

    /**
     * @brief Callbacks in which a loop was too short to be honoured.
     *
     * A loop of a few samples would wrap more times in one callback than there
     * is room to render separately. The rest of the callback plays straight
     * through instead, and this counts it, because a loop that quietly stopped
     * looping is exactly the kind of thing that gets blamed on the audio
     * device.
     */
    int loopWrapOverflows() const {
        return loopWrapOverflows_.load(std::memory_order_relaxed);
    }

    /// The state that produced what is published, for a copy to run ahead of. Audio thread,
    /// and copied there: nothing orders a read of it on another thread.
    const ClockCore& core() const {
        return core_;
    }

  private:
    /// Publish @p beat beside the monotonic count as one reading.
    void publishSyncPoint(double beat);

    ClockCore core_;

    std::atomic<double> positionBeats_{0.0};
    std::atomic<bool> playingPublic_{false};
    std::atomic<bool> waitingForPhase_{false};
    std::atomic<double> phaseError_{std::numeric_limits<double>::quiet_NaN()};
    std::atomic<std::uint64_t> appliedGeneration_{0};
    std::atomic<int> loopWrapOverflows_{0};

    /// The pair @ref syncPoint answers, published under @ref syncSequence_.
    /// Two words rather than one packed like LaunchTap's, because a monotonic
    /// beat accumulates for the life of the session and neither face can be
    /// given up to fixed point.
    std::atomic<double> syncBeat_{0.0};
    std::atomic<double> syncMonotonicBeat_{0.0};

    /// Odd while the pair above is being written. The reader retries rather
    /// than the writer waiting, which is what keeps the audio thread's side of
    /// this to two stores.
    std::atomic<std::uint64_t> syncSequence_{0};
};

}  // namespace magda::engine
