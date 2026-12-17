// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "clip/ClipVoice.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "clip/ClipStreamFeed.hpp"
#include "clip/EventPlacement.hpp"
#include "clip/FadeCurves.hpp"
#include "trace/PlaybackTrace.hpp"

namespace magda::engine {

void ClipVoice::prepare(const RenderContext& context) {
    sampleRate_ = context.sampleRate;
    maxBlockSamples_ = stretchWorkSamples(context.maxBlockSize);

    // One cell of output, off the callback. What a cell produces beyond the
    // block that asked for it waits here.
    held_.setSize(std::max(1, context.numChannels), kCellSamples, false, true, false);

    release();
    stop_.reset();
}

void ClipVoice::releaseInto(juce::dsp::AudioBlock<float> out, int offset, int fadeSamples) {
    // What it was contributing, remembered by the render that produced it, so
    // the ramp decays this voice and nothing else that landed in the same
    // samples (StopDeClick::push).
    stop_.begin(out, offset, fadeSamples);

    release();
}

void ClipVoice::cut() {
    release();
    stop_.reset();
}

void ClipVoice::carryTail(juce::dsp::AudioBlock<float> out) {
    stop_.advance(out);
}

void ClipVoice::release() {
    clipId_ = INVALID_CLIP_ID;
    eventId_ = INVALID_EVENT_ID;
    sounded_ = false;
    primed_ = nullptr;
    adopted_ = nullptr;
    deClick_.reset();

    // stop_ is deliberately left alone: releasing is what starts its ramp, and
    // what is left of it is still sounding.
    pending_ = false;
    pendingCount_ = 0;
    pendingRead_ = 0;
    skip_ = 0;
}

ClipStretcher* ClipVoice::adoptStandby(StandbyStretcher* standby, const AudioClipPlayback& clip,
                                       const AudioEventPlayback& event, const BlockInfo& block,
                                       const ClipStretcher& handed, int preRoll,
                                       std::uint64_t snapshot) {
    if (standby == nullptr || standby->stretcher == nullptr)
        return nullptr;

    const auto prime = cellPrimeAt(handed, preRoll, nextCell_, sampleRate_, [&](double seconds) {
        return readingPositionAt(clip, event, seconds, block.beatAtTime(seconds), sampleRate_);
    });
    const StretchPrimeKey key{nextCell_,
                              prime.readFrom,
                              prime.preRoll,
                              prime.step,
                              block.tempo != nullptr ? block.tempo->fingerprint() : 0,
                              snapshot};

    // Checked before claiming, so a standby for somewhere else is left for its own start.
    // Key checking and the withdrawal race are modelled in specs/tla/hand_back_standby.
    if (standby->key != key || !standby->claim())
        return nullptr;

    adopted_ = standby;
    ++adoptions_;
    return standby->stretcher.get();
}

bool ClipVoice::renderThroughCells(const AudioClipPlayback& clip, const AudioEventPlayback& event,
                                   const BlockInfo& block, PrefetchStream& stream,
                                   ClipStretcher& handed, int preRoll,
                                   juce::dsp::AudioBlock<float> scratch,
                                   juce::dsp::AudioBlock<float> region, double windowStart,
                                   int count, StandbyStretcher* standby, std::uint64_t snapshot) {
    // The grid, in samples of the timeline, anchored to where the event begins
    // rather than to where this block does. That anchor is the whole point: two
    // renders that cut the timeline into different blocks still divide it into
    // the same cells, so the stretcher is handed the same input in the same
    // order both times and gives back the same samples.
    const auto eventStartSample = sampleAt(event.span.seconds.start * sampleRate_);
    const auto windowStartSample = sampleAt(windowStart * sampleRate_);

    // Beginning rather than carrying on: the first block of a voice, the first
    // after the timeline jumped, and one whose stretcher the pool has replaced.
    // Not after an underrun, deliberately, and that is the difference between a
    // reader catching up and one that never does: priming reads behind the
    // position wanted, so a stream that came back short and was primed again
    // would be sent backwards every block.
    auto* stretcher = &handed;
    auto needsPrime = primed_ != stretcher || !block.continuous || !pending_;
    const auto tempo = block.tempo != nullptr ? block.tempo->fingerprint() : 0;

    // A tempo change keeps the beat and moves the seconds (TransportClock.cpp: followTempo), so
    // the block carries on. The grid moves with the window, and a stretcher's reading eases onto
    // the new map: its pipe holds material read at the old rate.
    if (!needsPrime && tempo != cellTempo_) {
        nextCell_ += sampleAt(block.timeForBeat(cellBeat_) * sampleRate_) - cellSample_;
        easeNext_ = stretcher->outputLatencySamples() > 0;
    }
    cellTempo_ = tempo;

    if (needsPrime) {
        // Back to the cell boundary at or before where playback resumes, and
        // the head of that cell is produced and dropped. Resuming mid-cell
        // would anchor the grid to wherever the transport happened to land,
        // which is the block dependency again wearing a locate's clothes.
        const auto offset = windowStartSample - eventStartSample;
        const auto index = static_cast<std::int64_t>(
            std::floor(static_cast<double>(offset) / static_cast<double>(kCellSamples)));

        nextCell_ = eventStartSample + index * kCellSamples;
        pendingCount_ = 0;
        pendingRead_ = 0;
        skip_ = static_cast<int>(windowStartSample - nextCell_);
        easeNext_ = false;
        easeLeft_ = 0;

        // Primed off the audio thread for exactly this cell, which leaves nothing to do here.
        if (auto* adopted = adoptStandby(standby, clip, event, block, handed, preRoll, snapshot)) {
            stretcher = adopted;
            needsPrime = false;
        } else {
            stretcher->reset();
        }
        primed_ = stretcher;
        pending_ = true;
    }

    auto produced = 0;
    auto full = true;

    while (produced < count) {
        if (pendingRead_ < pendingCount_) {
            const auto take = std::min(pendingCount_ - pendingRead_, count - produced);
            for (std::size_t channel = 0; channel < region.getNumChannels(); ++channel) {
                const auto* source = held_.getReadPointer(static_cast<int>(
                    std::min(channel, static_cast<std::size_t>(held_.getNumChannels() - 1))));
                auto* destination = region.getChannelPointer(channel);
                std::copy(source + pendingRead_, source + pendingRead_ + take,
                          destination + produced);
            }

            pendingRead_ += take;
            produced += take;
            continue;
        }

        // One whole cell, at its own two ends. The ratio a cell runs at is what
        // its own boundaries say, exactly as a block's used to be, and the
        // boundaries no longer move.
        const auto cellStartSeconds = static_cast<double>(nextCell_) / sampleRate_;
        const auto cellEndSeconds = static_cast<double>(nextCell_ + kCellSamples) / sampleRate_;

        const auto positionAt = [&](double seconds) {
            return readingPositionAt(clip, event, seconds, block.beatAtTime(seconds), sampleRate_);
        };
        const auto opens = positionAt(cellStartSeconds);

        const auto read =
            stretchReadAt(*stretcher, preRoll, cellStartSeconds, sampleRate_, positionAt);
        const auto readEnd =
            stretchReadAt(*stretcher, preRoll, cellEndSeconds, sampleRate_, positionAt);
        auto readFrom = read.from;
        auto readTo = readEnd.from;

        // The rate of what is fed, which is heard a latency later than this cell.
        auto step = (readEnd.heard - read.heard) / kCellSamples;

        if (easeNext_) {
            // At most a tenth of a cell more or less per cell, and over no less than 50 ms. A lag
            // past 100 ms is a jump, not a read-ahead moving, and is sought instead.
            easeLag_ = static_cast<double>(readFrom - lastReadTo_);
            easeCells_ =
                std::max(static_cast<int>(std::ceil(0.05 * sampleRate_ / kCellSamples)),
                         static_cast<int>(std::ceil(std::abs(easeLag_) / (0.1 * kCellSamples))));
            easeLeft_ = std::abs(easeLag_) <= 0.1 * sampleRate_ ? easeCells_ : 0;
            easeNext_ = false;
        }
        if (easeLeft_ > 0) {
            const auto lagAt = [&](int left) {
                return static_cast<std::int64_t>(std::llround(easeLag_ * left / easeCells_));
            };
            const auto opensLag = lagAt(easeLeft_);
            const auto closesLag = lagAt(--easeLeft_);
            readFrom -= opensLag;
            readTo -= closesLag;
            step += static_cast<double>(opensLag - closesLag) / kCellSamples;
        }
        lastReadTo_ = readTo;

        // The ceiling every buffer downstream was sized against. Auto tempo alone
        // can ask past it, and such a cell reads short and seeks after.
        const auto wanted = static_cast<int>(
            std::clamp<std::int64_t>(readTo - readFrom, 0, maxReadingSamples(maxBlockSamples_)));

        if (needsPrime) {
            // At the cell's own boundary rather than at the block's, so what
            // the stretcher is primed with is the material leading up to a
            // fixed instant. Read out of the same stream in the same pass, so
            // the cell's own read continues it rather than seeking again.
            //
            // A prime the reader was behind on aligned against silence, and
            // what comes out of the cells that window covers is damaged whether
            // or not their own reads arrived. Said here and not primed again:
            // priming reads behind the position wanted, so a second attempt
            // would send a reader that is already late further back still, and
            // the material it recovered would then play after the moment it
            // belonged to.
            if (stretcher->prime(stream, readFrom, read.preRoll, step) > 0)
                full = false;

            needsPrime = false;
        }

        auto reading = scratch.getSubBlock(static_cast<std::size_t>(maxBlockSamples_),
                                           static_cast<std::size_t>(wanted));
        const auto delivered = stream.read(readFrom, reading, wanted);

        juce::dsp::AudioBlock<float> cell(held_);
        auto cellOut = cell.getSubBlock(0, static_cast<std::size_t>(kCellSamples));
        stretcher->process(reading, opens - static_cast<double>(readFrom), step, cellOut);

        nextCell_ += kCellSamples;
        pendingCount_ = kCellSamples;
        pendingRead_ = std::min(skip_, kCellSamples);
        skip_ = std::max(0, skip_ - kCellSamples);

        // A cell the reader could not fill is a cell that ends in silence, and
        // the voice is no longer carrying on from anywhere. Said rather than
        // acted on: the block is still filled to its end, exactly as the plain
        // path fills it, because stopping here would leave the rest of the
        // region holding whatever the scratch held last and would put the voice
        // a block behind for the rest of the take.
        if (delivered < wanted)
            full = false;
    }

    cellSample_ = windowStartSample + count;
    cellBeat_ = block.beatAtTime(static_cast<double>(cellSample_) / sampleRate_);
    return full;
}

void ClipVoice::applyFade(juce::dsp::AudioBlock<float> region, EdgeSample regionFirstSample,
                          const BlockInfo& block, double startSeconds, double endSeconds,
                          FadeCurve curve, bool rising) {
    const auto length = endSeconds - startSeconds;
    if (!(length > 0.0) || block.numSamples <= 0)
        return;

    const auto blockSeconds = block.seconds.end - block.seconds.start;
    if (!(blockSeconds > 0.0))
        return;

    // The samples of the block the fade covers, narrowed to the ones this
    // region holds. Bounds rather than moments, so they may sit one past the
    // block's last sample, and edgeForTime clamps them to it: a fade that began
    // before this block or runs past it contributes the part that is here.
    const auto count = static_cast<int>(region.getNumSamples());
    const auto from = std::max(regionFirstSample, block.edgeForTime(startSeconds));
    const auto to = std::min(regionFirstSample + count, block.edgeForTime(endSeconds));
    if (to <= from)
        return;

    const auto secondsPerSample = blockSeconds / block.numSamples;
    const auto channels = region.getNumChannels();

    // The envelope is the same for every channel, so it is built once per chunk
    // and each channel is one vector multiply against it (#2152).
    constexpr int kChunkSamples = 256;
    std::array<float, kChunkSamples> gains{};

    for (auto sample = from.value; sample < to.value; sample += kChunkSamples) {
        const auto chunk =
            static_cast<int>(std::min<decltype(to.value)>(kChunkSamples, to.value - sample));

        for (int i = 0; i < chunk; ++i) {
            const auto seconds = block.seconds.start + ((sample + i) * secondsPerSample);
            const auto progress = static_cast<float>((seconds - startSeconds) / length);
            gains[static_cast<std::size_t>(i)] =
                fadeGain(curve, rising ? progress : 1.0f - progress);
        }

        const auto index = static_cast<std::size_t>(sample - regionFirstSample.value);
        for (std::size_t channel = 0; channel < channels; ++channel)
            juce::FloatVectorOperations::multiply(region.getChannelPointer(channel) + index,
                                                  gains.data(), chunk);
    }
}

void ClipVoice::applyGainEnvelope(const AudioClipPlayback& clip, const AudioEventPlayback& event,
                                  juce::dsp::AudioBlock<float> region, EdgeSample regionFirstSample,
                                  const BlockInfo& block) const {
    const auto& envelope = event.gainEnvelope;
    const auto count = static_cast<int>(region.getNumSamples());
    const auto blockSeconds = block.seconds.end - block.seconds.start;
    if (envelope.empty() || count <= 0 || block.numSamples <= 0 || !(blockSeconds > 0.0))
        return;

    const auto how = sourceReadFor(event, sampleRate_);
    const auto secondsPerSample = blockSeconds / block.numSamples;
    const auto readingAt = [&](int sample) {
        const auto seconds = block.seconds.start + (sample * secondsPerSample);
        return readingPositionAt(clip, event, seconds, block.beatAtTime(seconds), sampleRate_);
    };

    // The reading is evaluated at chunk ends and run straight between them. It climbs through
    // loop wraps, so folding each sample afterwards keeps a wrap exact.
    constexpr int kChunkSamples = 256;
    std::array<float, kChunkSamples> gains{};
    auto chunkOpens = readingAt(regionFirstSample.value);

    for (int done = 0; done < count; done += kChunkSamples) {
        const auto chunk = std::min(kChunkSamples, count - done);
        const auto chunkCloses = readingAt(regionFirstSample.value + done + chunk);
        const auto step = (chunkCloses - chunkOpens) / chunk;

        for (int i = 0; i < chunk; ++i) {
            const auto source = sourceSecondsOfReading(how, chunkOpens + (step * i));
            gains[static_cast<std::size_t>(i)] =
                static_cast<float>(gain_envelope::gainAt(envelope, source));
        }

        for (std::size_t channel = 0; channel < region.getNumChannels(); ++channel)
            juce::FloatVectorOperations::multiply(region.getChannelPointer(channel) + done,
                                                  gains.data(), chunk);

        chunkOpens = chunkCloses;
    }
}

bool ClipVoice::render(const AudioClipPlayback& clip, const AudioEventPlayback& event,
                       const BlockInfo& block, PrefetchStream& stream, ClipStretcher* stretcher,
                       int preRoll, juce::dsp::AudioBlock<float> scratch,
                       juce::dsp::AudioBlock<float> out, bool correctTrimmedStart,
                       StandbyStretcher* standby, std::uint64_t snapshot) {
    // A voice handed a different entry is a new voice: whatever it played
    // before has nothing to do with where this one begins.
    if (!playing(clip.clipId, event.eventId)) {
        clipId_ = clip.clipId;
        eventId_ = event.eventId;
        sounded_ = false;
        primed_ = nullptr;
        adopted_ = nullptr;
        deClick_.reset();
    }

    // A claimed standby is this voice's stretcher while the table still names it. Once the
    // pool has made it the entry's own, the entry's is that same object; if it dropped it
    // instead, the entry's is another and this start primes it.
    if (adopted_ != nullptr && adopted_ != standby)
        adopted_ = nullptr;
    if (adopted_ != nullptr)
        stretcher = adopted_->stretcher.get();

    const auto nothing = [this] {
        sounded_ = false;
        return false;
    };

    if (!block.playing || block.numSamples <= 0)
        return nothing();

    // What of this block the voice is heard over: the span the lane leaves
    // audible, narrowed to the event's own stretch of it. The silences inside
    // are not part of this, because they mute material that goes on running.
    const auto windowStart =
        std::max({block.seconds.start, clip.span.seconds.start, event.span.seconds.start});
    const auto windowEnd =
        std::min({block.seconds.end, clip.span.seconds.end, event.span.seconds.end});
    if (windowEnd <= windowStart)
        return nothing();

    const auto first = block.edgeForTime(windowStart);
    const auto count = block.edgeForTime(windowEnd) - first;
    if (count <= 0)
        return nothing();

    auto region = scratch.getSubBlock(0, static_cast<std::size_t>(count));

    // Where in the reading the two ends of this window are. Derived from where
    // the timeline is, never from where the last block left off, so a locate
    // needs nothing said about it: the stream sees a position it was not
    // expecting and seeks (#2016).
    //
    // Through the same function the pool pointed the reader with
    // (EventPlacement.hpp), because a reversed event is read in a mirrored
    // file's coordinates, a stretched one consumes its reading at a rate, and
    // two derivations of either could disagree. A loop wrap is not a position at
    // all any more: it happens inside the reading, below the stream, so this
    // walks straight through one.
    const auto opens =
        readingPositionAt(clip, event, windowStart, block.beatAtTime(windowStart), sampleRate_);
    const auto closes =
        readingPositionAt(clip, event, windowEnd, block.beatAtTime(windowEnd), sampleRate_);

    playbackTrace({.kind = PlaybackTraceEntry::Kind::VoiceWindow,
                   .clip = clip.clipId,
                   .beat = block.beatAtTime(windowStart),
                   .a = opens,
                   .b = closes,
                   .c = static_cast<double>(event.loopStartSamples),
                   .d = static_cast<double>(event.loopLengthSamples)});

    // A clip that consumes its reading at a rate is fed on a grid of its own
    // rather than a block at a time, so that what the stretcher is handed is a
    // function of where the timeline is and never of how the callback was cut
    // up (renderThroughCells). Everything else is the plain path: one sample of
    // reading per sample of output, starting with the first source sample at or
    // after where the region's first output sample reads. windowStart sits a
    // fraction into that sample (#2741).
    //
    // Both answer whether this voice got everything it asked for. The plain
    // path asks the reader for a block's worth of samples, and the grid asks it
    // for whatever a cell consumes and then measures what it produced.
    const auto full =
        stretcher != nullptr
            ? renderThroughCells(clip, event, block, stream, *stretcher, preRoll, scratch, region,
                                 windowStart, count, standby, snapshot)
            : stream.read(firstSampleFrom(opens - fractionAt(block.offsetForTime(windowStart))),
                          region, count) == count;

    // The holes, cleared out of what was read rather than skipped over.
    for (const auto& hole : clip.silenced) {
        const auto holeStart = std::max(hole.seconds.start, windowStart);
        const auto holeEnd = std::min(hole.seconds.end, windowEnd);
        if (holeEnd <= holeStart)
            continue;

        const auto from = std::clamp(block.edgeForTime(holeStart) - first, 0, count);
        const auto to = std::clamp(block.edgeForTime(holeEnd) - first, 0, count);
        if (to > from)
            region.getSubBlock(static_cast<std::size_t>(from), static_cast<std::size_t>(to - from))
                .clear();
    }

    // Which of the source's channels are heard. One that is off contributes
    // nothing and the other is heard on both sides rather than the clip going
    // hard to one of them: where a clip sits in the image is what the pan below
    // decides, and silencing an output here would spend that decision on this.
    //
    // A mono source has already fanned out to every channel by the time it gets
    // here (AudioFileReader::read), so turning one of them off copies the same
    // material over itself and leaves it alone, which is the right answer for a
    // file that never had two sides.
    if (!event.leftChannelActive && !event.rightChannelActive) {
        region.clear();
    } else if (event.leftChannelActive != event.rightChannelActive && region.getNumChannels() > 1) {
        const std::size_t heard = event.leftChannelActive ? 0 : 1;
        for (std::size_t channel = 0; channel < region.getNumChannels(); ++channel)
            if (channel != heard)
                region.getSingleChannelBlock(channel).copyFrom(region.getSingleChannelBlock(heard));
    }

    // Captured material keeps the source envelope around its audible window,
    // so punching into a fade resumes its gain instead of starting it again.
    //
    // The clip's pair only. An event carries its own (AudioEventPlayback), and
    // for the single event a clip has today they are the same fade before and
    // after resolution, so applying both would fade the edge twice. Interior
    // event fades arrive with the clips that have interior events (#1901).
    //
    // A gain fade only. An edge whose behaviour is a speed ramp has already been
    // played by the positions this block read at: the material accelerated into
    // the clip instead of rising into it (EventPlacement.hpp), and putting a
    // gain curve on top of that would fade an edge that was never meant to be
    // quiet.
    const auto& envelope = clip.envelopeSpan();
    if (clip.fadeInBehaviour == 0)
        applyFade(region, first, block, envelope.seconds.start,
                  envelope.seconds.start + clip.fadeInSeconds, clip.fadeInCurve, true);

    if (clip.fadeOutBehaviour == 0)
        applyFade(region, first, block, envelope.seconds.end - clip.fadeOutSeconds,
                  envelope.seconds.end, clip.fadeOutCurve, false);

    applyGainEnvelope(clip, event, region, first, block);

    // Volume and gain summed, panned linear: hotter on one side rather than
    // quieter on the other. Not a law with a centre correction, because a
    // bounce has to match what was heard.
    //
    // The event's own trim sits under the clip's rather than replacing it, so
    // one event of several can be levelled against the others without touching
    // what the clip plays at. Summed in decibels, which is where they are both
    // expressed and where adding them is what a listener means by it.
    const auto gain = juce::Decibels::decibelsToGain(clip.gainDb + event.gainDb);
    const auto channels = region.getNumChannels();

    if (channels == 2) {
        const auto panned = clip.pan * gain;
        region.getSingleChannelBlock(0).multiplyBy(gain - panned);
        region.getSingleChannelBlock(1).multiplyBy(gain + panned);
    } else {
        region.multiplyBy(gain);
    }

    // Beginning rather than carrying on: the first block of a voice, the first
    // after the timeline jumped, and the first after the reader came back from
    // an underrun. All three start the material wherever it happens to be.
    //
    // Except at the source boundary. What looks like a step there is the
    // material's own attack, and correcting it loses that transient (#2040).
    // A clip edge can begin inside its source after trim, reverse, loop phase
    // or warp resolution; that edge still needs the correction (#2457).
    //
    // A ramp longer than the block it starts in goes on into the next one. It
    // has to: clamping it to the block would make the same clip come out
    // differently at 128 samples a block and at 1024, and an offline render at
    // one size disagree with playback at another.
    const auto beginsAtItsOwnStart = windowStart <= event.span.seconds.start + (0.5 / sampleRate_);

    if (!sounded_ || !block.continuous) {
        const auto preservesSourceAttack =
            beginsAtItsOwnStart &&
            (!correctTrimmedStart || !startsInsideSourceMaterial(event, sampleRate_));

        if (preservesSourceAttack)
            deClick_.reset();
        else
            deClick_.begin(region, clip.launchFadeSamples);
    } else {
        deClick_.advance(region);
    }

    // Before it is summed with anything else, and before any correction is
    // added to it: what is remembered has to be this voice's own signal, or a
    // ramp that decays it corrects for whatever else landed here too.
    stop_.push(region.getSubBlock(0, static_cast<std::size_t>(count)));

    out.getSubBlock(static_cast<std::size_t>(first.value), static_cast<std::size_t>(count))
        .add(region);

    // Silence the reader could not fill is not sounding, and a block it only
    // half filled ends in that silence as surely as one it missed entirely.
    // Either way the block that resumes starts mid-material, and saying this
    // voice carried on would leave it with nothing to take the step out of it.
    //
    // Against what was asked for rather than against the block: a stretched clip
    // consumes a different amount of reading than it renders, and a full block
    // built out of a short read is exactly the case this has to catch.
    sounded_ = full;
    return true;
}

}  // namespace magda::engine
