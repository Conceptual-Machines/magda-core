// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "transport/TransportClock.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace magda::engine {
namespace {

constexpr double kBeatEpsilon = 1.0e-9;

}  // namespace

void ClockCore::anchorTo(const TempoMap& tempo, double beat) {
    anchorSeconds_ = tempo.beatToTime(beat);
    samplesSinceAnchor_ = 0;
    tempoFingerprint_ = tempo.fingerprint();
    positionBeat_ = beat;
}

double ClockCore::secondsAfter(std::int64_t samples) const {
    return anchorSeconds_ + static_cast<double>(samples) / sampleRate_;
}

double ClockCore::beatAfter(const TempoMap& tempo, std::int64_t samples) const {
    return tempo.timeToBeat(secondsAfter(samples));
}

std::int64_t ClockCore::samplesUntil(const TempoMap& tempo, double beat) const {
    // Rounded down, so a cut here lands on or before the position and never a
    // sample past it: the loop's wrap relies on that, since a cursor past the
    // end reads as one put there on purpose (#2691). The epsilon keeps a
    // boundary a rounding error short of a whole sample from landing one early.
    const auto now = secondsAfter(samplesSinceAnchor_);
    const auto target = tempo.beatToTime(beat);
    return static_cast<std::int64_t>(std::floor((target - now) * sampleRate_ + kSampleEpsilon));
}

std::int64_t ClockCore::countInLeft(const TempoMap& tempo) const {
    const auto length = tempo.beatToTime(positionBeat_) - tempo.beatToTime(countFromBeat_);
    return static_cast<std::int64_t>(std::floor((length * sampleRate_) + kSampleEpsilon)) -
           samplesCounted_;
}

void ClockCore::countSegment(const TempoMap& tempo, std::int64_t samples, int offset) {
    auto& segment = segments_[static_cast<std::size_t>(segmentCount_++)];

    // The timeline stands still, as a stopped block does, so nothing on it plays.
    const auto beat = beatAfter(tempo, samplesSinceAnchor_);
    const auto seconds = secondsAfter(samplesSinceAnchor_);
    auto& block = segment.block;
    block.numSamples = static_cast<int>(samples);
    block.playing = false;
    block.beats = {beat, beat};
    block.seconds = {seconds, seconds};
    block.sampleRate = sampleRate_;
    block.continuous = continuous_;
    block.started = false;
    block.tempo = &tempo;

    // The count's own seconds, which end on the cursor.
    const auto countStart =
        tempo.beatToTime(countFromBeat_) + (static_cast<double>(samplesCounted_) / sampleRate_);
    const auto countEnd = countStart + (static_cast<double>(samples) / sampleRate_);
    auto& count = segment.count;
    count = block;
    count.playing = true;
    count.beats = {tempo.timeToBeat(countStart), tempo.timeToBeat(countEnd)};
    count.seconds = {countStart, countEnd};

    // Time still passes, so what is due when the count ends is due then.
    block.monotonicBeats.start = monotonicBeat_;
    monotonicBeat_ += count.beats.end - count.beats.start;
    block.monotonicBeats.end = monotonicBeat_;
    block.monotonicSeconds.start = monotonicSeconds_;
    monotonicSeconds_ += static_cast<double>(samples) / sampleRate_;
    block.monotonicSeconds.end = monotonicSeconds_;
    block.monotonicSamples.start = monotonicSamples_;
    monotonicSamples_ += SampleDuration{samples};
    block.monotonicSamples.end = monotonicSamples_;
    count.monotonicBeats = block.monotonicBeats;
    count.monotonicSeconds = block.monotonicSeconds;
    count.monotonicSamples = block.monotonicSamples;

    segment.startSample = offset;
    segment.countingIn = true;
    segment.insidePunch = true;
    segment.waitingForPhase = false;

    samplesCounted_ += samples;
    continuous_ = true;
    rolledLast_ = false;
}

std::int64_t ClockCore::samplesThrough(const TempoMap& tempo, double beat) const {
    const auto now = secondsAfter(samplesSinceAnchor_);
    const auto target = tempo.beatToTime(beat);
    return static_cast<std::int64_t>(std::ceil((target - now) * sampleRate_ - kSampleEpsilon));
}

// A seqlock: the reader retries, so the audio thread's side is two stores and
// never a wait. The fences are what stop the pair being published before it is
// written, and what stop the reader's loads being hoisted over the count.
void TransportClock::publishSyncPoint(double beat) {
    const auto writing = syncSequence_.load(std::memory_order_relaxed) + 1;

    syncSequence_.store(writing, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    syncBeat_.store(beat, std::memory_order_relaxed);
    syncMonotonicBeat_.store(core_.monotonicBeat(), std::memory_order_relaxed);

    syncSequence_.store(writing + 1, std::memory_order_release);
}

SyncPoint TransportClock::syncPoint() const {
    for (;;) {
        const auto before = syncSequence_.load(std::memory_order_acquire);
        if ((before & 1U) != 0U)
            continue;

        const SyncPoint point{syncBeat_.load(std::memory_order_relaxed),
                              syncMonotonicBeat_.load(std::memory_order_relaxed)};

        std::atomic_thread_fence(std::memory_order_acquire);
        if (syncSequence_.load(std::memory_order_relaxed) == before)
            return point;
    }
}

void ClockCore::applyRequest(const TransportSnapshot& snapshot) {
    const auto& request = snapshot.request;
    if (request.generation == generation_)
        return;

    generation_ = request.generation;

    const auto wasPlaying = playing_;
    const auto wasAt = positionBeat_;

    playing_ = request.playing;

    countingIn_ = request.playing && request.countInBeats > 0.0;

    // A carried locate this clock already took is not taken again.
    const bool locates =
        request.locate && (request.locateId == 0 || request.locateId != appliedLocateId_);
    if (locates && request.locateId != 0)
        appliedLocateId_ = request.locateId;

    // A locate moves the cursor. A count-in leaves it where it is and counts
    // the bars before it, so nothing else on the timeline sounds (#2949).
    // Everything else leaves the anchor alone rather than re-deriving the
    // position it already has.
    if (locates || countingIn_) {
        // A locate is honoured as it was asked for, loop or no loop. The loop
        // is somewhere the timeline returns to when it gets there, not a pen: a
        // playhead put down at bar 40 with a two-bar loop enabled plays bar 40,
        // which is what the user pointed at.
        const auto target = locates ? request.positionBeat : wasAt;
        anchorTo(snapshot.tempo, target);

        countFromBeat_ = target - request.countInBeats;
        samplesCounted_ = 0;

        // Arriving somewhere else is a jump.
        if (std::abs(target - wasAt) > kBeatEpsilon) {
            continuous_ = false;
            wrapped_ = false;
        }
    }

    // As is starting. Stopping where the cursor already was is neither, and
    // neither is a request that only repeated what the transport was already
    // doing.
    if (playing_ && !wasPlaying) {
        continuous_ = false;
        wrapped_ = false;
    }

    startedNow_ = playing_ && !wasPlaying;
    if (!playing_)
        phaseWaitLeft_ = 0;
}

void ClockCore::followPhase(const TempoMap& tempo, const PhaseReference& phase) {
    const auto quantum = phase.quantum;
    if (quantum <= 0.0)
        return;

    const auto wrap = [quantum](double beats) {
        return beats - quantum * std::floor(beats / quantum);
    };
    const auto secondsPerBeat = 60.0 / tempo.bpmAt(positionBeat_);

    // A start rolls when the session reaches the phase the cursor stands at, never more than a
    // bar later; one that joins jumps to a session up to half a bar past it. A count-in keeps its
    // own start, and drift from it is caught below.
    if (startedNow_ && !countingIn_) {
        const auto wait = wrap(wrap(positionBeat_) - wrap(phase.beat));
        phaseError_ = std::numeric_limits<double>::quiet_NaN();
        if (phase.joinsOnStart && wait > quantum / 2.0) {
            anchorTo(tempo, positionBeat_ + (quantum - wait));
            phaseWaitLeft_ = 0;
            return;
        }
        const auto samples = std::llround(wait * secondsPerBeat * sampleRate_);
        const auto bar = std::llround(quantum * secondsPerBeat * sampleRate_);
        phaseWaitLeft_ = samples >= bar ? 0 : samples;
        return;
    }

    if (!playing_ || countingIn_ || phaseWaitLeft_ > 0) {
        phaseError_ = std::numeric_limits<double>::quiet_NaN();
        return;
    }

    // Positive when the session is ahead, within half a bar either way.
    auto error = wrap(phase.beat - positionBeat_);
    if (error >= quantum / 2.0)
        error -= quantum;

    if (std::abs(error) * secondsPerBeat > kPhaseJumpSeconds) {
        anchorTo(tempo, positionBeat_ + error);
        continuous_ = false;
        wrapped_ = false;
        error = 0.0;
    }
    phaseError_ = error;
}

void ClockCore::waitSegment(const TempoMap& tempo, std::int64_t samples, int offset) {
    auto& segment = segments_[static_cast<std::size_t>(segmentCount_++)];
    const auto beat = beatAfter(tempo, samplesSinceAnchor_);
    const auto seconds = secondsAfter(samplesSinceAnchor_);
    auto& block = segment.block;
    block.numSamples = static_cast<int>(samples);
    block.playing = false;
    block.beats = {beat, beat};
    block.seconds = {seconds, seconds};
    block.monotonicBeats = {monotonicBeat_, monotonicBeat_};
    block.monotonicSeconds.start = monotonicSeconds_;
    monotonicSeconds_ += static_cast<double>(samples) / sampleRate_;
    block.monotonicSeconds.end = monotonicSeconds_;
    block.monotonicSamples.start = monotonicSamples_;
    monotonicSamples_ += SampleDuration{samples};
    block.monotonicSamples.end = monotonicSamples_;
    block.sampleRate = sampleRate_;
    block.continuous = continuous_;
    block.started = false;
    block.tempo = &tempo;

    segment.startSample = offset;
    segment.countingIn = false;
    segment.insidePunch = true;
    segment.waitingForPhase = true;

    phaseWaitLeft_ -= samples;
    continuous_ = true;
    rolledLast_ = false;
}

void ClockCore::followTempo(const TempoMap& tempo) {
    if (tempo.fingerprint() == tempoFingerprint_)
        return;

    // The cursor keeps its beat and gives up its seconds: an edit to the tempo
    // track moves when a beat happens, not which beat is playing. Continuity
    // survives it, so this is not a jump, and a source reading the timeline has
    // nothing to re-derive that the block's own beats do not already tell it.
    anchorTo(tempo, positionBeat_);
}

std::span<const ClockCore::Segment> ClockCore::advance(const TransportSnapshot& snapshot,
                                                       double sampleRate, int numSamples,
                                                       const PhaseReference* phase,
                                                       std::span<const int> inputDelays) {
    segmentCount_ = 0;
    overflowedLoop_ = false;

    if (sampleRate > 0.0 && sampleRate != sampleRate_) {
        anchorSeconds_ += static_cast<double>(samplesSinceAnchor_) / sampleRate_;
        samplesSinceAnchor_ = 0;
        sampleRate_ = sampleRate;
    }

    const auto& tempo = snapshot.tempo;

    applyRequest(snapshot);
    followTempo(tempo);
    if (phase != nullptr)
        followPhase(tempo, *phase);
    else
        phaseError_ = std::numeric_limits<double>::quiet_NaN();
    startedNow_ = false;

    if (numSamples <= 0)
        return {};

    if (!playing_) {
        const auto beat = beatAfter(tempo, samplesSinceAnchor_);

        const auto seconds = secondsAfter(samplesSinceAnchor_);

        auto& segment = segments_[0];
        segment.block.numSamples = numSamples;
        segment.block.playing = false;
        segment.block.beats.start = beat;
        segment.block.beats.end = beat;
        segment.block.seconds.start = seconds;
        segment.block.seconds.end = seconds;
        segment.block.monotonicBeats.start = monotonicBeat_;
        segment.block.monotonicBeats.end = monotonicBeat_;
        segment.block.monotonicSeconds.start = monotonicSeconds_;
        segment.block.monotonicSeconds.end = monotonicSeconds_;
        segment.block.monotonicSamples.start = monotonicSamples_;
        segment.block.monotonicSamples.end = monotonicSamples_;
        segment.block.sampleRate = sampleRate_;
        segment.block.continuous = continuous_;
        segment.block.started = false;
        segment.block.tempo = &tempo;
        segment.startSample = 0;
        segment.countingIn = false;
        segment.insidePunch = true;
        segment.waitingForPhase = false;

        segmentCount_ = 1;
        continuous_ = true;
        rolledLast_ = false;
        positionBeat_ = beat;
        return {segments_.data(), 1};
    }

    auto remaining = numSamples;
    auto offset = 0;

    while (remaining > 0) {
        if (phaseWaitLeft_ > 0) {
            const auto samples = std::min(static_cast<std::int64_t>(remaining), phaseWaitLeft_);
            waitSegment(tempo, samples, offset);
            offset += static_cast<int>(samples);
            remaining -= static_cast<int>(samples);
            if (phaseWaitLeft_ == 0)
                continuous_ = false;
            continue;
        }

        // The callback is cut where the count-in ends, and the timeline starts
        // from there: a start, not a continuation of the count.
        if (countingIn_) {
            if (const auto left = countInLeft(tempo); left > 0) {
                const auto samples = segmentCount_ + 1 == kMaxSegmentsPerBlock
                                         ? static_cast<std::int64_t>(remaining)
                                         : std::min(static_cast<std::int64_t>(remaining), left);
                countSegment(tempo, samples, offset);
                offset += static_cast<int>(samples);
                remaining -= static_cast<int>(samples);
                continue;
            }

            countingIn_ = false;
            continuous_ = false;
        }

        const auto looping = snapshot.loop.valid();
        auto untilLoopEnd = looping ? samplesUntil(tempo, snapshot.loop.endBeat)
                                    : std::numeric_limits<std::int64_t>::max();

        // The loop catches a cursor that reached its end, and only that one:
        // one already beyond it was put there, and dragging it back would be
        // ignoring where it was put.
        // A cursor put down on the end itself did not reach it either (#3685).
        const auto cursorBeat = beatAfter(tempo, samplesSinceAnchor_);
        const auto putDownOnEnd =
            !continuous_ && !wrapped_ && cursorBeat >= snapshot.loop.endBeat - kBeatEpsilon;
        const auto insideLoop =
            looping && !putDownOnEnd && cursorBeat <= snapshot.loop.endBeat + kBeatEpsilon;

        // Back to the top before anything is rendered, so no samples are ever
        // taken from past the end.
        if (insideLoop && untilLoopEnd <= 0) {
            anchorTo(tempo, snapshot.loop.startBeat);
            wrapped_ = continuous_;
            continuous_ = false;
            untilLoopEnd = samplesUntil(tempo, snapshot.loop.endBeat);
        }

        auto samples = static_cast<std::int64_t>(remaining);

        // A tempo section boundary is not cut at. It used to be, so that the
        // block's own straight line stayed honest and so that a modifier
        // reading one bpm per block read the right one; placement goes through
        // the map now (#2336) and a modifier reads the beats the block covers
        // (#2340), so nothing is left that a section boundary inside a block
        // would be wrong for. A tempo change is not a jump either: audio flows
        // straight through one and the block carries on continuous.
        //
        // Clamped from inside the loop only. From outside it the count is
        // negative and would cut a callback that is not looping at all; from
        // inside, it can still be zero, for a loop so short that its end is not
        // a sample away from its start even after wrapping. That zero is what
        // routes such a loop into the fallback below rather than letting it
        // render straight through uncounted.
        if (insideLoop)
            samples = std::min(samples, untilLoopEnd);

        if (!continuous_) {
            sinceWrap_ = wrapped_ ? 0 : -1;
            wrapPeriod_ = wrapped_ ? untilLoopEnd : 0;
        }

        const auto punchValid = snapshot.punch.valid();
        const auto untilPunchIn = punchValid && snapshot.punch.punchInEnabled
                                      ? samplesThrough(tempo, snapshot.punch.startBeat)
                                      : std::int64_t{0};
        const auto untilPunchOut = punchValid && snapshot.punch.punchOutEnabled
                                       ? samplesThrough(tempo, snapshot.punch.endBeat)
                                       : std::int64_t{1};
        const auto beforePunch = punchValid && snapshot.punch.punchInEnabled && untilPunchIn > 0;
        const auto afterPunch = punchValid && snapshot.punch.punchOutEnabled && untilPunchOut <= 0;
        if (beforePunch)
            samples = std::min(samples, untilPunchIn);
        else if (!afterPunch && punchValid && snapshot.punch.punchOutEnabled)
            samples = std::min(samples, untilPunchOut);

        // Delayed playheads may use only spare segments. Reserve the current
        // segment, every remaining real wrap and any punch cuts on each pass.
        // Without this, an optional cut could trigger the loop overflow recovery
        // and move the transport even when the loop is longer than the callback.
        if (sinceWrap_ >= 0 && wrapPeriod_ > 0 && !inputDelays.empty()) {
            std::int64_t wraps = 0;
            if (insideLoop && untilLoopEnd < remaining) {
                // The loop or tempo may have changed since the last wrap.
                // The two sample distances round separately. Reserve against
                // the shorter possible pass so a fractional edge cannot cost a wrap.
                const auto span = untilLoopEnd - samplesUntil(tempo, snapshot.loop.startBeat);
                const auto period = std::max<std::int64_t>(1, span - 1);
                wraps = 1 + (remaining - 1 - untilLoopEnd) / period;
            }
            const int punchCuts =
                punchValid ? snapshot.punch.punchInEnabled + snapshot.punch.punchOutEnabled : 0;
            const auto required = (1 + wraps) * (1 + punchCuts);
            if (segmentCount_ + required < kMaxSegmentsPerBlock) {
                for (const int delay : inputDelays) {
                    // A wrap already in flight still arrives after looping is
                    // disabled. Never schedule a new pass beyond that arrival.
                    const auto left = delay - sinceWrap_;
                    if (left > 0)
                        samples = std::min(samples, 1 + (left - 1) % wrapPeriod_);
                }
            }
        }

        // Both boundaries were just moved past if they were behind, so a whole
        // segment is left. What is not left is room to keep cutting: past the
        // last slot, and for a loop too short to have a sample in it, the rest
        // of the callback plays straight through and the overflow is counted.
        auto overflowed = false;
        if (samples < 1 || segmentCount_ + 1 == kMaxSegmentsPerBlock) {
            overflowed = samples < remaining;
            if (overflowed)
                overflowedLoop_ = true;
            samples = remaining;
        }

        auto& segment = segments_[static_cast<std::size_t>(segmentCount_++)];
        segment.block.numSamples = static_cast<int>(samples);
        segment.block.playing = true;
        segment.block.beats.start = beatAfter(tempo, samplesSinceAnchor_);
        segment.block.beats.end = beatAfter(tempo, samplesSinceAnchor_ + samples);
        segment.block.seconds.start = secondsAfter(samplesSinceAnchor_);
        segment.block.seconds.end = secondsAfter(samplesSinceAnchor_ + samples);

        // Accumulated from the segment rather than read off the cursor: these
        // are the quantities a wrap must not take back, and the cursor is about
        // to be moved by one.
        segment.block.monotonicBeats.start = monotonicBeat_;
        monotonicBeat_ += segment.block.beats.end - segment.block.beats.start;
        segment.block.monotonicBeats.end = monotonicBeat_;

        // From the samples, not the beats: a rate change re-anchors the cursor
        // and this carries straight on (#2324).
        segment.block.monotonicSeconds.start = monotonicSeconds_;
        monotonicSeconds_ += static_cast<double>(samples) / sampleRate_;
        segment.block.monotonicSeconds.end = monotonicSeconds_;

        // The samples themselves, which is what the seconds above are counted
        // from and what everything else here is an interpretation of. Kept
        // rather than divided back out of them: a rate change makes the two no
        // longer one conversion apart, and this side of it is the one that did
        // not move (#2332).
        segment.block.monotonicSamples.start = monotonicSamples_;
        monotonicSamples_ += SampleDuration{samples};
        segment.block.monotonicSamples.end = monotonicSamples_;

        segment.block.sampleRate = sampleRate_;

        segment.block.continuous = continuous_;
        segment.block.started = !rolledLast_;
        segment.block.wrapped = wrapped_;
        segment.block.tempo = &tempo;
        segment.startSample = offset;
        segment.countingIn = false;
        segment.waitingForPhase = false;
        rolledLast_ = true;
        segment.insidePunch = !beforePunch && !afterPunch;

        if (sinceWrap_ >= 0)
            sinceWrap_ += samples;
        samplesSinceAnchor_ += samples;
        offset += static_cast<int>(samples);
        remaining -= static_cast<int>(samples);
        continuous_ = true;
        wrapped_ = false;

        // Rendering straight through left the cursor past the loop end, which
        // is where a cursor that was put there deliberately also sits, and the
        // guard above cannot tell them apart. Put it back at the top: an
        // overflow costs this callback its wrapping, and without this it would
        // cost every callback after it too, because the loop would never catch
        // the cursor again.
        if (overflowed && snapshot.loop.valid()) {
            anchorTo(tempo, snapshot.loop.startBeat);
            wrapped_ = continuous_;
            continuous_ = false;
        }
    }

    positionBeat_ = beatAfter(tempo, samplesSinceAnchor_);
    return {segments_.data(), static_cast<std::size_t>(segmentCount_)};
}

std::span<const TransportClock::Segment> TransportClock::advance(const TransportSnapshot& snapshot,
                                                                 double sampleRate, int numSamples,
                                                                 const PhaseReference* phase,
                                                                 std::span<const int> inputDelays) {
    const auto segments = core_.advance(snapshot, sampleRate, numSamples, phase, inputDelays);

    positionBeats_.store(core_.positionBeat(), std::memory_order_relaxed);
    playingPublic_.store(core_.playing(), std::memory_order_relaxed);
    waitingForPhase_.store(core_.waitingForPhase(), std::memory_order_relaxed);
    phaseError_.store(core_.phaseError(), std::memory_order_relaxed);
    if (core_.overflowedLoop())
        loopWrapOverflows_.fetch_add(1, std::memory_order_relaxed);
    publishSyncPoint(core_.positionBeat());
    appliedGeneration_.store(core_.generation(), std::memory_order_release);
    return segments;
}

}  // namespace magda::engine
