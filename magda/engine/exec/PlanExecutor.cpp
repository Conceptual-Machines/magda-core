// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "exec/PlanExecutor.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <magda/sdk/audio/BlockPeak.hpp>
#include <map>
#include <set>
#include <utility>

#include "core/NoteTagMessage.hpp"
#include "exec/BlockProfile.hpp"
#include "exec/ModulationLiveness.hpp"
#include "plan/PlanHandoff.hpp"

namespace magda::engine {
namespace {

/// How a StateSelectMessage names the owner of the modulator @p key.
DeviceId stateAddressOf(const ParamKey& key) {
    switch (key.scope) {
        case ParamKey::Scope::Device:
            return key.device.deviceId;
        case ParamKey::Scope::Rack:
            return StateSelectMessage::rackModulators(key.rackId);
        case ParamKey::Scope::Track:
            return StateSelectMessage::trackModulators(key.trackId);
    }
    return INVALID_DEVICE_ID;
}

/**
 * @brief Every MIDI op behind each device, by key.
 *
 * A device is retained across a publish while the plan behind it is rebuilt,
 * so what it is being fed can change without the device knowing. The keys of
 * the ops feeding it are what says whether it did: a track's merge keeps its
 * own key when the track it reads changes underneath it, so comparing one
 * level would see nothing.
 *
 * By DeviceKey, which is the identity the store keeps an instance under
 * (RuntimeStateStore::realise). A device moved to another track is the same
 * instrument holding the same notes, under an OpKey that no longer matches.
 */
std::map<DeviceKey, std::set<OpKey>> midiBehindDevices(const RenderPlan& plan) {
    std::map<DeviceKey, std::set<OpKey>> behind;

    for (std::size_t i = 0; i < plan.ops.size(); ++i) {
        const auto& device = plan.ops[i];
        if (device.kind != OpKind::Device || device.inputs.size() < 2)
            continue;

        std::set<OpKey> sources;
        std::vector<char> seen(plan.ops.size(), 0);
        std::vector<PortRef> pending{device.inputs[1]};

        while (!pending.empty()) {
            const auto port = pending.back();
            pending.pop_back();

            if (!port.valid())
                continue;

            const auto id = static_cast<std::size_t>(port.op);
            if (std::exchange(seen[id], static_cast<char>(1)) != 0)
                continue;

            const auto& op = plan.ops[id];
            sources.insert(op.key);

            for (const auto& input : op.inputs)
                if (input.valid() &&
                    plan.ops[static_cast<std::size_t>(input.op)]
                            .outputs[static_cast<std::size_t>(input.port)] == SignalKind::Midi)
                    pending.push_back(input);
        }

        behind[device.key.deviceKey()] = std::move(sources);
    }

    return behind;
}

/// Whether every MIDI source behind @p key in @p plan is @p source, as for the delay on its edge.
bool carriesOnly(const RenderPlan& plan, const OpKey& key, const OpKey& source) {
    std::vector<std::size_t> pending;
    for (std::size_t i = 0; i < plan.ops.size(); ++i)
        if (plan.ops[i].key == key)
            pending.push_back(i);
    std::vector<char> seen(plan.ops.size(), 0);
    auto reached = false;
    while (!pending.empty()) {
        const auto id = pending.back();
        pending.pop_back();
        if (std::exchange(seen[id], static_cast<char>(1)) != 0)
            continue;
        const auto& op = plan.ops[id];
        if (op.key == source) {
            reached = true;
            continue;
        }
        auto fed = false;
        for (const auto& input : op.inputs)
            if (input.valid() &&
                plan.ops[static_cast<std::size_t>(input.op)]
                        .outputs[static_cast<std::size_t>(input.port)] == SignalKind::Midi) {
                pending.push_back(static_cast<std::size_t>(input.op));
                fed = true;
            }
        if (!fed)
            return false;
    }
    return reached;
}

/// Per-channel gain for a stereo pair. Anything wider alternates, which keeps
/// the pairs correct if a device ever reports more than two channels; the model
/// has no way to express one today.
float channelGain(const OpValue& value, int channel) {
    return (channel % 2 == 0 ? value.gainLeft : value.gainRight) * value.zoneGain;
}

void copyWithGain(juce::dsp::AudioBlock<float> destination, juce::dsp::AudioBlock<float> source,
                  const OpValue& value, int numSamples) {
    const auto numChannels =
        static_cast<int>(std::min(destination.getNumChannels(), source.getNumChannels()));
    for (int channel = 0; channel < numChannels; ++channel)
        juce::FloatVectorOperations::copyWithMultiply(
            destination.getChannelPointer(static_cast<std::size_t>(channel)),
            source.getChannelPointer(static_cast<std::size_t>(channel)),
            channelGain(value, channel), numSamples);
}

/**
 * @brief What an audio trigger listens for.
 *
 * A fast attack so a transient opens the gate, a moderate release so it does
 * not chatter at the boundary, and a threshold around -20 dB, which is above
 * what a quiet track leaves behind and below anything meant as a hit.
 *
 * One detector per source track rather than one per modifier: what an audio
 * trigger keys off is a property of the signal rather than of whatever is
 * listening to it.
 */
constexpr float kTriggerThreshold = 0.1f;
constexpr double kTriggerAttackMs = 1.0;
constexpr double kTriggerReleaseMs = 50.0;

void applyGain(juce::dsp::AudioBlock<float> block, const OpValue& value, int numSamples) {
    for (std::size_t channel = 0; channel < block.getNumChannels(); ++channel)
        juce::FloatVectorOperations::multiply(block.getChannelPointer(channel),
                                              channelGain(value, static_cast<int>(channel)),
                                              numSamples);
}

}  // namespace

void AudioDelayLine::prepare(int numChannels, int delaySamples, int maxBlockSize) {
    delay_ = delaySamples;
    writePosition_ = 0;
    ring_.prepare(numChannels, delaySamples + maxBlockSize);
}

void AudioDelayLine::process(juce::dsp::AudioBlock<float> block, int numSamples) {
    const auto capacity = ring_.getNumSamples();
    const auto numChannels =
        std::min(ring_.getNumChannels(), static_cast<int>(block.getNumChannels()));

    // Written before it is read, so a block whose delay is shorter than itself
    // reads back the samples it just handed over, and an output sharing its
    // input's buffer is no different from one that does not.
    for (int done = 0; done < numSamples;) {
        const auto chunk = std::min(numSamples - done, capacity - writePosition_);
        for (int channel = 0; channel < numChannels; ++channel)
            ring_.copyFrom(channel, writePosition_,
                           block.getChannelPointer(static_cast<std::size_t>(channel)) + done,
                           chunk);
        writePosition_ = (writePosition_ + chunk) % capacity;
        done += chunk;
    }

    auto readPosition = writePosition_ - numSamples - delay_;
    while (readPosition < 0)
        readPosition += capacity;

    for (int done = 0; done < numSamples;) {
        const auto chunk = std::min(numSamples - done, capacity - readPosition);
        for (int channel = 0; channel < numChannels; ++channel)
            juce::FloatVectorOperations::copy(
                block.getChannelPointer(static_cast<std::size_t>(channel)) + done,
                ring_.getReadPointer(channel, readPosition), chunk);
        readPosition = (readPosition + chunk) % capacity;
        done += chunk;
    }
}

void FeedbackCarry::prepare(int numChannels, int maxBlockSize) {
    audio_.prepare(numChannels, maxBlockSize);
}

void FeedbackCarry::read(juce::dsp::AudioBlock<float> block, int numSamples) const {
    const auto channels =
        std::min(static_cast<int>(block.getNumChannels()), audio_.getNumChannels());
    const auto samples = std::min(numSamples, audio_.getNumSamples());

    for (int channel = 0; channel < channels; ++channel)
        juce::FloatVectorOperations::copy(
            block.getChannelPointer(static_cast<std::size_t>(channel)),
            audio_.getReadPointer(channel), samples);

    // A block longer than the carry, or wider, is one the carry was not
    // prepared for; the rest is silence rather than whatever was there before.
    for (int channel = 0; channel < channels; ++channel)
        juce::FloatVectorOperations::clear(
            block.getChannelPointer(static_cast<std::size_t>(channel)) + samples,
            numSamples - samples);
    for (auto channel = static_cast<std::size_t>(channels); channel < block.getNumChannels();
         ++channel)
        juce::FloatVectorOperations::clear(block.getChannelPointer(channel), numSamples);
}

void FeedbackCarry::write(juce::dsp::AudioBlock<const float> block, int numSamples) {
    const auto channels =
        std::min(static_cast<int>(block.getNumChannels()), audio_.getNumChannels());
    const auto samples = std::min(numSamples, audio_.getNumSamples());

    // Everything this block did not fill is cleared rather than left behind.
    // Callback sizes vary, and a short block over a long one would leave the
    // tail of the longer to come back as the end of the next read.
    for (int channel = 0; channel < channels; ++channel) {
        juce::FloatVectorOperations::copy(
            audio_.getWritePointer(channel),
            block.getChannelPointer(static_cast<std::size_t>(channel)), samples);
        juce::FloatVectorOperations::clear(audio_.getWritePointer(channel) + samples,
                                           audio_.getNumSamples() - samples);
    }

    for (int channel = channels; channel < audio_.getNumChannels(); ++channel)
        juce::FloatVectorOperations::clear(audio_.getWritePointer(channel), audio_.getNumSamples());
}

void FeedbackCarry::clear() {
    audio_.clear();
}

void MidiDelayLine::prepare(int delaySamples, int capacityBytes) {
    delay_ = delaySamples;
    capacity_ = capacityBytes;
    overflowed_.store(false, std::memory_order_relaxed);
    pending_.clear();
    scratch_.clear();
    // Both, and to the same size: they are swapped every block, so the storage
    // travels with them and one of them being the small one would allocate on
    // the callback the first time it came round.
    ensureSizeResident(pending_, static_cast<std::size_t>(capacityBytes));
    ensureSizeResident(scratch_, static_cast<std::size_t>(capacityBytes));

    const auto notes = static_cast<std::size_t>(capacityBytes / kMidiShortMessageBytes + 1);
    pendingFractions_ = NoteFractions(notes);
    scratchFractions_ = NoteFractions(notes);
}

void MidiDelayLine::process(const juce::MidiBuffer& in, const NoteFractions& inFractions,
                            juce::MidiBuffer& out, NoteFractions& outFractions, int numSamples) {
    scratch_.clear();
    scratchFractions_.clear();

    // The fractions travel with their notes, by the same rule.
    const auto carry = [&](const NoteFractions& from, int shift) {
        for (const auto& entry : from.entries()) {
            const auto position = entry.sample + shift;
            if (position < numSamples)
                outFractions.add(position, entry.channel, entry.note, entry.fraction);
            else
                scratchFractions_.add(position - numSamples, entry.channel, entry.note,
                                      entry.fraction);
        }
    };
    carry(pendingFractions_, 0);
    carry(inFractions, delay_);

    // Positions are relative to the start of the block, so what is still in the
    // future stays here and moves one block closer.
    for (const auto metadata : pending_) {
        if (metadata.samplePosition < numSamples)
            out.addEvent(metadata.data, metadata.numBytes, metadata.samplePosition);
        else
            scratch_.addEvent(metadata.data, metadata.numBytes,
                              metadata.samplePosition - numSamples);
    }

    for (const auto metadata : in) {
        const auto position = metadata.samplePosition + delay_;
        if (position < numSamples)
            out.addEvent(metadata.data, metadata.numBytes, position);
        else
            scratch_.addEvent(metadata.data, metadata.numBytes, position - numSamples);
    }

    pending_.swapWith(scratch_);
    std::swap(pendingFractions_, scratchFractions_);

    // The reservation covers what a port may carry over one block's worth of
    // samples, times the spans the delay holds in flight. Past it the buffer
    // grows on the callback, which is the one thing this whole arrangement
    // exists to avoid, and a producer writing faster than its budget is the
    // only way to get here. Recorded as well as asserted: a release build
    // would otherwise take the allocation and say nothing.
    if (static_cast<int>(pending_.data.size()) > capacity_) {
        overflowed_.store(true, std::memory_order_relaxed);
        jassertfalse;
    }
}

void CrossfadeRamp::prepare(int lengthSamples) {
    length_ = lengthSamples;
    remaining_.store(lengthSamples, std::memory_order_relaxed);
}

void CrossfadeRamp::process(juce::dsp::AudioBlock<float> dest, juce::dsp::AudioBlock<float> oldSide,
                            juce::dsp::AudioBlock<float> newSide, int numSamples) {
    const auto left = remaining_.load(std::memory_order_relaxed);
    const auto fading = std::max(0, std::min(left, numSamples));
    const auto position = length_ - left;

    const auto numChannels = static_cast<int>(std::min(
        dest.getNumChannels(), std::min(oldSide.getNumChannels(), newSide.getNumChannels())));

    for (int channel = 0; channel < numChannels; ++channel) {
        const auto row = static_cast<std::size_t>(channel);
        auto* out = dest.getChannelPointer(row);
        const auto* before = oldSide.getChannelPointer(row);
        const auto* after = newSide.getChannelPointer(row);

        // Read both sides at an index before writing it, so a destination
        // sharing a buffer with either of them is no different from one that
        // does not. The first sample of a fade is the old signal exactly.
        for (int sample = 0; sample < fading; ++sample) {
            const auto gain = static_cast<float>(position + sample) / static_cast<float>(length_);
            out[sample] = before[sample] + ((after[sample] - before[sample]) * gain);
        }

        // Past the end of the ramp within the same block. Copying rather than
        // leaving it to the caller is what keeps a straddling block from being
        // a case anyone has to think about.
        if (fading < numSamples && out != after)
            juce::FloatVectorOperations::copy(out + fading, after + fading, numSamples - fading);
    }

    remaining_.store(left - fading, std::memory_order_relaxed);
}

void OutputSelectFade::prepare(int lengthSamples) {
    length_ = std::max(1, lengthSamples);
    remaining_ = 0;
    heard_ = 0;
    from_ = 0;
}

void OutputSelectFade::retarget(int wanted, int inputs) {
    if (heard_ >= inputs || from_ >= inputs) {
        heard_ = from_ = 0;
        remaining_ = 0;
    }
    if (remaining_ > 0 || wanted == heard_ || wanted < 0 || wanted >= inputs)
        return;
    from_ = heard_;
    heard_ = wanted;
    remaining_ = length_;
}

void OutputSelectFade::process(juce::dsp::AudioBlock<float> dest,
                               juce::dsp::AudioBlock<float> oldSide,
                               juce::dsp::AudioBlock<float> newSide, int numSamples) {
    const auto fading = std::max(0, std::min(remaining_, numSamples));
    const auto position = length_ - remaining_;
    const auto numChannels = std::min(dest.getNumChannels(),
                                      std::min(oldSide.getNumChannels(), newSide.getNumChannels()));

    for (std::size_t channel = 0; channel < numChannels; ++channel) {
        auto* out = dest.getChannelPointer(channel);
        const auto* before = oldSide.getChannelPointer(channel);
        const auto* after = newSide.getChannelPointer(channel);
        for (int sample = 0; sample < fading; ++sample) {
            const auto angle = juce::MathConstants<float>::halfPi *
                               static_cast<float>(position + sample) / static_cast<float>(length_);
            out[sample] = (before[sample] * std::cos(angle)) + (after[sample] * std::sin(angle));
        }
        if (fading < numSamples)
            juce::FloatVectorOperations::copy(out + fading, after + fading, numSamples - fading);
    }

    remaining_ -= fading;
}

const std::shared_ptr<OutputSelectFade>& PlanExecutor::outputSelectFor(OpId op) const {
    return outputSelectForOp_[static_cast<std::size_t>(op)];
}

const std::shared_ptr<AudioDelayLine>& PlanExecutor::audioDelayFor(OpId op) const {
    static const std::shared_ptr<AudioDelayLine> none;
    const auto line = audioDelayForOp_[static_cast<std::size_t>(op)];
    return line < 0 ? none : audioDelays_[static_cast<std::size_t>(line)];
}

const std::shared_ptr<MidiDelayLine>& PlanExecutor::midiDelayFor(OpId op) const {
    static const std::shared_ptr<MidiDelayLine> none;
    const auto line = midiDelayForOp_[static_cast<std::size_t>(op)];
    return line < 0 ? none : midiDelays_[static_cast<std::size_t>(line)];
}

const std::shared_ptr<CrossfadeRamp>& PlanExecutor::crossfadeFor(OpId op) const {
    static const std::shared_ptr<CrossfadeRamp> none;
    const auto ramp = crossfadeForOp_[static_cast<std::size_t>(op)];
    return ramp < 0 ? none : crossfades_[static_cast<std::size_t>(ramp)];
}

const std::shared_ptr<FeedbackCarry>& PlanExecutor::feedbackCarryFor(OpId op) const {
    static const std::shared_ptr<FeedbackCarry> none;
    const auto carry = feedbackForOp_[static_cast<std::size_t>(op)];
    return carry < 0 ? none : feedbackCarries_[static_cast<std::size_t>(carry)];
}

std::vector<char> PlanExecutor::unfinishedCrossfades() const {
    std::vector<char> running(plan_ == nullptr ? 0 : plan_->ops.size(), 0);
    for (std::size_t i = 0; i < running.size(); ++i) {
        const auto ramp = crossfadeForOp_[i];
        running[i] = ramp >= 0 && !crossfades_[static_cast<std::size_t>(ramp)]->spent() ? 1 : 0;
    }
    return running;
}

int PlanExecutor::activeCrossfades() const {
    int running = 0;
    for (const auto& ramp : crossfades_)
        running += ramp->spent() ? 0 : 1;
    return running;
}

void PlanExecutor::reset() {
    plan_ = nullptr;
    planFingerprint_ = 0;
    reportedUnboundInputs_.clear();
    timeForOp_.clear();
    paramDelays_.clear();
    inputDelays_.clear();
    for (auto& side : paramSides_) {
        side.times.clear();
        side.timeline.prepare(0);
        side.randomHistory.clear();
        side.delayed.prepare(0);
    }
    latencySamples_ = 0;
    carriedDelayLines_ = 0;
    carriedCrossfades_ = 0;
    crossfadeForOp_.clear();
    crossfades_.clear();
    outputSelectForOp_.clear();
    tapsMasterAtSelect_ = false;
    carriedFeedbackCarries_ = 0;
    feedbackForOp_.clear();
    feedbackCarries_.clear();
    notePassing_.clear();
    zoneSplitForOp_.clear();
    bandSplitForOp_.clear();
    keyFilterForOp_.clear();
    noteDelayForOp_.clear();
    chokeForOp_.clear();
    hitRouterForOp_.clear();
    audioSlots_.clear();
    midiSlots_.clear();
    midiFractions_.clear();
    midiSlotPanic_.clear();
    slotChannels_.clear();
    midiByteBounds_.clear();
    portOffsets_.clear();
    portSlots_.clear();
    writesInPlace_.clear();
    audioDelayForOp_.clear();
    midiDelayForOp_.clear();
    audioDelays_.clear();
    midiDelays_.clear();
    deviceForOp_.clear();
    midiPanicForOp_.clear();
    reroutedOps_.clear();
    heldReleaseForOp_.clear();
    epoch_ = 0;
    audioSourceForOp_.clear();
    sessionSourceForOp_.clear();
    sessionScratch_.clear();
    midiSourceForOp_.clear();
    meterForOp_.clear();
    measureForOp_.clear();
    trackInputForOp_.clear();
    trackMidiForOp_.clear();
    boundMeterCount_ = 0;
    midiTapForOp_.clear();
    midiOutTapsForOp_.clear();
    paramTaps_.clear();
    modTaps_.clear();
    unboundTaps_.clear();
    paramWindowForOp_.clear();
    levelCurveForOp_.clear();
    runSide_.clear();
    guarded_ = false;
    handoffs_.reset();
    crossedForOp_.clear();
    crossed_.clear();
    aheadTracks_.clear();
    aheadBlock_.reset();
    blockTables_ = {};
    mixerParamForOp_.clear();
    for (auto& side : paramSides_) {
        side.scratch.clear();
        side.segments.clear();
        side.values.prepare(0);
        side.mods.reset();
    }
    paramLayout_ = 0;
}

namespace {

/// Whether @p trackId is listening to its live audio input, which is the value
/// on the gate the input reaches its chain through (#2612). True where the
/// caller published no values, and where the plan has no gate: an input nobody
/// can silence is one the track hears.
bool hearsLiveInput(const RenderPlan& plan, const PlanValues* values, TrackId trackId) {
    if (values == nullptr)
        return true;

    for (std::size_t i = 0; i < plan.ops.size(); ++i) {
        const auto& key = plan.ops[i].key;
        if (key.role == OpRole::LiveInputGate && key.trackId == trackId)
            return i < values->ops.size() ? !values->ops[i].silent : true;
    }
    return true;
}

std::string describeOp(const RenderPlan& plan, std::size_t index) {
    return "op " + std::to_string(index) + " (" + toString(plan.ops[index].kind) + " " +
           toString(plan.ops[index].key) + "): ";
}

}  // namespace

std::vector<std::string> PlanExecutor::prepare(const RenderPlan& plan, const PlanBindings& bindings,
                                               const RenderContext& context,
                                               const PlanExecutor* previous,
                                               const PlanValues* values) {
    reset();

    const auto* params = values == nullptr ? nullptr : values->params.get();

    std::vector<std::string> messages;

    // A malformed plan is refused rather than half-executed: its ports and
    // ordering are what makes the straight walk below safe.
    auto problems = validatePlan(plan);
    if (!problems.empty()) {
        for (auto& problem : problems)
            messages.push_back("plan is not well formed: " + std::move(problem));
        return messages;
    }

    context_ = context;
    const auto numOps = plan.ops.size();

    deviceForOp_.assign(numOps, nullptr);
    midiPanicForOp_.assign(numOps, nullptr);
    reroutedOps_.clear();
    heldReleaseForOp_.clear();
    heldReleaseForOp_.resize(numOps);
    insertForOp_.assign(numOps, nullptr);
    audioSourceForOp_.assign(numOps, nullptr);
    sessionSourceForOp_.assign(numOps, nullptr);
    sessionScratch_.clear();
    sessionScratch_.resize(numOps);
    midiSourceForOp_.assign(numOps, nullptr);
    meterForOp_.assign(numOps, nullptr);
    measureForOp_.assign(numOps, nullptr);
    trackInputForOp_.assign(numOps, nullptr);
    trackMidiForOp_.assign(numOps, nullptr);
    midiTapForOp_.assign(numOps, nullptr);
    midiOutTapsForOp_.assign(numOps, {});
    paramWindowForOp_.assign(numOps, ParamTable::DeviceWindow{});
    levelCurveForOp_.assign(numOps, -1);
    runSide_.assign(numOps, 0);
    for (std::size_t i = 0; i < numOps; ++i)
        runSide_[i] = runsAtCallback(plan.ops[i]) ? 1 : 0;
    guarded_ = handoffProblems(plan).empty();
    mixerParamForOp_.assign(numOps, OpMixerParams{});
    modSourceForOp_.assign(numOps, std::span<const int>{});

    // The detectors of the epoch being replaced, by the track each watches.
    // A modulation tap's envelope is state the way an LFO's phase is state, and
    // a structural republish during playback must not zero it: a source above
    // the threshold at that moment would read as a rising edge on the next
    // block and fire a trigger nothing played.
    // Shared rather than copied, on the terms the delay lines and the modifier
    // states are shared: the executor being replaced is still rendering while
    // this one is prepared, and a tap's envelope is written on the audio thread
    // by exactly that render. Copying it here would be a read racing a write,
    // and would carry a half-updated detector, which is the spurious edge the
    // carry exists to prevent.
    // Keyed by the tap rather than by the track, because a track has two of
    // them: one where its triggers key off and one where its followers listen.
    // The track alone would collapse the pair onto one entry, and the plan
    // taking that over would run both taps through a single detector, so a
    // level at one point would open and shut the gate at the other.
    using TapKey = std::tuple<TrackId, RackId, ChainId, int>;
    const auto tapKeyOf = [](const OpKey& key) {
        return TapKey{key.trackId, key.rackId, key.chainId, key.index};
    };
    std::map<TapKey, std::shared_ptr<TriggerDetector>> carriedTriggers;
    if (previous != nullptr && previous != this && previous->plan_ != nullptr)
        for (std::size_t i = 0; i < previous->plan_->ops.size(); ++i)
            if (const auto& op = previous->plan_->ops[i]; op.kind == OpKind::ModSource)
                carriedTriggers[tapKeyOf(op.key)] = previous->triggerForOp_[i];

    triggerForOp_.assign(numOps, nullptr);
    carriedTriggerDetectors_ = 0;
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind != OpKind::ModSource)
            continue;

        if (const auto found = carriedTriggers.find(tapKeyOf(plan.ops[i].key));
            found != carriedTriggers.end() && found->second != nullptr) {
            triggerForOp_[i] = found->second;
            ++carriedTriggerDetectors_;
        } else {
            triggerForOp_[i] = std::make_shared<TriggerDetector>();
        }
    }

    // A device the store keeps across the swap whose MIDI is now coming from
    // somewhere else: the note-off for what it is holding is going to the old
    // source's new destination, or nowhere. Only sources that left, because
    // one arriving beside the others takes nothing away (#2418).
    if (previous != nullptr && previous != this && previous->plan_ != nullptr) {
        const auto was = midiBehindDevices(*previous->plan_);
        const auto now = midiBehindDevices(plan);

        for (std::size_t i = 0; i < numOps; ++i) {
            const auto& op = plan.ops[i];
            if (op.kind != OpKind::Device)
                continue;

            const auto key = op.key.deviceKey();
            const auto before = was.find(key);
            const auto after = now.find(key);
            if (before == was.end() || after == now.end())
                continue;

            // Its own track's live input leaving takes back only the keys it holds, which the
            // input knows: a panic there cut every clip note the instrument was playing (#1898).
            auto release = std::make_unique<HeldRelease>();
            for (const auto& source : before->second)
                if (!after->second.contains(source) && source.trackId == op.key.trackId)
                    if (auto* input = previous->midiSourceOfKind(OpKind::MidiInput, source)) {
                        release->source = input;
                        release->input = source;
                        break;
                    }
            const auto lost = std::ranges::any_of(before->second, [&](const OpKey& source) {
                return !after->second.contains(source) &&
                       (release->source == nullptr ||
                        !carriesOnly(*previous->plan_, source, release->input));
            });

            // One the plan it replaces never got to render goes on to this one.
            if (auto* unspent = owedRelease(*previous, key);
                release->source == nullptr && unspent != nullptr &&
                !after->second.contains(unspent->input)) {
                release->source = unspent->source;
                release->input = unspent->input;
            }

            if (release->source != nullptr) {
                ensureSizeResident(release->midi,
                                   static_cast<std::size_t>(2 * kMaxMidiBytesPerPort));
                heldReleaseForOp_[i] = std::move(release);
            }

            // Recorded, not raised: this plan may still be refused, and a
            // debt raised for a routing change that was never published is a
            // panic on an instrument nothing rerouted. commitReroutes() writes
            // them once the swap is certain.
            if (lost)
                reroutedOps_.push_back(i);
        }
    }

    inMidiPrefix_.assign(numOps, 0);
    midiPrefix_.clear();
    paramLayout_ = 0;

    // The parameters of the table this plan is published with (#2117). Sized
    // here, on this thread, so the block that resolves them allocates nothing,
    // and looked up here so the block that reads them hashes nothing. A plan
    // published without a table renders devices with no parameters, which is
    // what every render did before there was a table at all.
    if (params != nullptr) {
        paramLayout_ = params->layoutFingerprint;
        for (auto& side : paramSides_) {
            side.values.prepare(params->size());
            side.scratch.assign(static_cast<std::size_t>(std::max(params->maxLinksPerParam, 0)),
                                ModContribution{});
            side.segments.assign(static_cast<std::size_t>(side.values.segmentCapacity()),
                                 ParamSegment{});
        }

        // The modifier engines, and whatever the epoch being replaced has
        // already turned. Shared rather than copied: the audio thread is still
        // inside that executor until the swap, so an LFO carried across one
        // goes on from where it is rather than from where it was read. The
        // callback's runtime takes the same states from the ahead one's.
        paramSides_[0].mods.prepare(*params, context,
                                    previous == nullptr ? nullptr : &previous->paramSides_[0].mods);
        paramSides_[1].mods.prepare(*params, context, &paramSides_[0].mods);

        for (std::size_t i = 0; i < numOps; ++i) {
            const auto& op = plan.ops[i];
            if (op.kind == OpKind::Device || readsInsertControls(op)) {
                paramWindowForOp_[i] = params->windowFor(op.key.deviceKey());
                const auto curve =
                    std::ranges::find_if(params->modifiers, [&op](const ParamModifier& modifier) {
                        return modifier.key.scope == ParamKey::Scope::Device &&
                               modifier.key.device == op.key.deviceKey() &&
                               modifier.kind == ModKind::Lfo && modifier.lfo.invertOutput;
                    });
                if (curve != params->modifiers.end())
                    levelCurveForOp_[i] =
                        static_cast<int>(std::distance(params->modifiers.begin(), curve));
                continue;
            }

            // The mixer ops a lane or a link can reach. A rack's output is not addressable in
            // the model, so it keeps the published value.
            ParamKey key;
            key.scope = ParamKey::Scope::Track;
            key.trackId = op.key.trackId;

            if (op.kind == OpKind::Fader && op.key.role == OpRole::TrackFader) {
                key.kind = ParamKey::Kind::TrackVolume;
                mixerParamForOp_[i].gain = params->find(key);
                key.kind = ParamKey::Kind::TrackPan;
                mixerParamForOp_[i].pan = params->find(key);
            } else if (const auto selector = chainSelectorKeyFor(op); selector.has_value()) {
                mixerParamForOp_[i].selector = params->find(*selector);
                if (auto fader = chainVolumeKeyFor(op); fader.has_value()) {
                    mixerParamForOp_[i].gain = params->find(*fader);
                    fader->kind = ParamKey::Kind::ChainPan;
                    mixerParamForOp_[i].pan = params->find(*fader);
                }
            } else if (const auto delay = chainNoteDelayKeyFor(op); delay.has_value()) {
                mixerParamForOp_[i].noteDelay = params->find(*delay);
            } else if (op.kind == OpKind::Fader && op.key.role == OpRole::RackChainFader &&
                       op.padLevelParam >= 0) {
                // The exception to the line above: a Drum Grid's pad level and
                // pan are real parameters of the device that owns the pad, so a
                // lane over them has to reach this fader. Asked by slot, since
                // the owner's window carries only the parameters it declared.
                mixerParamForOp_[i].gain =
                    params->deviceParam(op.key.deviceKey(), op.padLevelParam);
                mixerParamForOp_[i].pan = params->deviceParam(op.key.deviceKey(), op.padPanParam);
            } else if (op.kind == OpKind::SendTap) {
                key.kind = ParamKey::Kind::SendLevel;
                key.index = op.key.index;
                mixerParamForOp_[i].gain = params->find(key);
            } else if (op.kind == OpKind::ModSource) {
                // The far end of the edge the compiler emitted, resolved once
                // here. Both compilers worked the routing out from the same
                // rule (ModSources.hpp), so a tap with nothing on the far end
                // is the two having drifted rather than a project that has one.
                modSourceForOp_[i] = paramSides_[0].mods.listenersOf(op.key.trackId);
            }
        }
    }

    // The values a host asked to read back, resolved to the indices the block
    // already has (#2122). A key with a parameter index is a parameter of the
    // table; a modifier key has none and is looked for in the runtime, which is
    // where the output it names is published.
    //
    // A key neither the table nor the runtime has binds nothing and is not
    // reported, which is the ordinary answer rather than a fault: the table
    // carries a mixer value, a macro or a modifier's rate only while something
    // reaches it, so a host drawing an unautomated fader is asking about a
    // number the engine does not move. It is kept anyway, because the swap has
    // to clear it: a tap that used to be published and now is not would
    // otherwise freeze where the last plan left it.
    //
    // Outside the block above rather than inside it, because a plan published
    // with no table at all is the same situation seen from further away. It
    // publishes nothing, so every tap the bindings offered is one of these; a
    // loop that only ran when there was a table would leave them all frozen at
    // whatever the last plan that had one wrote.
    for (const auto& [key, tap] : bindings.valueTaps) {
        if (tap == nullptr)
            continue;

        if (params != nullptr) {
            if (const auto param = params->find(key); param != INVALID_PARAM_ID) {
                paramTaps_.push_back(BoundValueTap{param, tap});
                continue;
            }

            // A reading its kind does not have binds nothing.
            const bool named = key.kind == ParamKey::Kind::ModParam && key.index < 0;
            const auto modifier = named ? paramSides_[0].mods.indexOf(modifierOf(key)) : -1;
            if (modifier >= 0 &&
                ModRuntime::hasReading(params->modifiers[static_cast<std::size_t>(modifier)],
                                       key.index)) {
                modTaps_.push_back(BoundValueTap{modifier, tap, key.index});
                continue;
            }
        }

        unboundTaps_.push_back(tap);
    }

    // Which ops the block can render before it resolves anything. In plan
    // order, which is dependency order, so a producer is decided before the ops
    // reading it are asked about (PlanExecutor.hpp says what this buys).
    for (std::size_t i = 0; i < numOps; ++i) {
        const auto& op = plan.ops[i];

        const bool onlyMidi =
            !op.outputs.empty() && std::ranges::all_of(op.outputs, [](const PortDesc& port) {
                return port.kind == SignalKind::Midi;
            });

        const bool fedByPrefix = std::ranges::all_of(op.inputs, [&](const PortRef& input) {
            return !input.valid() || inMidiPrefix_[static_cast<std::size_t>(input.op)] != 0;
        });

        if (!onlyMidi || !fedByPrefix)
            continue;

        inMidiPrefix_[i] = 1;
        midiPrefix_.push_back(static_cast<OpId>(i));
    }

    for (auto& mono : detectMono_)
        mono.assign(static_cast<std::size_t>(std::max(context.maxBlockSize, 0)), 0.0f);

    const auto describe = [&plan](std::size_t index) { return describeOp(plan, index); };

    const auto findAudioSource = [](const auto& map, TrackId trackId) -> EngineAudioSource* {
        const auto found = map.find(trackId);
        return found == map.end() ? nullptr : found->second;
    };
    const auto findMidiSource = [](const auto& map, TrackId trackId) -> EngineMidiSource* {
        const auto found = map.find(trackId);
        return found == map.end() ? nullptr : found->second;
    };

    liveSession_ = bindings.liveSession;

    for (std::size_t i = 0; i < numOps; ++i) {
        const auto& op = plan.ops[i];
        const auto trackId = op.key.trackId;

        switch (op.kind) {
            // The arrangement and the session of one track, in one op: only one of them sounds
            // outside a hand-over. A session source is reported only by a host that has a
            // launcher at all, which is what a non-empty binding map says (#2301).
            case OpKind::ClipAudio:
                audioSourceForOp_[i] = findAudioSource(bindings.clipAudio, trackId);
                if (audioSourceForOp_[i] == nullptr)
                    messages.push_back(describe(i) + "no clip audio source bound for track " +
                                       std::to_string(trackId) + ", it renders silence");

                sessionSourceForOp_[i] = findAudioSource(bindings.sessionAudio, trackId);
                if (sessionSourceForOp_[i] != nullptr)
                    sessionScratch_[i].prepare(context.numChannels, context.maxBlockSize);
                else if (!bindings.sessionAudio.empty())
                    messages.push_back(describe(i) + "no session audio source bound for track " +
                                       std::to_string(trackId) + ", its session is silent");
                break;

            // Not reported here: an input op is compiled whether or not the
            // track is monitoring, so what makes an unbound one worth saying is
            // the values, and those arrive again without a prepare (#2612).
            // reportUnboundInputs below answers for the values this plan is
            // published with, and publishValues asks again for every set after.
            case OpKind::AudioInput:
                audioSourceForOp_[i] = findAudioSource(bindings.audioInputs, trackId);
                break;

            case OpKind::SessionMidi:
                midiSourceForOp_[i] = findMidiSource(bindings.sessionMidi, trackId);
                if (midiSourceForOp_[i] == nullptr && !bindings.sessionMidi.empty())
                    messages.push_back(describe(i) + "no session MIDI source bound for track " +
                                       std::to_string(trackId) + ", it renders nothing");
                break;

            case OpKind::ClipMidi:
                midiSourceForOp_[i] = findMidiSource(bindings.clipMidi, trackId);
                if (midiSourceForOp_[i] == nullptr)
                    messages.push_back(describe(i) + "no clip MIDI source bound for track " +
                                       std::to_string(trackId) + ", it renders nothing");
                break;

            // Only where a live input was ever going to arrive. An offline
            // render binds no hardware by definition, so an unbound input op is
            // its correct answer rather than a defect to report (#2628).
            case OpKind::MidiInput:
                midiSourceForOp_[i] = findMidiSource(bindings.midiInputs, trackId);
                if (midiSourceForOp_[i] == nullptr && bindings.liveSession)
                    messages.push_back(describe(i) + "no live MIDI input bound for track " +
                                       std::to_string(trackId) + ", it renders nothing");
                break;

            case OpKind::Device: {
                const auto found = bindings.devices.find(op.key.deviceKey());
                if (found == bindings.devices.end() || found->second == nullptr) {
                    // Passing audio through is what the current engine does
                    // with a plugin that failed to load, and it keeps the rest
                    // of the chain testable instead of silencing the track.
                    messages.push_back(describe(i) + "no device bound for " +
                                       toString(op.key.deviceKey()) + ", it passes audio through");
                    break;
                }
                deviceForOp_[i] = found->second;

                if (const auto owed = bindings.deviceMidiPanicEpoch.find(op.key.deviceKey());
                    owed != bindings.deviceMidiPanicEpoch.end())
                    midiPanicForOp_[i] = owed->second;
                break;
            }

            case OpKind::InsertSend:
            case OpKind::InsertReturn: {
                // Both halves resolve to one object, because a round trip is
                // one thing: an implementation handed a separately bound sink
                // and source would be rebuilding the pairing the plan already
                // did (#2245).
                if (op.key.role == OpRole::TrackMidiOut) {
                    // A port that is not there now is the user's to plug in: the track
                    // plays on, and a render never compiles one.
                    if (const auto out = bindings.trackMidiOuts.find(op.key.trackId);
                        out != bindings.trackMidiOuts.end())
                        insertForOp_[i] = out->second;
                    break;
                }
                const auto found = bindings.inserts.find(op.key.deviceKey());
                if (found == bindings.inserts.end() || found->second == nullptr) {
                    // Reported, unlike a device that failed to load, which
                    // passes audio through. There is no passing through here:
                    // an insert with nothing behind it sends into nothing and
                    // its return has nothing to answer with, so a render that
                    // went ahead would be a render of a project with the
                    // outboard unplugged and no way to tell from the audio.
                    messages.push_back(describe(i) + "no insert bound for " +
                                       toString(op.key.deviceKey()) +
                                       ", nothing leaves the machine and its return is silent");
                    break;
                }
                insertForOp_[i] = found->second;
                break;
            }

            case OpKind::Meter: {
                // Silently optional, unlike every other binding above. A meter
                // is the one op whose runtime object exists for something
                // outside the render: unbound, the op still passes its audio
                // on, and the only thing missing is a display nobody asked for.
                // Reporting it would put a line per track and per device slot
                // in front of every host that renders without a mixer, which is
                // every offline render there is.
                if (const auto measure = bindings.measureTaps.find(op.key);
                    measure != bindings.measureTaps.end())
                    measureForOp_[i] = measure->second;
                if (const auto input = bindings.trackInputTaps.find(op.key);
                    input != bindings.trackInputTaps.end())
                    trackInputForOp_[i] = input->second;
                const auto found = bindings.meters.find(op.key);
                if (found == bindings.meters.end() || found->second == nullptr)
                    break;
                meterForOp_[i] = found->second;
                ++boundMeterCount_;
                break;
            }

            case OpKind::MergeMidi:
            case OpKind::MidiNoteGate:
            case OpKind::MidiZoneSplit:
            case OpKind::ModSource: {
                // Optional for the same reason a meter is, and silent for the
                // same reason: an observation point nobody is watching is the
                // ordinary case, and reporting one would put a line per track in
                // front of every render that is not being observed.
                if (const auto routed = bindings.trackMidiTaps.find(op.key);
                    routed != bindings.trackMidiTaps.end())
                    trackMidiForOp_[i] = routed->second;
                const auto found = bindings.midiTaps.find(op.key);
                if (found == bindings.midiTaps.end() || found->second == nullptr)
                    break;
                midiTapForOp_[i] = found->second;
                break;
            }

            default:
                break;
        }
    }

    const auto chainFaderOf = [&plan, numOps](const OpKey& site) {
        if (site.chainId != INVALID_CHAIN_ID)
            for (std::size_t i = 0; i < numOps; ++i) {
                const auto& key = plan.ops[i].key;
                if (key.role == OpRole::RackChainFader && key.trackId == site.trackId &&
                    key.rackId == site.rackId && key.chainId == site.chainId &&
                    key.segment == site.segment)
                    return static_cast<OpId>(i);
            }
        return INVALID_OP_ID;
    };
    std::map<OpKey, std::vector<MidiOutTap>> watched;
    for (const auto& point : plan.midiOutPoints)
        if (const auto found = bindings.midiTaps.find(point.key);
            found != bindings.midiTaps.end() && found->second != nullptr)
            watched[point.source].push_back(
                {.port = point.port, .tap = found->second, .chainFader = chainFaderOf(point.site)});
    if (!watched.empty())
        for (std::size_t i = 0; i < numOps; ++i)
            if (const auto found = watched.find(plan.ops[i].key); found != watched.end())
                midiOutTapsForOp_[i] = found->second;

    // --- what the bindings decide -------------------------------------------
    //
    // Everything below reads the instances rather than the plan or the model. A
    // plugin only reports its latency once it is loaded and prepared, which is
    // now, and how many samples each delay holds decides which ports can share
    // a buffer. So the two passes run here, in this order, on every prepare.

    std::vector<int> deviceLatency(numOps, 0);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (const auto* device = deviceForOp_[i]; device != nullptr)
            deviceLatency[i] = device->latencySamples();

        // An insert's round trip goes in the same array, on the return op,
        // which is where it is incurred: what left is coming back late, and
        // everything downstream of the return is what has to be aligned against
        // it. The send declares none -- nothing waits on it, because nothing
        // reads it -- and the latency pass below has no idea any of this is an
        // insert, which is the whole point (#2245).
        if (plan.ops[i].kind == OpKind::InsertReturn)
            if (const auto* insert = insertForOp_[i]; insert != nullptr)
                deviceLatency[i] = insert->latencySamples();
    }

    // Through resolveLayout rather than the three passes inline, because the
    // plan goldens (#2076) pin what a prepare resolves and have to be resolving
    // it the same way. Two callers running the same three lines is how a step
    // added to one of them silently stops being pinned by the other.
    const auto prepared = resolveLayout(plan, deviceLatency);
    const auto& latency = prepared.latency;
    const auto& layout = prepared.buffers;

    portOffsets_ = prepared.portOffsets;
    latencySamples_ = latency.outputLatency;

    timeForOp_.resize(numOps);
    if (params != nullptr)
        paramDelays_.resize(params->size());
    std::map<int, std::size_t> clocks;
    for (std::size_t i = 0; i < numOps; ++i) {
        const int delay = latency.inputLatency[i];
        if (delay == 0)
            continue;
        const auto& mixer = mixerParamForOp_[i];
        const auto window = paramWindowForOp_[i];
        for (int j = 0; j < window.count; ++j)
            paramDelays_[window.first + j] = delay;
        for (auto param : {mixer.gain, mixer.pan, mixer.selector, mixer.noteDelay})
            if (param != INVALID_PARAM_ID)
                paramDelays_[param] = delay;
        timeForOp_[i] = clocks.try_emplace(delay, clocks.size() + 1).first->second;
    }
    for (const auto& entry : clocks)
        inputDelays_.push_back(entry.first);
    const bool carryTime =
        previous && previous != this && previous->context_.sampleRate == context.sampleRate;
    for (std::size_t s = 0; s < paramSides_.size(); ++s) {
        auto& side = paramSides_[s];
        side.times.resize(clocks.size() + 1);
        if (clocks.empty())
            continue;
        const auto maxDelay = clocks.rbegin()->first;
        side.timeline.prepare(maxDelay, carryTime ? &previous->paramSides_[s].timeline : nullptr);
        if (params != nullptr) {
            side.delayed.prepare(params->size());
            side.randomHistory.resize(params->modifiers.size());
            // Both sides share each walk, just as ModRuntime does. Only the
            // side owning the modifier in this epoch writes its history.
            const auto* source = s != 0      ? &paramSides_[0]
                                 : carryTime ? &previous->paramSides_[0]
                                             : nullptr;
            for (std::size_t m = 0; m < params->modifiers.size(); ++m) {
                const auto& mod = params->modifiers[m];
                if (mod.kind != ModKind::Random)
                    continue;
                const auto old = source ? source->mods.indexOf(mod.key) : -1;
                const auto* history =
                    old >= 0 && static_cast<std::size_t>(old) < source->randomHistory.size()
                        ? &source->randomHistory[old]
                        : nullptr;
                side.randomHistory[m].prepare(maxDelay, history);
            }
        }
        for (const auto& [delay, index] : clocks) {
            auto& time = side.times[index];
            time.delay = delay;
            if (params != nullptr)
                time.modulation.resize(params->modifiers.size());
        }
    }
    portSlots_ = layout.portSlots;
    writesInPlace_ = layout.writesInPlace;

    audioSlots_.resize(static_cast<std::size_t>(layout.numAudioSlots));
    for (auto& buffer : audioSlots_)
        buffer.prepare(context_.numChannels, context_.maxBlockSize);

    // Reserving a flat amount per MIDI port is not enough: a merge carries
    // everything that reaches it, so fan-in outgrows any fixed figure and the
    // first block that does grows a buffer on the callback. The bound is
    // computed through the MIDI graph instead, which ops being in dependency
    // order makes a single forward pass. Producers are capped by contract
    // (kMaxMidiBytesPerPort), and that cap is what the sums are built from.
    //
    // Ports sharing a buffer changes what that bound is for: one port at a time
    // is live in a slot, so a slot has to hold the largest of its users rather
    // than the sum of them.
    const auto numPorts = static_cast<std::size_t>(portOffsets_.back());
    std::vector<int> portMidiBytes(numPorts, kMaxMidiBytesPerPort);
    const auto flatPort = [this](const PortRef& ref) {
        return static_cast<std::size_t>(portOffsets_[static_cast<std::size_t>(ref.op)]) + ref.port;
    };

    const auto sweep = [&] {
        for (std::size_t i = 0; i < numOps; ++i) {
            const auto& op = plan.ops[i];

            if (op.kind == OpKind::Delay) {
                if (op.outputs.front().kind != SignalKind::Midi)
                    continue;
                // A delay's output block covers one block's worth of its input's
                // time, and that stretch falls across two of the spans the budget
                // is counted over unless the delay is a whole number of them. Zero
                // is not a delay at all: the op does not run, and the port is its
                // input's.
                const auto carried = portMidiBytes[flatPort(op.inputs.front())];
                portMidiBytes[static_cast<std::size_t>(portOffsets_[i])] =
                    latency.delaySamples[i] == 0 ? carried : 2 * carried;
                continue;
            }

            // Everything that carries MIDI on from what reached it. A merge is the
            // obvious one and a fader carries a rack chain's MIDI out beside its
            // audio, but a conduit is a conduit: a note gate passes on whatever
            // falls in its range, and a handoff passes on all of it.
            //
            // A Device is deliberately not one. Its MIDI output port carries what
            // the device produced and nothing it was handed: MIDI thru is the
            // compiler's merge behind the device (OpRole::ChainMidiMerge), which is
            // the only way a host can offer it over a plugin it does not write, and
            // a device doing it as well made every note a pair (#2345). So a device
            // is a producer like any other and its port stays at the budget every
            // port starts on.
            //
            // Unless it says otherwise: a MIDI FX that consumes notes hands the
            // rest of the channel on, since thru would bring the notes back with
            // it (#2417). Its port holds what it makes and what reached it, and
            // what reached it is a merge's sum rather than one producer's budget.
            if (op.kind == OpKind::Device) {
                const auto* device = deviceForOp_[i];
                const auto hasMidiOut =
                    op.outputs.size() > 1 && op.outputs[1].kind == SignalKind::Midi;
                if (device == nullptr || !device->forwardsMidiInput() || !hasMidiOut)
                    continue;

                const auto reaching = op.inputs.size() > 1 && op.inputs[1].valid()
                                          ? portMidiBytes[flatPort(op.inputs[1])]
                                          : 0;
                portMidiBytes[static_cast<std::size_t>(portOffsets_[i]) + 1] =
                    kMaxMidiBytesPerPort + reaching;
                continue;
            }

            if (op.kind != OpKind::MergeMidi && op.kind != OpKind::Fader &&
                op.kind != OpKind::MidiNoteGate && op.kind != OpKind::MidiZoneSplit &&
                op.kind != OpKind::Handoff)
                continue;

            int carried = 0;
            for (const auto& input : op.inputs) {
                if (!input.valid())
                    continue;
                if (plan.ops[static_cast<std::size_t>(input.op)]
                        .outputs[static_cast<std::size_t>(input.port)]
                        .kind != SignalKind::Midi)
                    continue;
                carried += portMidiBytes[flatPort(input)];
            }

            // A split with variations also stops what each hit cuts: at most one message per note
            // it sent there, and one per channel for the notes of earlier blocks.
            const auto incoming = carried;
            if (!op.hitRoutes.empty())
                carried = 2 * carried + 16 * kMidiShortMessageBytes;

            for (std::size_t port = 0; port < op.outputs.size(); ++port)
                if (op.outputs[port].kind == SignalKind::Midi)
                    portMidiBytes[static_cast<std::size_t>(portOffsets_[i]) + port] = carried;
            // Its hits port: each hit opens or closes each chain at most once.
            if (!op.hitRoutes.empty())
                portMidiBytes[static_cast<std::size_t>(portOffsets_[i])] =
                    incoming * op.hitRoutes.size();
        }
    };

    sweep();

    midiSlots_.resize(static_cast<std::size_t>(layout.numMidiSlots));
    midiSlotPanic_.assign(static_cast<std::size_t>(layout.numMidiSlots), 0);
    midiByteBounds_.assign(static_cast<std::size_t>(layout.numMidiSlots), 0);
    for (std::size_t i = 0; i < numOps; ++i) {
        for (std::size_t port = 0; port < plan.ops[i].outputs.size(); ++port) {
            if (plan.ops[i].outputs[port].kind != SignalKind::Midi)
                continue;
            const auto flat = static_cast<std::size_t>(portOffsets_[i]) + port;
            auto& bound = midiByteBounds_[static_cast<std::size_t>(portSlots_[flat])];
            bound = std::max(bound, portMidiBytes[flat]);
        }
    }

    for (std::size_t slot = 0; slot < midiSlots_.size(); ++slot)
        ensureSizeResident(midiSlots_[slot], static_cast<std::size_t>(midiByteBounds_[slot]));

    midiFractions_.clear();
    for (const auto bound : midiByteBounds_)
        midiFractions_.emplace_back(static_cast<std::size_t>(bound / kMidiShortMessageBytes + 1));

    // Tell every bound device how much MIDI can reach it and how much it may
    // write, now that the sums are known and while there is still a thread that
    // may allocate.
    //
    // A device can work out neither for itself: kMaxMidiBytesPerPort is what
    // one producer may write, and a device fed by a merge is fed the sum of
    // several. Sizing from the constant is how a device on a track with two
    // MIDI sources silently drops the second one's tail on the way in. The two
    // figures differ for that reason and no other now that thru is the plan's
    // (#2345): a device writes one producer's worth and may read far more.
    // The executor is the only thing that knows, so it is the thing that says.
    //
    // The input is the slot's bound and the output is the port's own. A slot
    // holds the largest of the ports sharing it, which is the right size for a
    // buffer to read from and the wrong figure to write against: everything
    // downstream reserved its room from this port's figure, not its
    // neighbour's.
    for (std::size_t i = 0; i < numOps; ++i) {
        auto* device = deviceForOp_[i];
        if (device == nullptr)
            continue;

        const auto& op = plan.ops[i];
        const auto hasMidiIn = op.inputs.size() > 1 && op.inputs[1].valid();
        device->setMidiInputBoundBytes(
            hasMidiIn ? midiByteBounds_[static_cast<std::size_t>(slotFor(op.inputs[1]))] : 0);

        const auto hasMidiOut = op.outputs.size() > 1 && op.outputs[1].kind == SignalKind::Midi;
        device->setMidiOutputBoundBytes(
            hasMidiOut ? portMidiBytes[static_cast<std::size_t>(portOffsets_[i]) + 1] : 0);
    }

    // Delay lines, for the edges that turned out to need one. A plan with no
    // latency in it allocates nothing here, which is the whole point of
    // resolving the counts before anything is sized.
    //
    // A line the differ matched is taken over rather than built, so what was in
    // flight when the plan changed comes out of the new one instead of being
    // replaced by that many samples of silence. Taken over means shared: the
    // audio thread is still rendering through the executor it came from, so
    // preparing it here would clear a ring being read. Anything that cannot be
    // shared as it stands is built fresh beside it and the old one goes when
    // its epoch does.
    // Not this executor: reset() has already emptied what a carry would read,
    // and an executor cannot take over from itself in any case. A caller
    // re-preparing in place is starting again, and gets what it asked for.
    const auto carry = previous != nullptr && previous != this && previous->plan_ != nullptr
                           ? diffPlans(*previous->plan_, plan)
                           : PlanDiff{};

    const auto carriedFrom = [&carry](std::size_t op) {
        return carry.carriedFrom.empty() ? INVALID_OP_ID : carry.carriedFrom[op];
    };

    audioDelayForOp_.assign(numOps, -1);
    midiDelayForOp_.assign(numOps, -1);
    for (std::size_t i = 0; i < numOps; ++i) {
        const auto samples = latency.delaySamples[i];
        if (plan.ops[i].kind != OpKind::Delay || samples <= 0)
            continue;

        const auto from = carriedFrom(i);

        if (plan.ops[i].outputs.front().kind == SignalKind::Audio) {
            std::shared_ptr<AudioDelayLine> line;
            if (from != INVALID_OP_ID)
                if (const auto& adopted = previous->audioDelayFor(from);
                    adopted != nullptr && adopted->hasConfiguration(context_.numChannels, samples,
                                                                    context_.maxBlockSize)) {
                    line = adopted;
                    ++carriedDelayLines_;
                }

            if (line == nullptr) {
                line = std::make_shared<AudioDelayLine>();
                line->prepare(context_.numChannels, samples, context_.maxBlockSize);
            }

            audioDelayForOp_[i] = static_cast<int>(audioDelays_.size());
            audioDelays_.push_back(std::move(line));
            continue;
        }

        // Everything the delay spans is in flight at once, counted in the spans
        // the port's budget is a budget over rather than in callbacks: how many
        // callbacks that stretch of timeline arrives in is the host's business
        // and would make this the wrong size. Two spare covers the one being
        // filled and the one being drained, neither of which lines up with
        // those spans.
        const auto blocks = samples / context_.maxBlockSize + 2;
        const auto capacity = blocks * portMidiBytes[flatPort(plan.ops[i].inputs.front())];

        std::shared_ptr<MidiDelayLine> line;
        if (from != INVALID_OP_ID)
            if (const auto& adopted = previous->midiDelayFor(from);
                adopted != nullptr && adopted->hasConfiguration(samples, capacity)) {
                line = adopted;
                ++carriedDelayLines_;
            }

        if (line == nullptr) {
            line = std::make_shared<MidiDelayLine>();
            line->prepare(samples, capacity);
        }

        midiDelayForOp_[i] = static_cast<int>(midiDelays_.size());
        midiDelays_.push_back(std::move(line));
    }

    bandSplitForOp_.assign(numOps, nullptr);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind != OpKind::BandSplit)
            continue;
        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            if (const auto& adopted = previous->bandSplitForOp_[static_cast<std::size_t>(from)];
                adopted != nullptr &&
                adopted->hasConfiguration(context_.sampleRate, context_.maxBlockSize)) {
                bandSplitForOp_[i] = adopted;
                continue;
            }
        auto splitter = std::make_shared<BandSplitter>();
        splitter->prepare(context_.sampleRate, context_.maxBlockSize);
        bandSplitForOp_[i] = std::move(splitter);
    }

    keyFilterForOp_.assign(numOps, nullptr);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind != OpKind::KeyFilter)
            continue;
        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            if (const auto& adopted = previous->keyFilterForOp_[static_cast<std::size_t>(from)];
                adopted != nullptr && adopted->hasConfiguration(context_.sampleRate)) {
                keyFilterForOp_[i] = adopted;
                continue;
            }
        auto filter = std::make_shared<KeyFilter>();
        filter->prepare(context_.sampleRate);
        keyFilterForOp_[i] = std::move(filter);
    }

    noteDelayForOp_.assign(numOps, nullptr);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind != OpKind::NoteDelay)
            continue;
        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            if (const auto& adopted = previous->noteDelayForOp_[static_cast<std::size_t>(from)];
                adopted != nullptr && adopted->hasConfiguration(context_.sampleRate)) {
                noteDelayForOp_[i] = adopted;
                continue;
            }
        auto line = std::make_shared<NoteDelayLine>();
        line->prepare(context_.sampleRate);
        noteDelayForOp_[i] = std::move(line);
    }

    chokeForOp_.assign(numOps, nullptr);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind != OpKind::Fader || plan.ops[i].chokedBy.none())
            continue;
        const auto fade = plan.ops[i].key.role == OpRole::RackChainCut ? HitRouter::kFadeSeconds
                                                                       : ChokeGate::kFadeSeconds;
        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            if (const auto& adopted = previous->chokeForOp_[static_cast<std::size_t>(from)];
                adopted != nullptr && adopted->hasConfiguration(context_.sampleRate, fade)) {
                chokeForOp_[i] = adopted;
                continue;
            }
        auto gate = std::make_shared<ChokeGate>();
        gate->prepare(context_.sampleRate, fade);
        chokeForOp_[i] = std::move(gate);
    }

    std::map<OpKey, std::shared_ptr<HitRouter>> routersBefore;
    if (previous != nullptr && previous != this && previous->plan_ != nullptr)
        for (std::size_t i = 0; i < previous->hitRouterForOp_.size(); ++i)
            if (previous->hitRouterForOp_[i] != nullptr)
                routersBefore.emplace(previous->plan_->ops[i].key, previous->hitRouterForOp_[i]);
    hitRouterForOp_.assign(numOps, nullptr);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].hitRoutes.empty())
            continue;
        if (const auto found = routersBefore.find(plan.ops[i].key);
            found != routersBefore.end() && found->second->hasConfiguration(context_.sampleRate)) {
            hitRouterForOp_[i] = found->second;
            continue;
        }
        hitRouterForOp_[i] = std::make_shared<HitRouter>();
        hitRouterForOp_[i]->prepare(context_.sampleRate);
    }

    // Crossfades, on the edges the pass that built this plan decided had moved.
    // A fade carried mid-ramp is shared with the executor it came from, exactly
    // as a delay line is: it is still running there until the swap, and the
    // whole point of re-emitting one is that it picks up where it had got to.
    const auto fadeSamples =
        std::max(1, static_cast<int>(std::lround(kCrossfadeSeconds * context_.sampleRate)));

    // Shared with the executor this one replaces, so a gate that was passing
    // still raises its all-notes-off when the same publish that changed the
    // shape also turned the monitor off. Starting every gate closed would call
    // that "already silent" and let the notes hang (#2612).
    notePassing_.assign(numOps, nullptr);
    zoneSplitForOp_.clear();
    zoneSplitForOp_.resize(numOps);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind == OpKind::MidiZoneSplit)
            zoneSplitForOp_[i] = std::make_unique<ZoneSplitState>();
        else if (plan.ops[i].kind != OpKind::MidiNoteGate)
            continue;

        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            notePassing_[i] = previous->notePassingFor(from);
        if (notePassing_[i] == nullptr)
            notePassing_[i] = std::make_shared<std::atomic<char>>(0);
    }

    crossfadeForOp_.assign(numOps, -1);
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind != OpKind::Crossfade)
            continue;

        // The two sides have to arrive together. Where they do not, the edit
        // moved latency along the edge, and the compensation for the new one is
        // a delay line that starts flushed: fading into it would fade in from
        // that many samples of silence, which is louder than the step it was
        // there to smooth. The op stays and passes the new side through.
        if (latency.portLatency[flatPort(plan.ops[i].inputs[0])] !=
            latency.portLatency[flatPort(plan.ops[i].inputs[1])])
            continue;

        std::shared_ptr<CrossfadeRamp> ramp;
        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            if (const auto& adopted = previous->crossfadeFor(from);
                adopted != nullptr && adopted->hasConfiguration(fadeSamples)) {
                ramp = adopted;
                ++carriedCrossfades_;
            }

        if (ramp == nullptr) {
            ramp = std::make_shared<CrossfadeRamp>();
            ramp->prepare(fadeSamples);
        }

        crossfadeForOp_[i] = static_cast<int>(crossfades_.size());
        crossfades_.push_back(std::move(ramp));
    }

    const auto selectFadeSamples =
        std::max(1, static_cast<int>(std::lround(kOutputSelectFadeSeconds * context_.sampleRate)));
    outputSelectForOp_.assign(numOps, nullptr);
    tapsMasterAtSelect_ = false;
    for (std::size_t i = 0; i < numOps; ++i) {
        if (plan.ops[i].kind != OpKind::OutputSelect)
            continue;
        tapsMasterAtSelect_ = true;
        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            if (const auto& adopted = previous->outputSelectFor(from);
                adopted != nullptr && adopted->hasConfiguration(selectFadeSamples)) {
                outputSelectForOp_[i] = adopted;
                continue;
            }
        auto fade = std::make_shared<OutputSelectFade>();
        fade->prepare(selectFadeSamples);
        outputSelectForOp_[i] = std::move(fade);
    }

    // Both halves of one cut route share a carry, paired by the track that
    // reads it and the signal its key names. Adopted across a recompile the way
    // a delay line is: a loop that is still sounding should not restart from
    // silence because something elsewhere in the project changed.
    feedbackForOp_.assign(numOps, -1);
    std::map<std::pair<TrackId, int>, int> carryForRoute;
    for (std::size_t i = 0; i < numOps; ++i) {
        const auto& op = plan.ops[i];
        if (op.kind != OpKind::FeedbackSend && op.kind != OpKind::FeedbackReturn)
            continue;

        const std::pair route{op.key.trackId, op.key.index};
        if (const auto found = carryForRoute.find(route); found != carryForRoute.end()) {
            feedbackForOp_[i] = found->second;
            continue;
        }

        std::shared_ptr<FeedbackCarry> carry;
        if (const auto from = carriedFrom(i); from != INVALID_OP_ID)
            if (const auto& adopted = previous->feedbackCarryFor(from);
                adopted != nullptr &&
                adopted->hasConfiguration(context_.numChannels, context_.maxBlockSize)) {
                carry = adopted;
                ++carriedFeedbackCarries_;
            }

        if (carry == nullptr) {
            carry = std::make_shared<FeedbackCarry>();
            carry->prepare(context_.numChannels, context_.maxBlockSize);
        }

        feedbackForOp_[i] = static_cast<int>(feedbackCarries_.size());
        carryForRoute.emplace(route, feedbackForOp_[i]);
        feedbackCarries_.push_back(std::move(carry));
    }

    silence_.prepare(context_.numChannels, context_.maxBlockSize);
    aheadOutput_.prepare(context_.numChannels, context_.maxBlockSize);
    noMidi_.clear();

    // The arena, as the render path sees it. Taken once, here, so that nothing
    // during a block goes through juce::AudioBuffer: making a block out of one
    // writes its isClear flag, and two ops reading the same port would be two
    // threads writing that byte at once.
    const auto channels = static_cast<std::size_t>(context_.numChannels);
    slotChannels_.assign((audioSlots_.size() + 1) * channels, nullptr);
    for (std::size_t slot = 0; slot < audioSlots_.size(); ++slot)
        for (std::size_t channel = 0; channel < channels; ++channel)
            slotChannels_[slot * channels + channel] =
                audioSlots_[slot].getWritePointer(static_cast<int>(channel));
    for (std::size_t channel = 0; channel < channels; ++channel)
        slotChannels_[audioSlots_.size() * channels + channel] =
            silence_.getWritePointer(static_cast<int>(channel));

    std::vector<int> handoffMidiBytes(numOps, 0);
    for (std::size_t i = 0; i < numOps; ++i)
        if (plan.ops[i].kind == OpKind::Handoff &&
            plan.ops[i].outputs.front().kind == SignalKind::Midi)
            handoffMidiBytes[i] = midiByteBounds_[static_cast<std::size_t>(
                slotFor(PortRef{static_cast<OpId>(i), 0}))];
    handoffs_.prepare(plan, renderAheadDepth_, context_.numChannels, context_.maxBlockSize,
                      handoffMidiBytes);
    // What crossed a handoff the replaced plan also had is still sounding: shared, as the
    // carried state is, so notes held across the swap are still ended by a later discard.
    std::map<OpKey, std::shared_ptr<CrossedNotes>> crossedBefore;
    if (previous != nullptr && previous->plan_ != nullptr)
        for (std::size_t i = 0; i < previous->crossedForOp_.size(); ++i)
            if (previous->crossedForOp_[i] >= 0)
                crossedBefore.emplace(
                    previous->plan_->ops[i].key,
                    previous->crossed_[static_cast<std::size_t>(previous->crossedForOp_[i])]);
    crossedForOp_.assign(numOps, -1);
    crossed_.clear();
    for (std::size_t i = 0; i < numOps; ++i)
        if (handoffMidiBytes[i] > 0) {
            crossedForOp_[i] = static_cast<int>(crossed_.size());
            const auto carried = crossedBefore.find(plan.ops[i].key);
            crossed_.push_back(carried != crossedBefore.end() ? carried->second
                                                              : std::make_shared<CrossedNotes>());
        }

    for (std::size_t i = 0; i < numOps; ++i) {
        const auto kind = plan.ops[i].kind;
        if (runSide_[i] == 0 &&
            (kind == OpKind::ClipAudio || kind == OpKind::ClipMidi || kind == OpKind::SessionMidi))
            aheadTracks_.push_back(plan.ops[i].key.trackId);
    }
    std::ranges::sort(aheadTracks_);
    aheadTracks_.erase(std::ranges::unique(aheadTracks_).begin(), aheadTracks_.end());

    planFingerprint_ = magda::engine::planFingerprint(plan);
    plan_ = &plan;

    for (auto& report : reportUnboundInputs(values))
        messages.push_back(std::move(report));

    return messages;
}

std::vector<std::string> PlanExecutor::reportUnboundInputs(const PlanValues* values) {
    std::vector<std::string> messages;
    if (plan_ == nullptr || !liveSession_)
        return messages;

    for (std::size_t i = 0; i < plan_->ops.size(); ++i) {
        const auto& op = plan_->ops[i];
        if (op.kind != OpKind::AudioInput || audioSourceForOp_[i] != nullptr)
            continue;
        if (!hearsLiveInput(*plan_, values, op.key.trackId))
            continue;
        if (!reportedUnboundInputs_.insert(static_cast<OpId>(i)).second)
            continue;

        messages.push_back(describeOp(*plan_, i) + "no live audio input bound for track " +
                           std::to_string(op.key.trackId) + ", it renders silence");
    }
    return messages;
}

juce::dsp::AudioBlock<float> PlanExecutor::audioBlock(std::size_t row, int numSamples) const {
    const auto channels = static_cast<std::size_t>(context_.numChannels);
    return {&slotChannels_[row * channels], channels, static_cast<std::size_t>(numSamples)};
}

juce::dsp::AudioBlock<float> PlanExecutor::audioIn(const PortRef& ref, int numSamples) const {
    // An unconnected slot reads the silence row, which is the last one and is
    // the reason the array has one more row than there are slots.
    return audioBlock(ref.valid() ? static_cast<std::size_t>(slotFor(ref)) : audioSlots_.size(),
                      numSamples);
}

juce::dsp::AudioBlock<float> PlanExecutor::audioOut(OpId op, int port, int numSamples) const {
    return audioBlock(static_cast<std::size_t>(slotFor(PortRef{op, port})), numSamples);
}

ConstBufferView PlanExecutor::audioOutView(OpId op, int port, int numSamples) const {
    const auto channels = static_cast<std::size_t>(context_.numChannels);
    const auto row = static_cast<std::size_t>(slotFor(PortRef{op, port}));
    return {&slotChannels_[row * channels], context_.numChannels, numSamples};
}

const juce::MidiBuffer& PlanExecutor::midiIn(const PortRef& ref) const {
    return ref.valid() ? midiSlots_[static_cast<std::size_t>(slotFor(ref))] : noMidi_;
}

juce::MidiBuffer& PlanExecutor::midiOut(OpId op, int port) {
    return midiSlots_[static_cast<std::size_t>(slotFor(PortRef{op, port}))];
}

const NoteFractions& PlanExecutor::fractionsIn(const PortRef& ref) const {
    return ref.valid() ? midiFractions_[static_cast<std::size_t>(slotFor(ref))] : noFractions_;
}

NoteFractions& PlanExecutor::fractionsOut(OpId op, int port) {
    return midiFractions_[static_cast<std::size_t>(slotFor(PortRef{op, port}))];
}

void PlanExecutor::commitReroutes(std::uint64_t epoch) {
    epoch_ = epoch;

    for (const auto op : reroutedOps_)
        if (auto* owed = midiPanicForOp_[op]; owed != nullptr)
            owed->store(epoch, std::memory_order_relaxed);
}

PlanExecutor::HeldRelease* PlanExecutor::owedRelease(const PlanExecutor& previous,
                                                     const DeviceKey& key) {
    for (std::size_t j = 0; j < previous.heldReleaseForOp_.size(); ++j)
        if (auto* release = previous.heldReleaseForOp_[j].get();
            release != nullptr && release->owed.load(std::memory_order_relaxed) &&
            previous.plan_->ops[j].key.deviceKey() == key)
            return release;
    return nullptr;
}

EngineMidiSource* PlanExecutor::midiSourceOfKind(OpKind kind, const OpKey& key) const {
    for (std::size_t j = 0; j < plan_->ops.size(); ++j)
        if (plan_->ops[j].kind == kind && plan_->ops[j].key == key)
            return midiSourceForOp_[j];
    return nullptr;
}

bool PlanExecutor::takeOwedPanic(std::atomic<std::uint64_t>* owed) const {
    if (owed == nullptr)
        return false;

    auto pending = owed->load(std::memory_order_relaxed);

    // Never a later epoch's: the plan that raised it is not the one rendering,
    // and a note played through this route before the swap still needs the
    // panic that plan is about to deliver. An earlier one's is this plan's to
    // deliver, since whoever it was owed by never got to.
    if (pending == 0 || pending > epoch_)
        return false;

    return owed->compare_exchange_strong(pending, 0, std::memory_order_relaxed);
}

bool PlanExecutor::midiInPanic(const PortRef& ref) const {
    return ref.valid() && midiSlotPanic_[static_cast<std::size_t>(slotFor(ref))] != 0;
}

void PlanExecutor::setMidiOutPanic(OpId op, int port, bool panic) {
    midiSlotPanic_[static_cast<std::size_t>(slotFor(PortRef{op, port}))] = panic ? 1 : 0;
}

PlanExecutor::BlockStart PlanExecutor::beginBlock(const PlanValues& values,
                                                  const BlockInfo& requested,
                                                  juce::AudioBuffer<float>& output) const {
    BlockStart start;
    output.clear();
    if (plan_ == nullptr)
        return start;

    // A host asking for more than the block the plan was prepared for would
    // otherwise leave the tail of its buffer silent with nothing saying so.
    jassert(requested.numSamples <= context_.maxBlockSize);

    start.block = requested;
    start.block.numSamples = std::min(requested.numSamples, context_.maxBlockSize);
    if (start.block.numSamples <= 0)
        return start;

    // Values are resolved against a plan and published separately from it, so
    // a table can outlive the plan it was made for. Matching op counts prove
    // nothing: a structural edit can replace ops and keep the count, and the
    // stale gains and mutes would land on whatever op now holds each index.
    // The fingerprint is what says the two belong together; without it, unity
    // is the safe reading.
    start.applyValues = appliesValues(values);
    start.render = true;
    return start;
}

void PlanExecutor::settleBlockTable(const PlanValues& values, int only) {
    // Null on a block whose values do not fit, which is the same block that
    // resolves nothing: a modifier addressed through the wrong table is
    // another modifier, and half a table is worse than none.
    const auto* table =
        appliesValues(values) && fitsParameters(values) ? values.params.get() : nullptr;
    for (std::size_t side = 0; side < blockTables_.size(); ++side)
        if (only < 0 || static_cast<int>(side) == only) {
            blockTables_[side] = table;
            blockValues_[side] = appliesValues(values) ? &values : nullptr;
        }
}

void PlanExecutor::renderMidiPrefix(const PlanValues& values, const BlockInfo& block, int only) {
    settleBlockTable(values, only);

    if (plan_ == nullptr)
        return;

    for (std::size_t s = 0; s < paramSides_.size(); ++s) {
        if (only >= 0 && static_cast<int>(s) != only)
            continue;
        auto& side = paramSides_[s];
        side.timeline.begin(block);
        for (auto& time : side.times)
            time.block = side.timeline.at(block, time.delay);
        side.timeline.end(block);
    }

    // The ops themselves. Nothing here reads a parameter, so a block whose
    // values do not apply renders exactly the same MIDI: what an op of this set
    // reads is a clip, an input queue, or another op of this set.
    const bool applyValues = appliesValues(values);
    for (const auto id : midiPrefix_)
        if (only < 0 || runSide_[static_cast<std::size_t>(id)] == only)
            renderOp(id, applyValues ? values.ops[static_cast<std::size_t>(id)] : kUnityValue,
                     block, silence_);

    // And then the notes in them, spent before the resolve rather than after,
    // which is the whole point of running the prefix early: a modifier gated by
    // a note hears it in the block the note is in.
    for (std::size_t i = 0; i < plan_->ops.size(); ++i) {
        const auto& op = plan_->ops[i];
        if (op.kind != OpKind::ModSource || modSourceForOp_[i].empty() ||
            (only >= 0 && runSide_[i] != only) || tableFor(i) == nullptr)
            continue;

        const auto& midi = op.inputs[1];
        if (midi.valid() && inMidiPrefix_[static_cast<std::size_t>(midi.op)] != 0)
            feedNoteTriggers(i, midiIn(midi), block);
    }
}

void PlanExecutor::feedNoteTriggers(std::size_t op, const juce::MidiBuffer& midi,
                                    const BlockInfo& block) {
    auto& mods = sideOfOp(op).mods;
    const auto& table = *tableFor(op);
    if (midi.isEmpty())
        return;

    // The host's view of the same notes, for its own copy of the modifiers (#3305).
    if (auto* tap = midiTapForOp_[op]; tap != nullptr)
        tap->write(midi, block);

    for (const auto index : modSourceForOp_[op]) {
        const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];
        if (mods.listensFor(index, table) != ModListen::Midi ||
            !hearsNotesAt(modifier, plan_->ops[op].key))
            continue;

        // A modifier living somewhere else is following this track rather than
        // playing it. The note-counting path refuses it by design, so a trigger
        // is the only door it has, and there is no note-off half: the gate is
        // left alone so the modifier runs its full cycle after a hit. It takes one trigger
        // for the block, at the first note its source passes.
        if (mods.drivenFromElsewhere(index, table)) {
            for (const auto metadata : midi) {
                const auto message = metadata.getMessage();
                if (!message.isNoteOn() || message.getNoteNumber() < modifier.triggerNoteLow ||
                    message.getNoteNumber() > modifier.triggerNoteHigh)
                    continue;
                mods.queueNote(index, table, block, metadata.samplePosition, ModNote::Trigger, -1,
                               message.getFloatVelocity());
                break;
            }
            continue;
        }

        // A modifier on the source hears its notes as its own, one at a time and each at its
        // sample (#3530), so the held count is right and the gate shuts when the last lifts.
        for (const auto metadata : midi) {
            const auto message = metadata.getMessage();
            const auto at = metadata.samplePosition;

            // The articulation lane's choice, for the modulators it names (#3885).
            if (const auto select = StateSelectMessage::parse(metadata.data, metadata.numBytes)) {
                if (select->device == stateAddressOf(modifier.key))
                    mods.queueNote(index, table, block, at, ModNote::State, select->state);
                continue;
            }

            const auto key = (message.getChannel() - 1) * 128 + message.getNoteNumber();

            if (message.isNoteOn())
                mods.queueNote(index, table, block, at, ModNote::On, key,
                               message.getFloatVelocity());
            else if (message.isNoteOff(true))
                mods.queueNote(index, table, block, at, ModNote::Off, key);
            else if (message.isAllNotesOff() || message.isAllSoundOff())
                mods.queueNote(index, table, block, at, ModNote::AllOff);
        }
    }
}

void PlanExecutor::renderModSource(OpId id, const BlockInfo& block) {
    const auto i = static_cast<std::size_t>(id);
    const auto& op = plan_->ops[i];

    if (tableFor(i) == nullptr || modSourceForOp_[i].empty())
        return;
    const auto& table = *tableFor(i);
    auto& detectMono = detectMono_[runSide_[i]];

    // The notes, where the prefix did not already spend them. A source whose
    // MIDI a device makes is not in the prefix, so its notes are read here and
    // land a block later, which is the same lag an audio trigger has.
    if (const auto& midi = op.inputs[1];
        midi.valid() && inMidiPrefix_[static_cast<std::size_t>(midi.op)] == 0)
        feedNoteTriggers(i, midiIn(midi), block);

    const auto& audio = op.inputs[0];
    if (!audio.valid())
        return;

    const auto numSamples = std::min(block.numSamples, static_cast<int>(detectMono.size()));
    if (numSamples <= 0)
        return;

    // Downmixed to mono by averaging the channels. A sum would make a stereo
    // source read six decibels louder than the same material in mono.
    auto in = audioIn(audio, numSamples);
    const auto channels = static_cast<int>(in.getNumChannels());
    const auto scale = channels > 0 ? 1.0f / static_cast<float>(channels) : 0.0f;

    juce::FloatVectorOperations::clear(detectMono.data(), numSamples);
    for (int c = 0; c < channels; ++c)
        juce::FloatVectorOperations::addWithMultiply(
            detectMono.data(), in.getChannelPointer(static_cast<std::size_t>(c)), scale,
            numSamples);

    const auto mono =
        std::span<const float>{detectMono}.first(static_cast<std::size_t>(numSamples));

    // The level a trigger keys off, which is the block's peak rather than the
    // mono average: a duck should follow whichever side is loud.
    float peak = 0.0f;
    for (int c = 0; c < channels; ++c)
        peak = std::max(peak, sdk::peakMagnitude(in.getChannelPointer(static_cast<std::size_t>(c)),
                                                 numSamples));

    auto* detector = triggerForOp_[i].get();
    if (detector == nullptr)
        return;

    // One envelope per source rather than one per modifier: a fast attack so a
    // transient opens the gate, a moderate release so it does not chatter, and
    // a threshold well above the noise a silent track leaves behind. Per block,
    // from the block's own length, so an offline render detects the same hits
    // as playback does.
    const auto blockMs = 1000.0 * numSamples / std::max(preparedContext().sampleRate, 1.0);
    const auto attack = 1.0f - std::exp(static_cast<float>(-blockMs / kTriggerAttackMs));
    const auto release = 1.0f - std::exp(static_cast<float>(-blockMs / kTriggerReleaseMs));

    detector->envelope +=
        (peak > detector->envelope ? attack : release) * (peak - detector->envelope);

    const bool rising = !detector->open && detector->envelope > kTriggerThreshold;
    const bool falling = detector->open && detector->envelope < kTriggerThreshold;
    if (rising || falling)
        detector->open = rising;

    // Which of a track's taps this is; the key's index is the point's ordinal.
    // A listener reads the one it names rather than whichever op ran.
    const auto point = static_cast<magda::ModTapPoint>(op.key.index);

    for (const auto index : modSourceForOp_[i]) {
        if (sideOfOp(static_cast<std::size_t>(id)).mods.listensFor(index, table) !=
            ModListen::Audio)
            continue;
        if (table.modifiers[static_cast<std::size_t>(index)].tap != point)
            continue;

        // The device's own op hears its key (playLevelCurve).
        if (table.modifiers[static_cast<std::size_t>(index)].sampleAccurate)
            continue;

        // A follower wants the samples; a trigger wants the edge. Both listen
        // to the same track and neither is the other's fallback.
        if (table.modifiers[static_cast<std::size_t>(index)].kind == ModKind::Follower) {
            sideOfOp(static_cast<std::size_t>(id)).mods.detectSource(index, table, mono);
            continue;
        }

        if (rising)
            sideOfOp(static_cast<std::size_t>(id)).mods.trigger(index, table);
        else if (falling)
            sideOfOp(static_cast<std::size_t>(id)).mods.setGated(index, table, true);
    }
}

magda::CurveClock PlanExecutor::playLevelCurve(OpId id,
                                               const juce::dsp::AudioBlock<const float>& input,
                                               const juce::dsp::AudioBlock<const float>& sidechain,
                                               const BlockInfo& block, int numSamples) {
    const auto i = static_cast<std::size_t>(id);
    const auto curve = levelCurveForOp_[i];
    const auto* table = tableFor(i);
    if (curve < 0 || table == nullptr)
        return {};

    auto& side = sideOfOp(i);
    const auto& key = ModRuntime::drivenFromElsewhere(curve, *table) ? sidechain : input;
    if (side.mods.playWithKey(curve, *table, key, numSamples)) {
        const auto& window = paramWindowForOp_[i];
        resolveParamsDrivenBy(curve, *table, side.values, side.mods, block, window.first,
                              window.count);
    }
    return side.mods.curveClock(curve, *table);
}

void PlanExecutor::resolveParameters(const PlanValues& values, const BlockInfo& block, int only) {
    settleBlockTable(values, only);

    // Two shapes have to match, and neither is something appliesValues can
    // see: it compares the plan's fingerprint and its op count, and a link
    // edit changes neither. A macro gaining its first link grows the table by
    // a slot, and a link added to the parameter that already had the most
    // widens the room one parameter's contributions are gathered in. Both
    // arrive on a table that belongs to this plan and neither fits what was
    // allocated for it.
    //
    // Empty rather than stale, and empty rather than partly applied: a device
    // gets a window of nothing, which is what it had before a table was ever
    // published, and the session escalates a publish of this shape into a
    // structural one so the emptiness lasts a block rather than for ever.
    const auto mine = [only](std::size_t side) {
        return only < 0 || static_cast<int>(side) == only;
    };
    const auto* table = blockTables_[only < 0 ? 0 : static_cast<std::size_t>(only)];
    if (table == nullptr) {
        for (std::size_t s = 0; s < paramSides_.size(); ++s)
            if (mine(s))
                paramSides_[s].values.beginBlock(block.numSamples);
        return;
    }

    // A table without a plan resolves whole on the first side.
    const bool whole = table->opSide.empty();
    for (std::size_t s = 0; s < paramSides_.size(); ++s) {
        if (!mine(s) || (whole && s != 0))
            continue;
        auto& side = paramSides_[s];
        const auto& order = whole ? table->order : table->sideOrder[s];
        const auto& moving = whole ? table->movingOrder : table->sideMovingOrder[s];
        resolveParamSteps(*table, side.values, side.scratch, side.segments, block, &side.mods,
                          order, moving);
        if (block.numSamples <= 0)
            continue;
        // A walk depends on the draws it has already taken. Read its actual
        // output before writing this block, including for sub-block delays.
        for (const auto& step : moving) {
            if (step.kind != ParamStep::Kind::Modifier || side.randomHistory.empty())
                continue;
            const auto i = step.index;
            const auto& mod = table->modifiers[i];
            if (mod.kind != ModKind::Random)
                continue;
            auto& history = side.randomHistory[i];
            const auto value = side.mods.value(i);
            if (mod.random.sync == ModSync::Transport)
                for (auto& time : side.times)
                    if (time.delay > 0)
                        time.modulation[i].value = history.past(time.delay, value);
            history.push(value, block.numSamples);
        }
        for (auto& time : side.times) {
            if (time.delay == 0)
                continue;
            resolveInputParams(*table, side.values, side.delayed, side.scratch, side.segments,
                               time.block, side.mods, order, moving, time.modulation, paramDelays_,
                               time.delay, context_.sampleRate);
        }
    }
    publishValueTaps(*table, only);
}

void PlanExecutor::clearUnboundValueTaps() {
    for (auto* tap : unboundTaps_)
        tap->clear();
}

void PlanExecutor::publishValueTaps(const ParamTable& table, int only) {
    // The position the parameter opens the block at, clamped, which is the same
    // answer a link reading it as a source gets. A knob draws where the value
    // is at the boundary for the same reason a device reads it there: what is
    // being drawn is what is being heard.
    for (const auto& bound : paramTaps_) {
        const auto side = sideIn(table.paramSide, static_cast<std::size_t>(bound.index));
        if (only < 0 || side == only)
            bound.tap->write(paramSides_[side].values.sourceValue(bound.index));
    }

    // The modifier's own output rather than anything downstream of it, so a
    // modifier editor animates the shape the modifier made and not the depth
    // some link applied to it. The depth belongs to the link, and a parameter
    // tap is where its effect shows.
    for (const auto& bound : modTaps_) {
        const auto side = sideIn(table.modifierSide, static_cast<std::size_t>(bound.index));
        if (only < 0 || side == only)
            bound.tap->write(paramSides_[side].mods.reading(bound.index, table, bound.reading));
    }
}

void PlanExecutor::process(const PlanValues& values, const BlockInfo& requestedBlock,
                           juce::AudioBuffer<float>& output) {
    // Flush-to-zero for everything this block runs (#2240). A device that feeds
    // its own output back through a filter decays into the denormal range and
    // stays there, where on Intel every multiply is a microcode trap; the mode
    // is per thread, so it is set where the render is and not once at startup.
    const juce::ScopedNoDenormals noDenormals;

    const auto start = beginBlock(values, requestedBlock, output);
    if (!start.render) {
        resolveParameters(values, start.block);
        return;
    }

    // The MIDI a block has before it has any audio, and the triggers in it.
    // First, so that a note-gated modifier is resolved with the note that
    // arrived in this block rather than with the one before it.
    renderMidiPrefix(values, start.block);

    resolveParameters(values, start.block);

    // In order, which is a schedule: ops are in dependency order, so everything
    // an op reads has already run by the time the walk reaches it. The prefix
    // is skipped rather than re-run: rendering a live input source twice would
    // consume the queue twice and drop half the notes.
    for (std::size_t i = 0; i < plan_->ops.size(); ++i) {
        if (inMidiPrefix_[i] != 0)
            continue;

        renderOp(static_cast<OpId>(i), start.applyValues ? values.ops[i] : kUnityValue, start.block,
                 output);
    }
}

bool PlanExecutor::processSide(int side, std::uint64_t sequence, const PlanValues& values,
                               const BlockInfo& requestedBlock, juce::AudioBuffer<float>& output,
                               const std::function<bool()>& underClaim) {
    // A table without sides resolves whole on the ahead side, which may be blocks early.
    // With session slots ahead, a roll's first block renders at the callback, so a launch from
    // stopped sounds with it and the ahead copies start from the real handles (#3316).
    const auto* table = appliesValues(values) ? values.params.get() : nullptr;
    const bool seedsLaunches =
        requestedBlock.started && (aheadState_ == nullptr || aheadState_->holdsLaunches());
    const bool splits = guarded_ && !seedsLaunches &&
                        (table == nullptr || (!table->opSide.empty() && table->sidesAgree));

    if (side == 0) {
        // Asked again under the claim: the callback may have rendered the block whole meanwhile.
        if (!handoffs_.canWrite(sequence, splits) || !handoffs_.claimForWriter())
            return false;
        if (!handoffs_.canWrite(sequence, splits)) {
            handoffs_.releaseClaim();
            return false;
        }
        // Before a whole block too: the callback then renders the ahead side's tracks, and
        // leaves their streams to this side. False abandons the block.
        if (underClaim && !underClaim()) {
            handoffs_.releaseClaim();
            return false;
        }
        if (!splits) {
            handoffs_.publishWhole(sequence);
            handoffs_.releaseClaim();
            return true;
        }
        if (aheadState_ != nullptr)
            aheadState_->beginAheadBlock(requestedBlock);
        handoffs_.beginWriting(sequence);
    }

    const juce::ScopedNoDenormals noDenormals;

    // The ahead side drives no hardware, so it has nothing to write into the callback's buffer.
    auto& target = side == 1 ? output : aheadOutput_;
    const auto start = beginBlock(values, requestedBlock, target);
    if (side == 0)
        handoffs_.writingAs(BlockStamp::of(start.block));

    if (side == 1) {
        // Heard through the handoffs when it was rendered ahead for this very block and these
        // values can be split. Anything else renders whole here, the ahead side's ops included,
        // which needs them to itself. A block the ahead side passed without rendering it for this
        // moment (a jump, a different callback size, a skip) costs what it rendered from here
        // on: forgotten, and rendered again after this one.
        auto published = handoffs_.published(sequence, BlockStamp::of(start.block));
        const auto rate = start.block.rate() > 0.0 ? start.block.rate() : context_.sampleRate;
        const auto quarter = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(0.25 * static_cast<double>(start.block.numSamples) /
                                          rate));
        const auto entered = std::chrono::steady_clock::now();
        // How long the writer gets before the block is claimed from it; half the block in all, so
        // at least half is left for the callback's own render.
        auto claimBy = entered + quarter;
        // A writer holding this very block is helped finish it: taking it over costs every ahead
        // track a jump, which panics and re-strikes their notes.
        bool claimed = false;
        // Once, however many waits the block goes through.
        auto waits = published == HandoffRing::Published::missing;
        const auto noteWait = [&] {
            if (std::exchange(waits, false))
                callbackTally_.writerWait += std::chrono::steady_clock::now() - entered;
        };
        if (splits && published == HandoffRing::Published::missing) {
            claimed = handoffs_.claimForCallback();
            if (!claimed) {
                published = helpWriter(sequence, BlockStamp::of(start.block),
                                       entered + 2 * quarter - quarter / 2);
                claimBy =
                    std::max(entered + 2 * quarter, std::chrono::steady_clock::now() + quarter / 2);
            }
        }
        if (published != HandoffRing::Published::split || !splits) {
            // A writer inside its ops gives the block up at the next one, waited for until claimBy,
            // so a writer that has stalled costs a miss, not a gap.
            if (!claimed) {
                const ProfileScope timed([](auto elapsed) {
                    BlockProfile::addPhase(BlockProfile::CallbackClaimWait, elapsed);
                });
                claimed = handoffs_.claimForCallbackBy(claimBy);
            }
            noteWait();
            if (claimed) {
                published = handoffs_.published(sequence, BlockStamp::of(start.block));
                const bool whole = published != HandoffRing::Published::split || !splits;
                if (whole) {
                    // What is discarded was never heard, notes ended in it included, so the ahead
                    // side meets this block as it would a jump: its sources chase, its devices
                    // release (BlockInfo::continuous).
                    discontinuousAhead_ =
                        published != HandoffRing::Published::whole && handoffs_.reached(sequence);
                    if (discontinuousAhead_)
                        handoffs_.discardFrom(sequence);
                    ++callbackTally_.wholeBlocks;
                    if (callbackRenderer_ != nullptr)
                        callbackRenderer_->renderWhole(values, requestedBlock, output);
                    else
                        process(values, requestedBlock, output);
                    if (aheadState_ != nullptr)
                        aheadState_->renderedWhole();
                    discontinuousAhead_ = false;
                    handoffs_.release(sequence);
                }
                handoffs_.releaseClaim();
                if (whole)
                    return true;
            } else {
                // The writer did not let go in time: the block cannot be rendered here.
                handoffMisses_.fetch_add(1, std::memory_order_relaxed);
                ++callbackTally_.missedBlocks;
                if (!splits) {
                    handoffs_.release(sequence);
                    return true;
                }
            }
        }
        noteWait();
        if (start.render)
            deliverHandoffs(sequence, start.block.numSamples,
                            published == HandoffRing::Published::split);
    } else {
        aheadBlock_ = sequence;
        aheadStamp_ = BlockStamp::of(start.block);
    }

    if (start.render && side == 1 && callbackRenderer_ != nullptr) {
        renderMidiPrefix(values, start.block, side);
        resolveParameters(values, start.block, side);
        callbackRenderer_->renderCallbackSide(values, start.block, target, start.applyValues);
    } else if (start.render && side == 0 && callbackRenderer_ != nullptr) {
        renderMidiPrefix(values, start.block, side);
        resolveParameters(values, start.block, side);
        // Published by whichever thread finishes the last op, so a stalled writer delays only
        // the next block; given up once the callback needs it (#3366).
        return callbackRenderer_->renderAheadSide(values, start.block, target, start.applyValues);
    } else if (start.render) {
        renderMidiPrefix(values, start.block, side);
        resolveParameters(values, start.block, side);

        for (std::size_t i = 0; i < plan_->ops.size(); ++i) {
            if (inMidiPrefix_[i] != 0 || runSide_[i] != side)
                continue;
            renderOp(static_cast<OpId>(i), start.applyValues ? values.ops[i] : kUnityValue,
                     start.block, target);

            // The callback needs the ops this block is in: given up halfway, and rendered again.
            if (side == 0 && handoffs_.callbackWaiting()) {
                finishAheadBlock(false);
                return false;
            }
        }
    } else {
        resolveParameters(values, start.block, side);
    }

    if (side == 0)
        finishAheadBlock(true);
    else
        handoffs_.release(sequence);
    return true;
}

void PlanExecutor::finishAheadBlock(bool rendered) {
    const auto sequence = *aheadBlock_;
    aheadBlock_.reset();
    if (rendered)
        handoffs_.publish(sequence, aheadStamp_);
    else
        handoffs_.abandon(sequence);
    handoffs_.releaseClaim();
}

HandoffRing::Published PlanExecutor::helpWriter(std::uint64_t sequence, const BlockStamp& stamp,
                                                std::chrono::steady_clock::time_point finishBy) {
    const ProfileScope timed(
        [](auto elapsed) { BlockProfile::addPhase(BlockProfile::WriterFinishWait, elapsed); });
    // Each op of a block that will be heard is one a whole render would run anyway, so only
    // idling has a deadline. One rendered for another moment is discarded: not waited for.
    auto published = handoffs_.published(sequence, stamp);
    while (published == HandoffRing::Published::missing && handoffs_.writerHolds() &&
           !handoffs_.writingAfter(sequence)) {
        const auto rendering = handoffs_.rendering(sequence, stamp);
        if (rendering == HandoffRing::Rendering::otherwise)
            break;
        const bool helped = rendering == HandoffRing::Rendering::asNeeded &&
                            callbackRenderer_ != nullptr && callbackRenderer_->helpAheadSide();
        if (!helped && std::chrono::steady_clock::now() >= finishBy)
            break;
        published = handoffs_.published(sequence, stamp);
    }
    // Afresh: the writer may have published the block just as the loop gave up on it.
    return handoffs_.published(sequence, stamp);
}

void PlanExecutor::writeHandoff(std::size_t op, int numSamples, bool required) {
    const auto block = *aheadBlock_;
    const auto in = required ? plan_->ops[op].inputs[0] : PortRef{};
    if (plan_->ops[op].outputs.front().kind == SignalKind::Audio) {
        auto entry = handoffs_.audio(op, block, numSamples);
        if (in.valid())
            entry.copyFrom(audioIn(in, numSamples));
        else
            entry.clear();
        return;
    }

    auto& midi = handoffs_.midi(op, block);
    auto& fractions = handoffs_.fractions(op, block);
    midi.clear();
    fractions.clear();
    if (in.valid()) {
        midi.addEvents(midiIn(in), 0, numSamples, 0);
        fractions.addFrom(fractionsIn(in));
    }
    handoffs_.setPanic(op, block, in.valid() && midiInPanic(in));
}

void PlanExecutor::trackCrossing(std::size_t op, const juce::MidiBuffer& midi, bool panic) {
    if (auto* crossed = crossedFor(op)) {
        // A panic comes before the block's own events, so what starts after it is still counted.
        if (panic)
            crossed->clear();
        crossed->track(midi);
    }
}

void PlanExecutor::deliverHandoffs(std::uint64_t sequence, int numSamples, bool ready) {
    for (std::size_t i = 0; i < plan_->ops.size(); ++i) {
        if (!handoffs_.holds(i))
            continue;

        const auto id = static_cast<OpId>(i);
        if (plan_->ops[i].outputs.front().kind == SignalKind::Audio) {
            auto out = audioOut(id, 0, numSamples);
            if (ready)
                out.copyFrom(handoffs_.audio(i, sequence, numSamples));
            else
                out.clear();
            continue;
        }

        auto& out = midiOut(id, 0);
        auto& fractions = fractionsOut(id, 0);
        out.clear();
        fractions.clear();
        if (ready) {
            out.addEvents(handoffs_.midi(i, sequence), 0, numSamples, 0);
            fractions.addFrom(handoffs_.fractions(i, sequence));
        }
        const bool panic = ready && handoffs_.panic(i, sequence);
        setMidiOutPanic(id, 0, panic);
        trackCrossing(i, out, panic);
    }
}

int PlanExecutor::noteDelaySamplesFor(std::size_t op, const OpValue& value,
                                      const BlockInfo& block) const {
    const auto& line = *noteDelayForOp_[op];
    if (value.noteDelay < 0.0f)
        return line.lastDelaySamples();

    // The delay renders ahead of this block's resolve when it is in the MIDI prefix, so it reads
    // where its parameter ended the last block, which is this block's start.
    double amount = value.noteDelay;
    if (const auto param = mixerParamForOp_[op].noteDelay;
        param != INVALID_PARAM_ID && tableFor(op) != nullptr) {
        const auto resolved = sideOfOp(op).values[param];
        if (!resolved.empty()) {
            const auto real =
                inMidiPrefix_[op] != 0 ? resolved.valueAt(resolved.numSamples()) : resolved.value();
            amount =
                value.noteDelaySynced
                    ? ChainNoteDelay::kNoteValues[static_cast<std::size_t>(
                                                      ChainNoteDelay::clampedNoteValue(
                                                          static_cast<int>(std::lround(real))))]
                          .beats
                    : ChainNoteDelay::clampMs(real);
        }
    }

    double seconds = amount / 1000.0;
    if (value.noteDelaySynced) {
        if (block.tempo != nullptr) {
            const auto start = block.seconds.start;
            seconds = block.timeForBeat(block.beatAtTime(start) + amount) - start;
        } else {
            seconds = amount * 60.0 / DEFAULT_BPM;
        }
    }
    if (!std::isfinite(seconds) || seconds <= 0.0)
        return 0;
    return static_cast<int>(std::lround(seconds * context_.sampleRate));
}

void PlanExecutor::renderHits(std::size_t i, const OpValue& value, const BlockInfo& block) {
    const auto id = static_cast<OpId>(i);
    const auto& op = plan_->ops[i];
    auto& router = *hitRouterForOp_[i];
    const auto outputs = static_cast<int>(op.outputs.size());
    const bool wasPassing =
        notePassing_[i]->exchange(value.silent ? 0 : 1, std::memory_order_relaxed) != 0;
    const bool panic = value.silent ? wasPassing : midiInPanic(op.inputs[0]);

    std::array<juce::MidiBuffer*, kMaxZoneRoutes> outs{};
    for (int port = 0; port < outputs; ++port) {
        midiOut(id, port).clear();
        fractionsOut(id, port).clear();
        setMidiOutPanic(id, port, panic);
        if (port > 0)
            outs[static_cast<std::size_t>(port - 1)] = &midiOut(id, port);
    }

    // The gates open on a jump of their own accord (ChokeGate::process), so the router does too.
    if (panic || value.silent || block.owesPanic())
        router.forgetNotes();
    if (block.started)
        router.restart();
    if (value.silent)
        return;

    HitRouter::Chains chains{.zones = op.zoneRoutes,
                             .routes = op.hitRoutes,
                             .rules = op.hitRules,
                             .rack = op.key.rackId,
                             .playable = value.playableChains,
                             .liveChannel = value.liveChannel};
    if (const auto selector = chainSelectorFor(i, value); selector >= 0.0f)
        for (std::size_t port = 0; port < op.zoneRoutes.size(); ++port)
            if (op.zoneRoutes[port].selectorGain(selector) <= 0.0f)
                chains.playable &= ~(std::uint64_t{1} << port);

    router.process(chains, midiIn(op.inputs[0]), midiOut(id, 0),
                   std::span(outs).first(op.zoneRoutes.size()), block.numSamples);
    if (auto* tap = midiTapForOp_[i]; tap != nullptr)
        tap->setVariation(router.pickedVariation());

    for (const auto& entry : fractionsIn(op.inputs[0]).entries()) {
        const auto routed = router.routed(entry.channel, entry.note);
        for (int port = 1; port < outputs; ++port)
            if ((routed & (std::uint64_t{1} << (port - 1))) != 0)
                fractionsOut(id, port).add(entry.sample, entry.channel, entry.note, entry.fraction);
    }
}

float PlanExecutor::chainSelectorFor(std::size_t op, const OpValue& value) const {
    if (const auto param = mixerParamForOp_[op].selector;
        param != INVALID_PARAM_ID && tableFor(op) != nullptr)
        if (const auto resolved = sideOfOp(op).values[param]; !resolved.empty())
            // In the MIDI prefix, ahead of this block's resolve, as a note delay is.
            return inMidiPrefix_[op] != 0 ? resolved.valueAt(resolved.numSamples())
                                          : resolved.value();
    return value.chainSelector;
}

OpValue PlanExecutor::mixerValueFor(std::size_t op, const OpValue& published) const {
    const auto params = mixerParamForOp_[op];
    if (tableFor(op) == nullptr)
        return published;

    const auto& values = sideOfOp(op).values;

    // Silence is the published table's to say: mute and solo are not
    // parameters, nothing plays a lane over them, and a fader that moved does
    // not make a muted track audible.
    OpValue value = published;

    if (params.selector != INVALID_PARAM_ID) {
        if (const auto selector = values[params.selector]; !selector.empty())
            value.zoneGain = plan_->ops[op].chainZones.selectorGain(selector.value());
    }

    if (params.gain == INVALID_PARAM_ID)
        return value;

    const auto level = values[params.gain];
    if (level.empty())
        return value;

    const auto gain = faderGainFromDecibels(level.value());

    // A fader carries both or neither (ParamTableCompiler::allocateMixer), so
    // a pan that is missing here is a send, which has none. A send's level is
    // one number and reaches both channels alike.
    const auto pan = params.pan == INVALID_PARAM_ID ? ParamValues{} : values[params.pan];

    if (pan.empty()) {
        value.gainLeft = gain;
        value.gainRight = gain;
    } else {
        applyLinearPanLaw(gain, faderPanPosition(pan.value()), value.gainLeft, value.gainRight);
    }

    return value;
}

void PlanExecutor::tapMaster(juce::dsp::AudioBlock<float> in, int numSamples) {
    if (masterTap_ == nullptr || in.getNumChannels() == 0)
        return;
    const auto last = in.getNumChannels() - 1;
    const auto samples = std::min(numSamples, masterTap_->getNumSamples());
    for (auto channel = 0; channel < masterTap_->getNumChannels(); ++channel)
        masterTap_->addFrom(
            channel, 0,
            in.getChannelPointer(std::min<std::size_t>(static_cast<std::size_t>(channel), last)),
            samples);
}

void PlanExecutor::renderOp(OpId id, const OpValue& published, const BlockInfo& block,
                            juce::AudioBuffer<float>& output) {
    if (load_ == nullptr) {
        renderOpUntimed(id, published, block, output);
        tapMidiOut(id, block);
        return;
    }
    const auto started = std::chrono::steady_clock::now();
    renderOpUntimed(id, published, block, output);
    load_->addOp(plan_->ops[static_cast<std::size_t>(id)],
                 std::chrono::steady_clock::now() - started);
    tapMidiOut(id, block);
}

void PlanExecutor::tapMidiOut(OpId id, const BlockInfo& block) {
    const auto* values = blockValues_[runSide_[static_cast<std::size_t>(id)]];
    for (const auto& out : midiOutTapsForOp_[static_cast<std::size_t>(id)]) {
        // What reaches a muted chain is made outside it, so its producer still runs.
        const bool muted = values != nullptr && out.chainFader != INVALID_OP_ID &&
                           values->ops[static_cast<std::size_t>(out.chainFader)].silent;
        if (!muted)
            out.tap->write(midiOut(id, out.port), block);
    }
}

void PlanExecutor::renderOpUntimed(OpId id, const OpValue& published, const BlockInfo& block,
                                   juce::AudioBuffer<float>& output) {
    const auto i = static_cast<std::size_t>(id);
    if (discontinuousAhead_ && block.continuous && runSide_[i] == 0) {
        auto jumped = block;
        jumped.continuous = false;
        renderOpUntimed(id, published, jumped, output);
        return;
    }
    const auto& op = plan_->ops[i];
    const auto numSamples = block.numSamples;

    const auto& inputTime = paramSides_[runSide_[i]].times[timeForOp_[i]].block;

    // Ahead, a handoff's output slot belongs to the callback; its signal goes to the ring.
    if (op.kind == OpKind::Handoff && aheadBlock_.has_value()) {
        writeHandoff(i, numSamples, published.required);
        return;
    }

    if (!published.required) {
        for (std::size_t port = 0; port < op.outputs.size(); ++port) {
            if (op.outputs[port].kind == SignalKind::Audio) {
                audioOut(id, static_cast<int>(port), numSamples).clear();
            } else {
                midiOut(id, static_cast<int>(port)).clear();
                fractionsOut(id, static_cast<int>(port)).clear();
                setMidiOutPanic(id, static_cast<int>(port), false);
            }
        }
        return;
    }

    const auto value = mixerValueFor(i, published);

    switch (op.kind) {
        case OpKind::ClipAudio:
        case OpKind::AudioInput: {
            auto out = audioOut(id, 0, numSamples);
            if (value.silent || audioSourceForOp_[i] == nullptr)
                out.clear();
            else
                audioSourceForOp_[i]->render(block, out);

            // Added after the arrangement, the order the track's mix summed the two in.
            if (auto* session = sessionSourceForOp_[i];
                session != nullptr && !value.silent && !session->silentFor(block)) {
                auto scratch = juce::dsp::AudioBlock<float>(sessionScratch_[i])
                                   .getSubBlock(0, static_cast<std::size_t>(numSamples));
                session->render(block, scratch);
                out.add(scratch);
            }
            break;
        }

        case OpKind::ClipMidi:
        case OpKind::MidiInput:
        case OpKind::SessionMidi: {
            auto& out = midiOut(id, 0);
            out.clear();
            auto& fractions = fractionsOut(id, 0);
            fractions.clear();
            bool panic = false;
            if (!value.silent && midiSourceForOp_[i] != nullptr) {
                midiSourceForOp_[i]->renderWithFractions(block, out, fractions);
                // Bytes, not events: one SysEx dump outweighs a thousand
                // notes, and an event count would wave it through.
                jassert(out.data.size() <= kMaxMidiBytesPerPort);
                panic = midiSourceForOp_[i]->raisedAllNotesOff();
            }
            setMidiOutPanic(id, 0, panic);
            break;
        }

        case OpKind::MixAudio: {
            auto out = audioOut(id, 0, numSamples);
            if (value.silent) {
                out.clear();
                break;
            }
            // Summed in compiled order, never in the order inputs finish:
            // float addition is not associative, so this is what makes the
            // parallel executor's output bit-identical to this one.
            //
            // The first input may already be here, in the buffer it was
            // written into; otherwise it is copied rather than added to
            // silence, so a mix written in place and one that is not round a
            // signed zero the same way.
            auto first = true;
            for (const auto& input : op.inputs) {
                if (!input.valid())
                    continue;
                if (first) {
                    first = false;
                    if (!writesInPlace(i))
                        out.copyFrom(audioIn(input, numSamples));
                    continue;
                }
                out.add(audioIn(input, numSamples));
            }
            if (first)
                out.clear();
            break;
        }

        case OpKind::Subtract: {
            // What the processing added: its output, minus the dry signal it
            // was handed, which the compiler has already aligned to it. Whether
            // anything is taken away is the value layer's to say, and while it
            // says no this is a passthrough, one the buffer assignment has
            // usually already let write in place. An unconnected dry side
            // leaves the output alone too, the way every other op here treats a
            // slot its arity declares and its plan did not fill.
            auto out = audioOut(id, 0, numSamples);
            if (value.silent || !op.inputs[0].valid()) {
                out.clear();
                break;
            }
            if (!writesInPlace(i))
                out.copyFrom(audioIn(op.inputs[0], numSamples));
            if (value.subtractsDry && op.inputs[1].valid())
                out.subtract(audioIn(op.inputs[1], numSamples));
            break;
        }

        case OpKind::Delay: {
            // A delay runs whatever the value layer says about the ops
            // around it. One that stopped writing while its chain was
            // silent would hand back audio from before the silence when
            // the chain returned, which is the one thing a delay line
            // cannot do.
            if (op.outputs.front().kind == SignalKind::Audio) {
                const auto line = audioDelayForOp_[i];
                if (line < 0)
                    break;  // no samples to hold: its port is its input's
                auto out = audioOut(id, 0, numSamples);
                if (!writesInPlace(i))
                    out.copyFrom(audioIn(op.inputs[0], numSamples));
                audioDelays_[static_cast<std::size_t>(line)]->process(out, numSamples);
                break;
            }

            const auto line = midiDelayForOp_[i];
            if (line < 0)
                break;
            auto& out = midiOut(id, 0);
            out.clear();
            auto& fractions = fractionsOut(id, 0);
            fractions.clear();
            midiDelays_[static_cast<std::size_t>(line)]->process(
                midiIn(op.inputs[0]), fractionsIn(op.inputs[0]), out, fractions, numSamples);
            // Undelayed. The line holds events, not the discontinuity that
            // produced them, and a device is owed its panic on the block that
            // caused it rather than a latency later (#2418).
            setMidiOutPanic(id, 0, midiInPanic(op.inputs[0]));
            jassert(out.data.size() <=
                    midiByteBounds_[static_cast<std::size_t>(slotFor(PortRef{id, 0}))]);
            break;
        }

        case OpKind::Crossfade: {
            auto out = audioOut(id, 0, numSamples);
            const auto newSide = audioIn(op.inputs[1], numSamples);
            const auto ramp = crossfadeForOp_[i];

            // Runs whatever the value layer says about the ops around it, for
            // the reason a delay does: a fade that stopped while its chain was
            // muted would come back mid-ramp when the chain did, minutes later,
            // fading between two signals nobody is still expecting to hear
            // change. A fade with no ramp is one the prepare refused, and a
            // spent one is an edge that has become what it was fading to.
            if (ramp < 0 || crossfades_[static_cast<std::size_t>(ramp)]->spent()) {
                if (!writesInPlace(i))
                    out.copyFrom(newSide);
                break;
            }

            crossfades_[static_cast<std::size_t>(ramp)]->process(
                out, audioIn(op.inputs[0], numSamples), newSide, numSamples);
            break;
        }

        case OpKind::MergeMidi: {
            auto& out = midiOut(id, 0);
            out.clear();
            auto& fractions = fractionsOut(id, 0);
            fractions.clear();
            bool panic = false;
            if (!value.silent)
                for (const auto& input : op.inputs)
                    if (input.valid()) {
                        out.addEvents(midiIn(input), 0, numSamples, 0);
                        fractions.addFrom(fractionsIn(input));
                        panic = panic || midiInPanic(input);
                    }
            setMidiOutPanic(id, 0, panic);

            // After the merge and on silent blocks too, so a tap reads what the
            // chain reads rather than what the executor felt like reporting: a
            // gated chain receives nothing, and that is a fact about the block
            // rather than an absence of one.
            if (auto* tap = midiTapForOp_[i]; tap != nullptr)
                tap->write(out, block);
            break;
        }

        case OpKind::MidiNoteGate: {
            // A pad answers to a contiguous range of notes and plays them from
            // its own root, so a sampler mapped at C0 sounds from whichever pad
            // triggered it. Both halves are here because they are one decision:
            // an event is either this pad's, in which case it arrives
            // transposed, or it is not and this pad never sees it.
            auto& out = midiOut(id, 0);
            out.clear();
            auto& fractions = fractionsOut(id, 0);
            fractions.clear();

            // A take reads the input whether or not the track monitors it, but a muted sender's
            // MIDI Out sends nothing to record (#3797).
            if (auto* tap = trackMidiForOp_[i]; tap != nullptr) {
                const bool sent = !value.silent || op.key.role == OpRole::InputRouteGate;
                tap->write(sent ? midiIn(op.inputs[0]) : noMidi_, op.noteGateChannel,
                           !sent || block.owesPanic() || midiInPanic(op.inputs[0]), block);
            }

            // Going silent is itself an all-notes-off. Nothing downstream will
            // ever see the note-offs for what already went through, and the
            // monitor switch over an input route no longer recompiles, so the
            // reroute machinery is not there to cover it either (#2612).
            auto& passing = *notePassing_[i];
            const bool wasPassing =
                passing.exchange(value.silent ? 0 : 1, std::memory_order_relaxed) != 0;

            if (value.silent) {
                setMidiOutPanic(id, 0, wasPassing);
                break;
            }

            setMidiOutPanic(id, 0, midiInPanic(op.inputs[0]));

            const int low = op.noteGateLow;
            const int high = op.noteGateHigh;
            const int transpose = op.noteGateTranspose;
            const int channel = op.noteGateChannel;

            // What a note names its channel in is the track's own rack (#3938): only the gate of
            // the switch keys, ahead of that rack, passes it on, with the notes it lets through.
            const auto passesTag = [&](const NoteTagMessage& tag) {
                return op.key.role == OpRole::SwitchKeyGate &&
                       !op.noteGateOut[static_cast<std::size_t>(tag.note)];
            };

            for (const auto metadata : midiIn(op.inputs[0])) {
                if (const auto tag = NoteTagMessage::parse(metadata.data, metadata.numBytes);
                    tag && !passesTag(*tag))
                    continue;
                auto message = metadata.getMessage();
                if (channel != 0)
                    message.setChannel(channel);

                // Everything that is not a note carries no pitch to gate on and
                // is the chain's business as much as any pad's: a sustain pedal
                // or a pitch bend reaches every pad, which is what the current
                // engine does with them too.
                if (!message.isNoteOnOrOff() && !message.isAftertouch()) {
                    out.addEvent(message, metadata.samplePosition);
                    continue;
                }

                const int note = message.getNoteNumber();
                if (note < low || note > high || op.noteGateOut[static_cast<std::size_t>(note)])
                    continue;

                // Clamped rather than dropped. A transposed note past the end of
                // the keyboard is a pad configured to play higher than MIDI
                // goes, and the note it asked for is the nearest one that
                // exists; dropping it would leave a pad that triggers nothing
                // and looks broken.
                message.setNoteNumber(std::clamp(note + transpose, 0, 127));
                out.addEvent(message, metadata.samplePosition);
            }

            for (const auto& entry : fractionsIn(op.inputs[0]).entries())
                if (entry.note >= low && entry.note <= high &&
                    !op.noteGateOut[static_cast<std::size_t>(entry.note)])
                    fractions.add(entry.sample, channel != 0 ? channel : entry.channel,
                                  std::clamp(entry.note + transpose, 0, 127), entry.fraction);

            if (auto* tap = midiTapForOp_[i]; tap != nullptr)
                tap->write(out, block);
            break;
        }

        case OpKind::BandSplit: {
            const auto bands = static_cast<int>(op.outputs.size());
            auto& splitter = *bandSplitForOp_[i];
            if (published.crossoverCount > 0) {
                std::array<Crossover, kMaxCrossovers> crossovers{};
                for (std::size_t c = 0; c < published.crossoverCount; ++c)
                    crossovers[c] = {published.crossoverHz[c], published.crossoverSlope[c]};
                splitter.setCrossovers(std::span(crossovers.data(), published.crossoverCount));
            }
            if (!op.inputs[0].valid()) {
                for (int band = 0; band < bands; ++band)
                    audioOut(id, band, numSamples).clear();
                break;
            }
            const auto in = audioIn(op.inputs[0], numSamples);
            const auto channels =
                std::min(static_cast<int>(in.getNumChannels()), BandSplitter::kMaxChannels);
            std::array<const float*, BandSplitter::kMaxChannels> inputs{};
            std::array<float*, BandSplitter::kMaxBands * BandSplitter::kMaxChannels> outputs{};
            for (int c = 0; c < channels; ++c)
                inputs[static_cast<std::size_t>(c)] =
                    in.getChannelPointer(static_cast<std::size_t>(c));
            for (int band = 0; band < bands; ++band) {
                auto out = audioOut(id, band, numSamples);
                for (int c = 0; c < channels; ++c)
                    outputs[static_cast<std::size_t>(band * channels + c)] =
                        out.getChannelPointer(static_cast<std::size_t>(c));
            }
            splitter.process(std::span(inputs.data(), static_cast<std::size_t>(channels)),
                             std::span(outputs.data(), static_cast<std::size_t>(bands * channels)),
                             numSamples);
            break;
        }

        case OpKind::KeyFilter: {
            auto out = audioOut(id, 0, numSamples);
            if (value.silent || !op.inputs[0].valid()) {
                out.clear();
                break;
            }
            if (!writesInPlace(i))
                copyWithGain(out, audioIn(op.inputs[0], numSamples), kUnityValue, numSamples);
            auto& filter = *keyFilterForOp_[i];
            filter.setCutoffs(value.keyHighPassHz, value.keyLowPassHz);
            for (std::size_t c = 0; c < out.getNumChannels(); ++c)
                filter.process(out.getChannelPointer(c), static_cast<int>(c), numSamples);
            break;
        }

        case OpKind::NoteDelay: {
            auto& out = midiOut(id, 0);
            auto& fractions = fractionsOut(id, 0);
            out.clear();
            fractions.clear();
            // A jump panics every device on its own; what was in flight belongs to where it left.
            const bool panic = midiInPanic(op.inputs[0]);
            setMidiOutPanic(id, 0, panic);
            noteDelayForOp_[i]->process(
                midiIn(op.inputs[0]), fractionsIn(op.inputs[0]), panic || block.owesPanic(),
                noteDelaySamplesFor(i, value, inputTime), out, fractions, numSamples);
            break;
        }

        case OpKind::MidiZoneSplit: {
            // One output per rack chain (#3007). A note-on reaches every chain
            // whose zones take it, at a velocity scaled by its fade; its
            // note-off follows it.
            if (hitRouterForOp_[i] != nullptr) {
                renderHits(i, value, block);
                break;
            }
            const auto outputs = static_cast<int>(op.outputs.size());
            for (int port = 0; port < outputs; ++port) {
                midiOut(id, port).clear();
                fractionsOut(id, port).clear();
            }

            auto& passing = *notePassing_[i];
            const bool wasPassing =
                passing.exchange(value.silent ? 0 : 1, std::memory_order_relaxed) != 0;
            auto& state = *zoneSplitForOp_[i];

            if (value.silent) {
                for (int port = 0; port < outputs; ++port)
                    setMidiOutPanic(id, port, wasPassing);
                state.routed.fill(0);
                break;
            }

            const bool panic = midiInPanic(op.inputs[0]);
            for (int port = 0; port < outputs; ++port)
                setMidiOutPanic(id, port, panic);
            if (panic)
                state.routed.fill(0);

            const auto everyOutput =
                outputs >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << outputs) - 1;
            const auto slotOf = [](const juce::MidiMessage& message) {
                return static_cast<std::size_t>(((message.getChannel() - 1) & 15) * 128 +
                                                message.getNoteNumber());
            };

            for (const auto metadata : midiIn(op.inputs[0])) {
                const auto message = metadata.getMessage();
                const auto at = metadata.samplePosition;

                if (!message.isNoteOnOrOff() && !message.isAftertouch()) {
                    for (int port = 0; port < outputs; ++port)
                        midiOut(id, port).addEvent(message, at);
                    continue;
                }

                auto& routed = state.routed[slotOf(message)];

                if (message.isNoteOn()) {
                    const int note = message.getNoteNumber();
                    const int velocity = message.getVelocity();
                    std::uint64_t mask = 0;
                    for (int port = 0; port < outputs; ++port)
                        if (op.zoneRoutes[static_cast<std::size_t>(port)].gainFor(note, velocity) >
                            0.0f)
                            mask |= std::uint64_t{1} << port;

                    routed |= mask;
                    for (int port = 0; port < outputs; ++port) {
                        if ((mask & (std::uint64_t{1} << port)) == 0)
                            continue;
                        const auto gain =
                            op.zoneRoutes[static_cast<std::size_t>(port)].gainFor(note, velocity);
                        const auto scaled = static_cast<juce::uint8>(
                            std::clamp(static_cast<int>(std::lround(velocity * gain)), 1, 127));
                        midiOut(id, port).addEvent(
                            juce::MidiMessage::noteOn(message.getChannel(), note, scaled), at);
                    }
                    continue;
                }

                // Unknown to this table (a swap happened since the note-on):
                // every output, since a stray note-off ends nothing.
                const auto mask = routed != 0 ? routed : everyOutput;
                for (int port = 0; port < outputs; ++port)
                    if ((mask & (std::uint64_t{1} << port)) != 0)
                        midiOut(id, port).addEvent(message, at);
                if (message.isNoteOff())
                    routed = 0;
            }

            for (const auto& entry : fractionsIn(op.inputs[0]).entries()) {
                const auto routed = state.routed[static_cast<std::size_t>(
                    ((entry.channel - 1) & 15) * 128 + (entry.note & 127))];
                for (int port = 0; port < outputs; ++port)
                    if ((routed & (std::uint64_t{1} << port)) != 0)
                        fractionsOut(id, port).add(entry.sample, entry.channel, entry.note,
                                                   entry.fraction);
            }
            break;
        }

        case OpKind::Device: {
            auto audio = audioOut(id, 0, numSamples);
            const auto producesMidi =
                op.outputs.size() > 1 && op.outputs[1].kind == SignalKind::Midi;
            juce::MidiBuffer* deviceMidiOut = nullptr;
            if (producesMidi) {
                deviceMidiOut = &midiOut(id, 1);
                deviceMidiOut->clear();
                fractionsOut(id, 1).clear();
                // Cleared with the buffer and beside it, so every early return
                // below leaves the port saying the same thing the buffer does.
                setMidiOutPanic(id, 1, false);
            }
            // A multi-out instrument's further pairs sit on the ports after
            // the main audio and any MIDI, so the count is what is left.
            //
            // Cleared here, ahead of everything that can leave this op early,
            // rather than beside the call that hands them over. A pair the
            // device does not write this block, because the track is silent or
            // because nothing is bound, would otherwise give the track reading
            // it the block before.
            const auto firstMultiOutPort = producesMidi ? 2 : 1;
            const auto multiOutPairs = std::min(
                static_cast<int>(op.outputs.size()) - firstMultiOutPort, kMaxMultiOutPairs);
            for (int pair = 0; pair < multiOutPairs; ++pair)
                audioOut(id, firstMultiOutPort + pair, numSamples).clear();

            if (value.silent) {
                audio.clear();
                break;
            }

            if (!op.inputs[0].valid())
                audio.clear();
            else if (!writesInPlace(i))
                audio.copyFrom(audioIn(op.inputs[0], numSamples));

            // No device bound means pass the audio through unchanged, at full
            // width. The widths below describe a plugin, and there is none
            // here: the current engine answers 2 and 2 for a chain node whose
            // plugin it cannot find.
            auto* device = deviceForOp_[i];
            if (device == nullptr)
                break;

            // The device gets exactly the channels it declared, sized to the
            // wider of what it reads and what it writes. So a mono device sees
            // one channel instead of being handed stereo and read back as if
            // it had written both sides.
            const auto inputWidth =
                static_cast<std::size_t>(op.inputs[0].valid() ? op.audioInputChannels : 0);
            const auto outputWidth = static_cast<std::size_t>(op.outputs.front().channels);
            const auto blockWidth = std::max(inputWidth, outputWidth);

            // A channel the device writes but does not read starts silent. The
            // current engine leaves that pin unconnected on the way in, so a
            // one-in two-out device must not find the bus on its second
            // channel.
            for (auto channel = inputWidth; channel < blockWidth; ++channel)
                audio.getSingleChannelBlock(channel).clear();

            // No parameters yet: the table a device reads is resolved against a
            // plan and published with it, which is #2117. Until then a device
            // is handed an empty window rather than a stale one.
            const auto window = paramWindowForOp_[static_cast<std::size_t>(i)];

            // Spent here rather than inside the block below: as the last
            // operand of an || it would be skipped on a block that already
            // carried a panic, and fire again on a later one (#2418).
            const auto rerouted = takeOwedPanic(midiPanicForOp_[static_cast<std::size_t>(i)]);

            // Ahead of the block's own events, so a clip note struck on sample 0 survives them.
            const juce::MidiBuffer* deviceMidi = &midiIn(op.inputs[1]);
            if (auto* release = heldReleaseForOp_[static_cast<std::size_t>(i)].get();
                release != nullptr && release->owed.exchange(false, std::memory_order_relaxed)) {
                release->midi.clear();
                release->source->releaseHeld(release->midi);
                if (!release->midi.isEmpty()) {
                    release->midi.addEvents(*deviceMidi, 0, -1, 0);
                    deviceMidi = &release->midi;
                }
            }
            const auto key =
                op.inputs[2].valid()
                    ? juce::dsp::AudioBlock<const float>{audioIn(op.inputs[2], numSamples)}
                    : juce::dsp::AudioBlock<const float>{};
            const auto curve = playLevelCurve(id, audio, key, inputTime, numSamples);

            DeviceBlock deviceBlock{
                .audio = audio.getSubsetChannelBlock(0, blockWidth),
                .midiIn = deviceMidi,
                .midiInFractions = &fractionsIn(op.inputs[1]),
                // What reached the port, plus the block's
                // own playhead jump, which both hosts raise
                // per device rather than passing it along a
                // chain.
                //
                // Deliberately not this track going quiet. A
                // panic says the host is about to re-assert
                // what should sound, and only a jump does
                // (playLane chases on !continuous); mute here
                // is a gain with the track still rendering, so
                // nothing is withheld and nothing would come
                // back (#2418).
                .midiInAllNotesOff = block.owesPanic() || midiInPanic(op.inputs[1]) || rerouted,
                .midiOut = deviceMidiOut,
                .midiOutFractions = producesMidi ? &fractionsOut(id, 1) : nullptr,
                .sidechain = key,
                .params = deviceParams(i, window),
                .block = inputTime,
                .bypassed = value.bypassed,
                .curve = curve};
            if (discontinuousAhead_ && runSide_[i] == 0)
                deviceBlock.block.continuous = false;

            // The pair blocks are gathered on the stack rather than on the
            // executor: the parallel executor runs Device ops on any thread it
            // likes, and anything shared here would be two devices writing one
            // array. Built only where there are pairs, so the devices that have
            // none, which is nearly all of them, pay nothing for it.
            const ProfileScope timed([device](auto elapsed) {
                BlockProfile::addDevice(device->profileName(), elapsed);
            });
            if (multiOutPairs <= 0) {
                device->process(deviceBlock);
            } else {
                std::array<juce::dsp::AudioBlock<float>, kMaxMultiOutPairs> pairs;
                for (int pair = 0; pair < multiOutPairs; ++pair) {
                    const auto& port =
                        op.outputs[static_cast<std::size_t>(firstMultiOutPort) + pair];
                    pairs[static_cast<std::size_t>(pair)] =
                        audioOut(id, firstMultiOutPort + pair, numSamples)
                            .getSubsetChannelBlock(0, static_cast<std::size_t>(port.channels));
                }
                deviceBlock.extraOutputs = {pairs.data(), static_cast<std::size_t>(multiOutPairs)};
                device->process(deviceBlock);
            }

            // Monitoring the key: the slot puts out what it was handed instead
            // of what the device made of it (#2329). After process(), so the
            // device's own smoothing and metering carry on and switching back
            // is not a click; an unconnected key monitors silence.
            if (value.listensToSidechain) {
                for (std::size_t channel = 0; channel < audio.getNumChannels(); ++channel) {
                    auto side = audio.getSingleChannelBlock(channel);
                    if (key.getNumChannels() == 0)
                        side.clear();
                    else
                        side.copyFrom(
                            key.getSingleChannelBlock(std::min(channel, key.getNumChannels() - 1)));
                }
            }

            // What the device left on its output, for whatever the port feeds.
            // A device that produces MIDI and says nothing drops the panic.
            if (producesMidi) {
                setMidiOutPanic(id, 1, deviceBlock.midiOutAllNotesOff);

                // A device that said nothing about fractions, a hosted plugin
                // among them, put every note on its sample (#2741).
                if (auto& fractions = fractionsOut(id, 1); fractions.empty())
                    fractions.addWhole(midiOut(id, 1));
            }

            // Everything downstream reads slots at full width, so each port
            // has to fill one. A mono port's channel is copied to both sides,
            // the way the current engine reads a one-pin source off pin 1
            // twice. A port carrying nothing is cleared, so it does not hand
            // on the input the buffer was filled with.
            for (std::size_t port = 0; port < op.outputs.size(); ++port) {
                const auto& output = op.outputs[port];
                if (output.kind != SignalKind::Audio || output.channels == 2)
                    continue;
                auto slot = audioOut(id, static_cast<int>(port), numSamples);
                if (output.channels == 1)
                    slot.getSingleChannelBlock(1).copyFrom(slot.getSingleChannelBlock(0));
                else
                    slot.clear();
            }
            // The port's reservation, not the flat constant: a device passing a
            // merged input through legally writes more than one producer's
            // worth, and that is what its port was sized for (#2341).
            jassert(deviceMidiOut == nullptr ||
                    deviceMidiOut->data.size() <=
                        midiByteBounds_[static_cast<std::size_t>(slotFor(PortRef{id, 1}))]);
            break;
        }

        case OpKind::Gain:
        case OpKind::SendTap: {
            auto out = audioOut(id, 0, numSamples);
            if (value.silent || !op.inputs[0].valid())
                out.clear();
            else if (writesInPlace(i))
                applyGain(out, value, numSamples);
            else
                copyWithGain(out, audioIn(op.inputs[0], numSamples), value, numSamples);
            break;
        }

        case OpKind::Fader: {
            auto out = audioOut(id, 0, numSamples);
            if (value.silent || !op.inputs[0].valid())
                out.clear();
            else if (writesInPlace(i))
                applyGain(out, value, numSamples);
            else
                copyWithGain(out, audioIn(op.inputs[0], numSamples), value, numSamples);

            if (auto* choke = chokeForOp_[i].get(); choke != nullptr && op.inputs[1].valid())
                choke->process(midiIn(op.inputs[1]), op.chokeOwn, op.chokedBy,
                               block.owesPanic() || midiInPanic(op.inputs[1]), out, numSamples);

            // A rack chain's MIDI leaves through its fader too, so that one
            // silent flag takes the whole chain out of the mix. Gain does
            // not apply to it: there is no such thing as MIDI at half
            // volume, only MIDI that is connected or is not.
            if (op.outputs.size() > 1 && op.outputs[1].kind == SignalKind::Midi) {
                auto& outMidiBuffer = midiOut(id, 1);
                outMidiBuffer.clear();
                auto& fractions = fractionsOut(id, 1);
                fractions.clear();
                const bool carries = !value.silent && op.inputs[1].valid();
                if (carries) {
                    outMidiBuffer.addEvents(midiIn(op.inputs[1]), 0, numSamples, 0);
                    fractions.addFrom(fractionsIn(op.inputs[1]));
                }
                setMidiOutPanic(id, 1, carries && midiInPanic(op.inputs[1]));
            }
            break;
        }

        case OpKind::Meter: {
            auto out = audioOut(id, 0, numSamples);
            if (value.silent || !op.inputs[0].valid())
                out.clear();
            else if (!writesInPlace(i))
                out.copyFrom(audioIn(op.inputs[0], numSamples));

            // Written on silent blocks too, though a maximum takes nothing
            // from them. What that buys is that the tap is only ever
            // cleared by being read, so how fast a meter falls is the
            // reader's cadence and not which blocks the executor bothered
            // to report.
            if (auto* tap = meterForOp_[i]; tap != nullptr)
                tap->write(audioOutView(id, 0, numSamples));
            if (auto* measure = measureForOp_[i]; measure != nullptr)
                measure->write(audioOutView(id, 0, numSamples), block);
            if (auto* input = trackInputForOp_[i]; input != nullptr)
                input->write(audioOutView(id, 0, numSamples), block);
            break;
        }

        case OpKind::ModSource:
            renderModSource(id, block);
            break;

        case OpKind::InsertSend: {
            // A sink, and the one place in the graph where the block leaves the
            // machine. Silent means the chain feeding it is muted, and a muted
            // track sends nothing: the hardware hears what the track is doing,
            // which for a muted track is nothing (#2245).
            auto* insert = insertForOp_[i];
            if (insert == nullptr)
                break;

            // Where a device would be handed an all-notes-off, and also when the
            // chain falls silent: a muted track sends nothing more, including the
            // note-offs for what it started.
            if (op.inputs[1].valid() &&
                (value.silent || block.owesPanic() || midiInPanic(op.inputs[1])))
                insert->releaseNotes(block);

            if (value.silent)
                break;

            if (const auto& window = paramWindowForOp_[i]; window.count > 0)
                insert->sendControls(inputTime, deviceParams(i, window));

            static const juce::MidiBuffer kNoMidi;

            // Either input may be unconnected: an external effect sends audio
            // and no MIDI, an external instrument the reverse. An empty block
            // and an empty buffer are what "this insert has no send of that
            // kind" looks like to whoever implements it.
            const auto audio =
                op.inputs[0].valid()
                    ? juce::dsp::AudioBlock<const float>(audioIn(op.inputs[0], numSamples))
                    : juce::dsp::AudioBlock<const float>();

            insert->send(block, audio, op.inputs[1].valid() ? midiIn(op.inputs[1]) : kNoMidi);
            break;
        }

        case OpKind::InsertReturn: {
            // A source, like a live input, and asked for exactly the one port
            // the plan declared: the compiler emits an audio port or a MIDI
            // port from what the insert says comes back, so which of the two is
            // wanted is already decided here.
            auto* insert = insertForOp_[i];
            const bool returnsAudio = op.outputs[0].kind == SignalKind::Audio;

            static thread_local juce::MidiBuffer discardedMidi;
            discardedMidi.clear();

            // Asked when silent too, so a capture of the return covers the whole pass
            // whatever is muted (#2279); a silent chain still passes on silence.
            if (returnsAudio) {
                auto out = audioOut(id, 0, numSamples);
                if (insert != nullptr)
                    insert->receive(block, out, discardedMidi);
                if (insert == nullptr || value.silent)
                    out.clear();
            } else {
                auto& out = midiOut(id, 0);
                out.clear();
                auto& fractions = fractionsOut(id, 0);
                fractions.clear();
                if (insert != nullptr)
                    insert->receive(block, {}, out);
                if (value.silent)
                    out.clear();
                fractions.addWhole(out);

                jassert(out.data.size() <= kMaxMidiBytesPerPort);
            }
            break;
        }

        case OpKind::FeedbackReturn: {
            // Read before this block's send fills it, which is the whole of the
            // one-block carry: a return has no dependencies and its send waits
            // on the source track, so the schedule cannot put them the other
            // way round (#2612).
            const auto carry = feedbackForOp_[i];
            auto out = audioOut(id, 0, numSamples);
            if (carry < 0)
                out.clear();
            else
                feedbackCarries_[static_cast<std::size_t>(carry)]->read(out, numSamples);
            break;
        }

        case OpKind::FeedbackSend: {
            const auto carry = feedbackForOp_[i];
            if (carry < 0)
                break;

            auto& storage = *feedbackCarries_[static_cast<std::size_t>(carry)];
            if (!op.inputs[0].valid()) {
                storage.clear();
                break;
            }

            storage.write(juce::dsp::AudioBlock<const float>(audioIn(op.inputs[0], numSamples)),
                          numSamples);
            break;
        }

        case OpKind::Handoff: {
            if (!op.inputs[0].valid())
                break;
            if (op.outputs.front().kind == SignalKind::Audio) {
                if (!writesInPlace(i))
                    audioOut(id, 0, numSamples).copyFrom(audioIn(op.inputs[0], numSamples));
                break;
            }
            auto& out = midiOut(id, 0);
            out.clear();
            const auto& in = midiIn(op.inputs[0]);
            bool panic = midiInPanic(op.inputs[0]);
            auto* crossed = crossedFor(i);
            if (discontinuousAhead_ && crossed != nullptr) {
                // The note-offs in what was discarded never came: end what crossed, or everything
                // when there is no room to say which. The source ends its own notes as it
                // chases, which the callback may never have had: only an open note is ended.
                const auto room =
                    midiByteBounds_[static_cast<std::size_t>(slotFor(PortRef{id, 0}))] -
                    static_cast<int>(in.data.size());
                if (!crossed->release(out, room)) {
                    panic = true;
                    crossed->clear();
                }
                for (const auto event : in) {
                    // A system exclusive passes as bytes: making a message of it allocates.
                    if (event.numBytes > 3) {
                        out.addEvent(event.data, event.numBytes, event.samplePosition);
                        continue;
                    }
                    const auto message = event.getMessage();
                    if (message.isNoteOff() && !crossed->open(message))
                        continue;
                    crossed->track(message);
                    out.addEvent(event.data, event.numBytes, event.samplePosition);
                }
            } else {
                out.addEvents(in, 0, numSamples, 0);
                trackCrossing(i, out, panic);
            }
            auto& fractions = fractionsOut(id, 0);
            fractions.clear();
            fractions.addFrom(fractionsIn(op.inputs[0]));
            setMidiOutPanic(id, 0, panic);
            break;
        }

        case OpKind::Output: {
            if (value.silent || !op.inputs[0].valid())
                break;
            auto in = audioIn(op.inputs[0], numSamples);
            if (op.hardwareOutput.leftChannel >= 0 &&
                op.hardwareOutput.leftChannel < output.getNumChannels() &&
                in.getNumChannels() > 0) {
                output.addFrom(op.hardwareOutput.leftChannel, 0, in.getChannelPointer(0),
                               numSamples);
            }
            if (op.hardwareOutput.rightChannel >= 0 &&
                op.hardwareOutput.rightChannel < output.getNumChannels() &&
                in.getNumChannels() > 1) {
                output.addFrom(op.hardwareOutput.rightChannel, 0, in.getChannelPointer(1),
                               numSamples);
            }
            if (isMasterOutput(op) && !tapsMasterAtSelect_)
                tapMaster(in, numSamples);
            break;
        }

        case OpKind::OutputSelect: {
            auto out = audioOut(id, 0, numSamples);
            const auto inputs = static_cast<int>(op.inputs.size());
            if (inputs == 0 || !op.inputs[0].valid()) {
                out.clear();
                break;
            }
            tapMaster(audioIn(op.inputs[0], numSamples), numSamples);

            auto& fade = *outputSelectForOp_[i];
            fade.retarget(value.heardInput, inputs);
            const auto heard =
                audioIn(op.inputs[static_cast<std::size_t>(fade.heard())], numSamples);
            if (fade.fading())
                fade.process(
                    out,
                    audioIn(op.inputs[static_cast<std::size_t>(fade.fadingFrom())], numSamples),
                    heard, numSamples);
            else
                out.copyFrom(heard);
            break;
        }
    }
}

}  // namespace magda::engine
