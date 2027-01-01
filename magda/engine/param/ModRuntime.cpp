// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "param/ModRuntime.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

#include "param/ParamTable.hpp"

namespace magda::engine {

namespace {

/// What the model said triggers this modifier. One field under four names,
/// because each kind's settings carry their own copy of it.
magda::LFOTriggerMode triggerOf(const ParamModifier& modifier) {
    switch (modifier.kind) {
        case ModKind::Lfo:
            return modifier.lfo.trigger;
        case ModKind::Adsr:
            return modifier.adsr.trigger;
        case ModKind::Random:
            return modifier.random.trigger;
        case ModKind::Follower:
            break;
    }
    return magda::LFOTriggerMode::Free;
}

/// Whether a trigger reaching this modifier owns a gate as well as a phase.
///
/// Three answers over four kinds. An LFO is gated only if the model asked for
/// it, because a free-running one that a note silenced between hits would be an
/// LFO nobody wrote. An envelope is always gated by its trigger while it is in
/// note mode: the gate is the whole of what an envelope is, and in the other
/// modes the gate comes from somewhere a trigger cannot reach. A random walk
/// and a follower have no gate at all.
bool gatedByTrigger(const ParamModifier& modifier) {
    switch (modifier.kind) {
        case ModKind::Lfo:
            return modifier.lfo.gateOnTrigger;
        case ModKind::Adsr:
            return modifier.adsr.sync == ModSync::Note;
        case ModKind::Random:
        case ModKind::Follower:
            return false;
    }
    return false;
}

/// Whether this modifier belongs to another track's detector, and therefore
/// hears nothing from where it lives. One flag under four names, because each
/// kind's settings carry their own copy of what the model said.
bool isDrivenFromElsewhere(const ParamModifier& modifier) {
    switch (modifier.kind) {
        case ModKind::Lfo:
            return modifier.lfo.skipNativeResync;
        case ModKind::Adsr:
            return modifier.adsr.skipNativeResync;
        case ModKind::Random:
            return modifier.random.skipNativeResync;
        case ModKind::Follower:
            // A follower is not triggered at all, so there is nothing for the
            // flag to suppress. Refusing here as well would be the same answer
            // by a longer route.
            return false;
    }
    return false;
}

/// Notes are counted on whichever state this kind keeps its gate in, so the
/// gate shuts when the last one lifts rather than on the first note off.
int* heldNotesOf(ModState& state, const ParamModifier& modifier) {
    switch (modifier.kind) {
        case ModKind::Lfo:
            return &state.lfo.heldNotes;
        case ModKind::Adsr:
            return &state.adsr.heldNotes;
        case ModKind::Random:
        case ModKind::Follower:
            return nullptr;
    }
    return nullptr;
}

/// Seeds an LFO that has not run yet, as its first advance would. Without it that advance shuts
/// the gate a trigger on the very first sample opened.
void startIfFresh(ModState& state, const ParamModifier& modifier) {
    auto& lfo = state.lfo;
    if (modifier.kind != ModKind::Lfo || (lfo.started && lfo.trigger == modifier.lfo.trigger))
        return;
    lfo.started = true;
    lfo.trigger = modifier.lfo.trigger;
    lfo.gated = modifier.lfo.startGated;
    lfo.heldNotes = 0;
}

/// Whether a one-shot has started and not reached its end.
bool isPlayingOnce(const ModState& state, const ParamModifier& modifier) {
    return modifier.kind == ModKind::Lfo && modifier.lfo.oneShot && state.lfo.started &&
           !state.lfo.gated && !state.lfo.completed && state.lfo.cycles < 1.0;
}

/// Shut or open whichever gate this kind has.
void applyGate(ModState& state, const ParamModifier& modifier, bool gated) {
    switch (modifier.kind) {
        case ModKind::Lfo:
            state.lfo.gated = gated;
            state.lfo.started = true;
            break;
        case ModKind::Adsr:
            state.adsr.gated = gated;
            state.adsr.started = true;
            break;
        case ModKind::Random:
        case ModKind::Follower:
            break;
    }
}

/// The stretch [@p from, @p to) of @p whole, with the bars shared out by length.
sdk::ModBlock subBlock(const sdk::ModBlock& whole, int from, int to, double sampleRate) {
    const double share = whole.numSamples > 0 ? 1.0 / whole.numSamples : 0.0;

    auto out = whole;
    out.numSamples = to - from;
    out.secondsStart = whole.secondsStart + from / sampleRate;
    out.barPosition = whole.barPosition + whole.barsElapsed * from * share;
    out.barsElapsed = whole.barsElapsed * (to - from) * share;
    return out;
}

void addNote(ModNoteEvent& event, ModNote note, float velocity) {
    constexpr auto most = std::numeric_limits<std::uint16_t>::max();
    if (note == ModNote::On || note == ModNote::Trigger)
        event.velocity = std::max(event.velocity, velocity);
    switch (note) {
        case ModNote::On:
            event.ons = static_cast<std::uint16_t>(std::min<int>(event.ons + 1, most));
            break;
        case ModNote::Off:
            event.offs = static_cast<std::uint16_t>(std::min<int>(event.offs + 1, most));
            break;
        case ModNote::AllOff:
            // Everything before it at this sample is ended by it.
            event.ons = 0;
            event.offs = 0;
            event.allOff = true;
            break;
        case ModNote::Trigger:
            event.trigger = true;
            break;
        case ModNote::State:
            break;
    }
}

}  // namespace

void ModRuntime::reset() {
    states_.clear();
    values_.clear();
    shapes_.clear();
    shapeCounts_.clear();
    keys_.clear();
    kinds_.clear();
    types_.clear();
    outputs_.clear();
    outputOffsets_.clear();
    listened_.clear();
    listeners_.clear();
    listenerOffsets_.clear();
    detectScratch_.clear();
    fingerprint_ = 0;
    sampleRate_ = 44100.0;
    timing_ = ModTiming{};
    modBlock_ = {};
    carried_ = 0;
}

void ModRuntime::prepare(const ParamTable& table, const RenderContext& context,
                         const ModRuntime* previous) {
    reset();

    sampleRate_ = context.sampleRate > 0.0 ? context.sampleRate : 44100.0;
    fingerprint_ = table.modifierFingerprint;
    timing_.sampleRate = sampleRate_;

    const auto count = table.modifiers.size();
    states_.reserve(count);
    values_.reserve(count);
    keys_.reserve(count);
    kinds_.reserve(count);

    // What the previous epoch holds, by address. Built rather than scanned
    // because a project with sixteen modifiers per scope has plenty of them,
    // and this runs once per prepare rather than once per block.
    std::unordered_map<ParamKey, std::size_t, ParamKeyHash> adoptable;
    if (previous != nullptr) {
        adoptable.reserve(previous->keys_.size());
        for (std::size_t i = 0; i < previous->keys_.size(); ++i)
            adoptable.emplace(previous->keys_[i], i);
    }

    for (const auto& modifier : table.modifiers) {
        std::shared_ptr<ModState> state;

        if (previous != nullptr) {
            const auto found = adoptable.find(modifier.key);

            // The same address and the same kind. A modifier the user has
            // switched from one type to another is a different engine at that
            // address, and the phase of the one it replaced means nothing to
            // it.
            if (found != adoptable.end() && previous->kinds_[found->second] == modifier.kind &&
                previous->types_[found->second] == modifier.extensionType) {
                state = previous->states_[found->second];
                ++carried_;
            }
        }

        if (state == nullptr) {
            state = std::make_shared<ModState>();

            // A walk's generator is seeded from the modifier's own address, so
            // the numbers a project draws are the same on every run of it and
            // two modifiers never draw the same sequence. Only on a fresh
            // state: a carried one is mid-walk and reseeding would restart it.
            seedRandom(state->random, ParamKeyHash{}(modifier.key));
        }

        // A voice is kept across tables so a state edit does not restart it; a new rate
        // needs a new one.
        if (modifier.program != nullptr &&
            (state->voice == nullptr || state->voiceRate != sampleRate_)) {
            state->voice = modifier.program->createVoice(sampleRate_);
            state->voiceRate = sampleRate_;
            state->heard = {};
        }

        outputOffsets_.push_back(static_cast<int>(outputs_.size()));
        if (modifier.program != nullptr)
            outputs_.resize(
                outputs_.size() + static_cast<std::size_t>(std::max(modifier.outputs, 0)), 0.0f);

        states_.push_back(std::move(state));
        values_.push_back(modifier.value);
        keys_.push_back(modifier.key);
        kinds_.push_back(modifier.kind);
        types_.push_back(modifier.extensionType);
    }
    outputOffsets_.push_back(static_cast<int>(outputs_.size()));

    shapes_.assign(count * static_cast<std::size_t>(kMaxShapeSegments), ParamSegment{});
    shapeCounts_.assign(count, 0);

    buildListenerRouting(table);

    // One block of room for band-limited detection, which is the only place a
    // modifier touches a buffer at all.
    detectScratch_.assign(static_cast<std::size_t>(std::max(context.maxBlockSize, 0)), 0.0f);
}

void ModRuntime::buildListenerRouting(const ParamTable& table) {
    // The tracks, deduplicated and in order, then the modifiers listening to
    // each. Two passes over a list that is almost always empty, off the audio
    // thread, so the block path is an index into a flat arena.
    for (const auto& modifier : table.modifiers) {
        if (modifier.source == magda::INVALID_TRACK_ID)
            continue;

        if (!std::ranges::contains(listened_, modifier.source))
            listened_.push_back(modifier.source);
    }

    if (listened_.empty())
        return;

    listenerOffsets_.assign(listened_.size() + 1, 0);

    for (std::size_t t = 0; t < listened_.size(); ++t) {
        listenerOffsets_[t] = static_cast<int>(listeners_.size());

        for (std::size_t i = 0; i < table.modifiers.size(); ++i)
            if (table.modifiers[i].source == listened_[t])
                listeners_.push_back(static_cast<int>(i));
    }

    listenerOffsets_.back() = static_cast<int>(listeners_.size());
}

std::span<const int> ModRuntime::listenersOf(magda::TrackId track) const {
    const auto found = std::ranges::find(listened_, track);
    if (found == listened_.end())
        return {};

    const auto t = static_cast<std::size_t>(std::distance(listened_.begin(), found));
    const auto first = static_cast<std::size_t>(listenerOffsets_[t]);
    const auto last = static_cast<std::size_t>(listenerOffsets_[t + 1]);

    return std::span<const int>{listeners_}.subspan(first, last - first);
}

bool ModRuntime::drivenFromElsewhere(int index, const ParamTable& table) {
    if (index < 0 || index >= static_cast<int>(table.modifiers.size()))
        return false;

    return isDrivenFromElsewhere(table.modifiers[static_cast<std::size_t>(index)]);
}

ModListen ModRuntime::listensFor(int index, const ParamTable& table) {
    if (index < 0 || index >= static_cast<int>(table.modifiers.size()))
        return ModListen::Nothing;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];
    if (!modifier.enabled || modifier.source == magda::INVALID_TRACK_ID)
        return ModListen::Nothing;

    if (modifier.program != nullptr)
        return ModListen::Midi;

    // A follower is its source and nothing else, whatever its trigger mode
    // says: the trigger fields belong to the kinds that have a phase.
    if (modifier.kind == ModKind::Follower)
        return ModListen::Audio;

    switch (triggerOf(modifier)) {
        case magda::LFOTriggerMode::MIDI:
            return ModListen::Midi;
        case magda::LFOTriggerMode::Audio:
            return ModListen::Audio;
        case magda::LFOTriggerMode::Free:
        case magda::LFOTriggerMode::Transport:
            break;
    }

    return ModListen::Nothing;
}

void ModRuntime::beginBlock(const BlockInfo& block) {
    timing_ = modTimingFor(block, sampleRate_);
    modBlock_ = modBlockFor(block, timing_);
}

void ModRuntime::advance(int index, const ParamTable& table, const LfoRate& rate) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];
    shapeCounts_[static_cast<std::size_t>(index)] = 0;
    state->blockStart = state->lfo;
    state->blockRate = rate;
    state->restarts = {};

    // A modifier the model has switched off is not a modifier that outputs
    // nothing: it is a modifier that is not there. Its links are not carried
    // (ParamTableCompiler), so what this publishes is only ever read by the
    // taps, and zero is what an absent modifier reads as.
    // Every held-back start is taken now, so the note-offs still to come find their notes held.
    if (!modifier.enabled) {
        drainNotes(index, table, std::numeric_limits<int>::max());
        state->heard.count = 0;
        values_[static_cast<std::size_t>(index)] = 0.0f;
        return;
    }

    if (modifier.program != nullptr) {
        advanceExtension(index, *state, modifier);
        return;
    }

    auto& out = values_[static_cast<std::size_t>(index)];

    if (listensFor(index, table) == ModListen::Midi && modBlock_.numSamples > 0) {
        out = advanceShaped(index, table, modifier, rate);
        return;
    }

    drainNotes(index, table, modBlock_.numSamples);
    out = advanceOver(*state, index, table, modifier, rate, modBlock_) *
          velocityScaleFor(modifier, state->velocity);
}

float ModRuntime::advanceOver(ModState& state, int index, const ParamTable& table,
                              const ParamModifier& modifier, const LfoRate& rate,
                              const sdk::ModBlock& block) {
    switch (modifier.kind) {
        case ModKind::Lfo: {
            auto settings = modifier.lfo;
            settings.rate = rate;
            return advanceLfo(state.lfo, settings, table.modCurveFor(index), block, timing_);
        }

        case ModKind::Adsr:
            // No rate. An envelope's stage lengths are times rather than a
            // frequency, and the one lane a modifier exposes describes a
            // frequency, so there is nothing here for it to mean.
            return advanceAdsr(state.adsr, modifier.adsr, block, timing_);

        case ModKind::Random: {
            auto settings = modifier.random;
            settings.rate = rate;
            return advanceRandom(state.random, settings, block, timing_);
        }

        case ModKind::Follower:
            // The peak its detector left on the last block. No rate either:
            // what a follower runs at is whatever its source is doing.
            return advanceFollower(state.follower, modifier.follower, block, timing_);
    }
    return 0.0f;
}

float ModRuntime::advanceShaped(int index, const ParamTable& table, const ParamModifier& modifier,
                                const LfoRate& rate) {
    auto& state = *mutableState(index);
    const int numSamples = modBlock_.numSamples;
    float published = 0.0f;

    // An envelope is split where a stage ends as well, so its corners are knots rather than
    // cut across. An LFO or a walk holds the value its stretch opens on, as it does per block.
    const auto run = [&](int from, int to) {
        while (from < to) {
            int cut = to;
            if (modifier.kind == ModKind::Adsr) {
                const auto left = adsrSamplesLeftInStage(
                    state.adsr, modifier.adsr, subBlock(modBlock_, from, to, sampleRate_), timing_);
                if (left >= 0.0)
                    cut =
                        std::min(to, from + std::max(1, static_cast<int>(std::ceil(left - 1e-6))));
            }

            const float scale = velocityScaleFor(modifier, state.velocity);
            const float start = modifier.kind == ModKind::Adsr && !state.adsr.forceZero
                                    ? std::clamp(state.adsr.value, 0.0f, 1.0f) * scale
                                    : 0.0f;
            published = advanceOver(state, index, table, modifier, rate,
                                    subBlock(modBlock_, from, cut, sampleRate_)) *
                        scale;
            pushShape(index, from, modifier.kind == ModKind::Adsr ? start : published, published);
            from = cut;
        }
    };

    releaseDelayed(state, numSamples);

    int from = 0;
    auto& notes = state.notes;
    for (int i = 0; i < notes.count; ++i) {
        const auto& event = notes.events[static_cast<std::size_t>(i)];
        const int at = std::clamp(event.sample, 0, numSamples);
        run(from, at);
        from = std::max(from, at);
        const auto triggers = state.triggers;
        applyNote(index, table, event);
        if (state.triggers != triggers)
            state.restarts.add(from);
    }
    notes.count = 0;
    run(from, numSamples);

    // One stretch holding one value is a block with nothing in it to shape.
    const auto count = shapeCounts_[static_cast<std::size_t>(index)];
    const auto& first = shapes_[static_cast<std::size_t>(index) * kMaxShapeSegments];
    if (count == 1 && first.startValue == first.endValue)
        shapeCounts_[static_cast<std::size_t>(index)] = 0;

    return published;
}

namespace {
void insertNote(ModNoteQueue& queue, int sample, ModNote note, float velocity);
}

bool ModRuntime::playWithKey(int index, const ParamTable& table,
                             const juce::dsp::AudioBlock<const float>& key, int numSamples) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()) ||
        numSamples != modBlock_.numSamples)
        return false;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];
    if (!modifier.sampleAccurate || listensFor(index, table) != ModListen::Audio)
        return false;

    // At least one quiet sample, so a sound that stays over the threshold triggers once.
    const auto hold = std::max<std::int64_t>(
        1, static_cast<std::int64_t>(modifier.triggerHoldSeconds * sampleRate_));
    const int channels = static_cast<int>(key.getNumChannels());
    const int keySamples = std::min(numSamples, static_cast<int>(key.getNumSamples()));

    bool triggered = false;
    for (int i = 0; i < keySamples; ++i) {
        float level = 0.0f;
        for (int channel = 0; channel < channels; ++channel)
            level = std::max(level, std::abs(key.getSample(channel, i)));

        if (level >= modifier.triggerThreshold) {
            if (state->quietSamples >= hold) {
                insertNote(state->notes, i, ModNote::Trigger, 1.0f);
                triggered = true;
            }
            state->quietSamples = 0;
        } else if (state->quietSamples < std::numeric_limits<std::int64_t>::max()) {
            ++state->quietSamples;
        }
    }

    if (triggered) {
        state->lfo = state->blockStart;
        state->restarts = {};
        shapeCounts_[static_cast<std::size_t>(index)] = 0;
        values_[static_cast<std::size_t>(index)] =
            advanceShaped(index, table, modifier, state->blockRate);
    }

    // A looping curve plays for as long as its key does.
    if (!modifier.lfo.oneShot && !state->lfo.gated && state->quietSamples >= hold)
        applyGate(*state, modifier, true);
    return triggered;
}

magda::CurveClock ModRuntime::curveClock(int index, const ParamTable& table) const {
    const auto* at = state(index);
    if (at == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return {};

    const auto& settings = table.modifiers[static_cast<std::size_t>(index)].lfo;
    const auto& start = at->blockStart;

    magda::CurveClock clock;
    clock.oneShot = settings.oneShot;
    clock.restarts = at->restarts;
    clock.sampleAccurate = table.modifiers[static_cast<std::size_t>(index)].sampleAccurate;
    if (settings.tempoSync) {
        if (modBlock_.numSamples > 0)
            clock.phasePerSample = modBlock_.barsElapsed /
                                   std::max(barFractionOf(at->blockRate.rateType), 1.0e-6) /
                                   modBlock_.numSamples;
    } else {
        clock.phasePerSample = at->blockRate.hz / sampleRate_;
    }

    const bool ended = settings.oneShot && (start.completed || start.cycles >= 1.0);
    if (start.started && !start.gated && !ended)
        clock.phaseAtStart = settings.sync == ModSync::Transport ? at->lfo.phase : start.cycles;
    return clock;
}

void ModRuntime::pushShape(int index, int startSample, float startValue, float endValue) {
    auto& count = shapeCounts_[static_cast<std::size_t>(index)];
    auto* shape = shapes_.data() + static_cast<std::size_t>(index) * kMaxShapeSegments;

    if (count == kMaxShapeSegments) {
        shape[count - 1].endValue = endValue;
        return;
    }
    shape[count++] = ParamSegment{startSample, startValue, endValue};
}

std::span<const ParamSegment> ModRuntime::shape(int index) const {
    if (index < 0 || index >= static_cast<int>(shapeCounts_.size()))
        return {};

    const auto at = static_cast<std::size_t>(index);
    return std::span<const ParamSegment>{shapes_}.subspan(
        at * kMaxShapeSegments, static_cast<std::size_t>(shapeCounts_[at]));
}

namespace {

/// Put @p note into @p queue at @p sample, in order, one entry per sample.
void insertNote(ModNoteQueue& queue, int sample, ModNote note, float velocity) {
    auto& events = queue.events;

    int at = queue.count;
    while (at > 0 && events[static_cast<std::size_t>(at - 1)].sample > sample)
        --at;

    if (at > 0 && events[static_cast<std::size_t>(at - 1)].sample == sample) {
        addNote(events[static_cast<std::size_t>(at - 1)], note, velocity);
        return;
    }

    if (queue.count == ModNoteQueue::kCapacity) {
        addNote(events[static_cast<std::size_t>(std::max(at - 1, 0))], note, velocity);
        return;
    }

    std::move_backward(events.begin() + at, events.begin() + queue.count,
                       events.begin() + queue.count + 1);
    events[static_cast<std::size_t>(at)] = ModNoteEvent{.sample = sample};
    addNote(events[static_cast<std::size_t>(at)], note, velocity);
    ++queue.count;
}

void removeStart(ModStartQueue& queue, int at) {
    auto& starts = queue.starts;
    std::move(starts.begin() + at + 1, starts.begin() + queue.count, starts.begin() + at);
    --queue.count;
}

}  // namespace

double ModRuntime::startDelaySamples(const ParamModifier& modifier, const BlockInfo& block,
                                     int sample) const {
    const auto& delay = modifier.startDelay;
    if (!delay.isActive())
        return 0.0;

    double seconds = magda::ChainNoteDelay::clampMs(delay.ms) / 1000.0;
    if (delay.mode == magda::ChainNoteDelay::Mode::Synced) {
        if (block.tempo != nullptr) {
            const auto from = block.seconds.start + sample / sampleRate_;
            seconds = block.timeForBeat(block.beatAtTime(from) + delay.beats()) - from;
        } else {
            seconds = delay.beats() * 60.0 / magda::DEFAULT_BPM;
        }
    }
    return std::isfinite(seconds) && seconds > 0.0 ? seconds * sampleRate_ : 0.0;
}

void ModRuntime::queueNote(int index, const ParamTable& table, const BlockInfo& block, int sample,
                           ModNote note, int key, float velocity) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];

    // An extension hears each note by number, in sample order. The queue's last slot is kept
    // for an all-notes-off, so a burst past its size ends in one instead of losing releases.
    if (modifier.program != nullptr) {
        auto& heard = state->heard;
        constexpr int kLast = ModulatorNoteQueue::kCapacity - 1;
        if (heard.count > kLast || (key < 0 && note != ModNote::AllOff))
            return;

        using Kind = magda::ModulatorNote::Kind;
        magda::ModulatorNote event;
        event.sample = std::clamp(sample, 0, std::max(block.numSamples - 1, 0));
        event.kind = note == ModNote::AllOff  ? Kind::AllOff
                     : note == ModNote::Off   ? Kind::Off
                     : note == ModNote::State ? Kind::State
                                              : Kind::On;
        if (event.kind != Kind::AllOff) {
            event.channel = key / 128 + 1;
            event.note = key % 128;
        }
        event.velocity = event.kind == Kind::On ? velocity : 0.0f;
        if (heard.count == kLast) {
            event.kind = Kind::AllOff;
            event.sample = std::max(event.sample, heard.notes[kLast - 1].sample);
        }

        // A note fed late can land before one already queued; equal samples keep arrival order.
        int at = heard.count;
        while (at > 0 && heard.notes[static_cast<std::size_t>(at - 1)].sample > event.sample) {
            heard.notes[static_cast<std::size_t>(at)] =
                heard.notes[static_cast<std::size_t>(at - 1)];
            --at;
        }
        heard.notes[static_cast<std::size_t>(at)] = event;
        ++heard.count;
        return;
    }

    auto& delayed = state->delayed;

    switch (note) {
        case ModNote::On:
        case ModNote::Trigger: {
            const auto delay = startDelaySamples(modifier, block, sample);
            // A full queue starts the note now: early, but its note-off still finds it held.
            if (delay > 0.0 && delayed.count < ModStartQueue::kCapacity) {
                delayed.starts[static_cast<std::size_t>(delayed.count++)] =
                    ModPendingStart{sample + delay, key, note == ModNote::Trigger, velocity};
                return;
            }
            break;
        }

        case ModNote::Off:
            // The latest start of this note not yet due by the note-off is cancelled with it.
            for (int i = delayed.count - 1; i >= 0; --i) {
                const auto& start = delayed.starts[static_cast<std::size_t>(i)];
                if (key >= 0 && start.key == key && start.samplesLeft > sample) {
                    removeStart(delayed, i);
                    return;
                }
            }
            break;

        case ModNote::AllOff:
            delayed.count = 0;
            break;

        case ModNote::State:
            return;
    }

    insertNote(state->notes, sample, note, velocity);
}

float ModRuntime::velocityScaleFor(const ParamModifier& modifier, float velocity) {
    const float depth = std::clamp(modifier.velocityDepth, 0.0f, 1.0f);
    if (depth == 0.0f)
        return 1.0f;
    const float curved = adsrSegmentAt(std::clamp(velocity, 0.0f, 1.0f), 0.0f, 1.0f,
                                       std::clamp(modifier.velocityCurve, -0.5f, 0.5f));
    return 1.0f + (curved - 1.0f) * depth;
}

void ModRuntime::releaseDelayed(ModState& state, int numSamples) {
    auto& delayed = state.delayed;
    for (int i = 0; i < delayed.count;) {
        auto& start = delayed.starts[static_cast<std::size_t>(i)];
        if (start.samplesLeft < numSamples) {
            insertNote(state.notes, static_cast<int>(start.samplesLeft),
                       start.trigger ? ModNote::Trigger : ModNote::On, start.velocity);
            removeStart(delayed, i);
            continue;
        }
        start.samplesLeft -= numSamples;
        ++i;
    }
}

void ModRuntime::applyNote(int index, const ParamTable& table, const ModNoteEvent& event) {
    if (event.ons > 0 || event.trigger)
        mutableState(index)->velocity = event.velocity;
    if (event.allOff)
        allNotesOff(index, table);
    for (int i = 0; i < event.ons; ++i)
        noteOn(index, table);
    for (int i = 0; i < event.offs; ++i)
        noteOff(index, table);
    if (event.trigger)
        trigger(index, table);
}

void ModRuntime::drainNotes(int index, const ParamTable& table, int numSamples) {
    auto& state = *mutableState(index);
    releaseDelayed(state, numSamples);
    auto& notes = state.notes;
    for (int i = 0; i < notes.count; ++i)
        applyNote(index, table, notes.events[static_cast<std::size_t>(i)]);
    notes.count = 0;
}

void ModRuntime::detectSource(int index, const ParamTable& table, std::span<const float> mono) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];

    // Only a follower listens, and only one the model has switched on: a
    // disabled modifier is a modifier that is not there, and detecting for it
    // would leave an envelope primed for the block it is switched back on in.
    if (modifier.kind != ModKind::Follower || !modifier.enabled)
        return;

    detectFollowerSource(state->follower, modifier.follower, mono, sampleRate_, detectScratch_);
}

float ModRuntime::value(int index) const {
    if (index < 0 || index >= static_cast<int>(values_.size()))
        return 0.0f;

    return values_[static_cast<std::size_t>(index)];
}

float ModRuntime::value(int index, int output) const {
    if (output < 0 || index < 0 || index + 1 >= static_cast<int>(outputOffsets_.size()))
        return value(index);

    const auto first = outputOffsets_[static_cast<std::size_t>(index)];
    const auto last = outputOffsets_[static_cast<std::size_t>(index) + 1];
    if (first + output >= last)
        return value(index);

    return outputs_[static_cast<std::size_t>(first + output)];
}

void ModRuntime::advanceExtension(int index, ModState& state, const ParamModifier& modifier) {
    const auto first = outputOffsets_[static_cast<std::size_t>(index)];
    const auto last = outputOffsets_[static_cast<std::size_t>(index) + 1];
    const auto outputs = std::span<float>{outputs_}.subspan(static_cast<std::size_t>(first),
                                                            static_cast<std::size_t>(last - first));

    magda::ModulatorBlock block;
    block.numSamples = modBlock_.numSamples;
    block.sampleRate = sampleRate_;
    block.notes = std::span<const magda::ModulatorNote>{state.heard.notes}.first(
        static_cast<std::size_t>(state.heard.count));

    if (state.voice != nullptr)
        state.voice->process(*modifier.program, block, outputs);

    state.heard.count = 0;

    for (auto& output : outputs)
        output = std::isfinite(output) ? std::clamp(output, 0.0f, 1.0f) : 0.0f;
    values_[static_cast<std::size_t>(index)] = outputs.empty() ? 0.0f : outputs.front();
}

const ModState* ModRuntime::state(int index) const {
    if (index < 0 || index >= static_cast<int>(states_.size()))
        return nullptr;

    return states_[static_cast<std::size_t>(index)].get();
}

bool ModRuntime::hasReading(const ParamModifier& modifier, int reading) {
    if (reading == kModifierOutput)
        return true;

    // An extension runs its own voice; its kind says nothing.
    const bool envelope = modifier.kind == ModKind::Adsr;
    const bool lfo = modifier.kind == ModKind::Lfo && modifier.program == nullptr;
    switch (reading) {
        case kModifierLevel:
            return envelope || lfo;
        case kEnvelopeStage:
            return envelope;
        case kLfoPhase:
        case kLfoTriggers:
            return lfo;
        case kModulatorReading:
            return modifier.program != nullptr;
        default:
            return false;
    }
}

namespace {

/// Where @p state is in its cycle before the phase offset, which the display adds itself. A shut
/// gate parks it where the next trigger, or a one-shot's hold, has it.
float cyclePhaseOf(const LfoState& state, const LfoSettings& settings) {
    if (state.completed || (state.gated && settings.oneShot))
        return 1.0f;
    if (state.gated)
        return 0.0f;

    // advanceLfo reads a loop region without the offset.
    const bool loops = settings.wave == magda::LFOWaveform::Custom && settings.useLoopRegion;
    const float phase = state.phase - (loops ? 0.0f : settings.phaseOffset);
    return phase < 0.0f ? phase + 1.0f : phase;
}

}  // namespace

float ModRuntime::reading(int index, const ParamTable& table, int reading) const {
    if (reading == kModifierOutput)
        return value(index);

    // A switched-off modifier stops advancing, so its state holds where it was left.
    const auto* at = state(index);
    if (at == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return 0.0f;
    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];
    if (!modifier.enabled)
        return 0.0f;

    switch (reading) {
        case kModifierLevel:
            if (modifier.kind == ModKind::Adsr)
                return at->adsr.value;
            return modifier.lfo.invertOutput ? 1.0f - at->lfo.value : at->lfo.value;
        case kEnvelopeStage:
            return static_cast<float>(at->adsr.stage);
        case kLfoPhase:
            return cyclePhaseOf(at->lfo, modifier.lfo);
        case kLfoTriggers:
            // A float counts exactly to 2^24.
            return static_cast<float>(at->triggers & 0xFFFFFFU);
        case kModulatorReading:
            return at->voice != nullptr ? at->voice->reading() : 0.0f;
        default:
            return 0.0f;
    }
}

ModState* ModRuntime::mutableState(int index) {
    if (index < 0 || index >= static_cast<int>(states_.size()))
        return nullptr;

    return states_[static_cast<std::size_t>(index)].get();
}

int ModRuntime::indexOf(const ParamKey& key) const {
    const auto found = std::ranges::find(keys_, key);
    return found == keys_.end() ? -1 : static_cast<int>(std::distance(keys_.begin(), found));
}

void ModRuntime::restart(ModState& state, const ParamModifier& modifier, bool fromZero) {
    ++state.triggers;
    switch (modifier.kind) {
        case ModKind::Lfo:
            restartLfo(state.lfo, modifier.lfo);
            break;
        case ModKind::Adsr:
            restartAdsr(state.adsr, modifier.adsr, fromZero);
            break;
        case ModKind::Random:
            restartRandom(state.random, modifier.random);
            break;
        case ModKind::Follower:
            // Nothing to restart. A follower's output is a level, and a level
            // has no phase a trigger could move it to.
            break;
    }
}

void ModRuntime::noteOn(int index, const ParamTable& table) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];

    // A cross-track sidechain modifier follows its source track and nothing
    // else: not its phase, and not its gate either. Retriggering it from the
    // track it ducks is a bug, and so is gating it from there, which flaps on
    // every note the destination plays. A modifier driven from elsewhere does
    // not hear this at all.
    if (isDrivenFromElsewhere(modifier))
        return;

    startIfFresh(*state, modifier);

    if (!modifier.retrigger && isPlayingOnce(*state, modifier)) {
        if (auto* held = gatedByTrigger(modifier) ? heldNotesOf(*state, modifier) : nullptr)
            ++*held;
        return;
    }

    // From where it is rather than from zero. A gap is what a cross-track
    // trigger asks for and this is not one: a note arriving under a held note
    // should not silence the envelope for a block on the way up.
    restart(*state, modifier, false);

    if (gatedByTrigger(modifier)) {
        if (auto* held = heldNotesOf(*state, modifier))
            ++*held;

        applyGate(*state, modifier, false);
    } else if (modifier.playsThrough) {
        applyGate(*state, modifier, false);
    }
}

void ModRuntime::noteOff(int index, const ParamTable& table) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];
    if (isDrivenFromElsewhere(modifier) || !gatedByTrigger(modifier))
        return;

    auto* held = heldNotesOf(*state, modifier);
    if (held == nullptr)
        return;

    *held = std::max(0, *held - 1);
    if (*held == 0)
        applyGate(*state, modifier, true);
}

void ModRuntime::allNotesOff(int index, const ParamTable& table) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];
    if (isDrivenFromElsewhere(modifier) || !gatedByTrigger(modifier))
        return;

    if (auto* held = heldNotesOf(*state, modifier))
        *held = 0;

    applyGate(*state, modifier, true);
}

void ModRuntime::trigger(int index, const ParamTable& table, bool forceZero) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    const auto& modifier = table.modifiers[static_cast<std::size_t>(index)];

    startIfFresh(*state, modifier);

    if (!modifier.retrigger && isPlayingOnce(*state, modifier))
        return;

    // The forced zero stands in for the gap a gated retrigger leaves, so the
    // device sees a transition rather than a continuation. Never for a level
    // curve: there, zero output is full level, and forcing one in the middle
    // of a duck pops the gain up for a block, which is a click on every hit.
    const bool gap = forceZero && !(modifier.kind == ModKind::Lfo && modifier.lfo.invertOutput);

    applyGate(*state, modifier, false);
    restart(*state, modifier, gap);

    // Latched rather than published. A trigger arrives inside a block whose
    // parameters have already been resolved, so a value written here would be
    // overwritten by the next block's advance before any device read it; the
    // latch is what makes the gap reach one (LfoState::forceZero).
    if (!gap)
        return;

    switch (modifier.kind) {
        case ModKind::Lfo:
            state->lfo.forceZero = true;
            break;
        case ModKind::Adsr:
            state->adsr.forceZero = true;
            break;
        case ModKind::Random:
        case ModKind::Follower:
            // Neither has a gate, so neither has a gap to stand in for: a walk
            // that blanked for a block on every hit would be a hole.
            break;
    }
}

void ModRuntime::setGated(int index, const ParamTable& table, bool gated) {
    auto* state = mutableState(index);
    if (state == nullptr || index >= static_cast<int>(table.modifiers.size()))
        return;

    applyGate(*state, table.modifiers[static_cast<std::size_t>(index)], gated);
}

}  // namespace magda::engine
