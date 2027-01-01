// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "param/ParamResolve.hpp"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <magda/sdk/curve/AutomationCurve.hpp>
#include <optional>

namespace magda::engine {

namespace {

/// Everything the links add, before the clamp. A parameter that does not take
/// modulation adds nothing rather than dropping the links: the links are the
/// model's, and a block is not where a model edit happens.
///
/// @p withoutShapes leaves out the links whose shape is added segment by segment.
float modulationSum(const ParamSpec& spec, std::span<const ModContribution> links,
                    bool withoutShapes) {
    if (!spec.modulatable)
        return 0.0f;

    float offset = 0.0f;
    for (const auto& link : links)
        if (!withoutShapes || link.shape.empty())
            offset +=
                magda::ParameterUtils::modulationOffset(link.value, link.amount, link.bipolar);

    return offset;
}

/// The value of the segment holding @p sample, where @p end is where that segment stops.
float along(const ParamSegment& segment, int end, int sample) {
    const auto span = end - segment.startSample;
    if (span <= 0)
        return segment.startValue;
    return segment.startValue +
           (segment.endValue - segment.startValue) *
               (static_cast<float>(sample - segment.startSample) / static_cast<float>(span));
}

/// The value @p segments takes at @p sample (@p arriving false), or arrives at by it (true).
float segmentsAt(std::span<const ParamSegment> segments, int numSamples, int sample,
                 bool arriving) {
    if (segments.empty())
        return 0.0f;

    std::size_t i = 0;
    while (i + 1 < segments.size() && (arriving ? segments[i + 1].startSample < sample
                                                : segments[i + 1].startSample <= sample))
        ++i;

    const auto end = i + 1 < segments.size() ? segments[i + 1].startSample : numSamples;
    return along(segments[i], end, sample);
}

/// Room for the knots of one merge: the lanes' segments and every shape's.
constexpr int kMaxMergeKnots = 128;
constexpr int kMaxMergeLanes = 64;

/**
 * @brief Add the links that have a shape to what the lanes wrote for @p param.
 *
 * The sum of two piecewise-linear runs is piecewise linear with a knot wherever either has
 * one. Past the slot's capacity the last segment coarsens, as the lanes do.
 */
void addShapes(ResolvedParams& out, int param, std::span<const ModContribution> links,
               bool stepped) {
    auto* slot = out.slotFor(param);
    const int numSamples = out.numSamples();
    const int capacity = out.segmentCapacity();

    std::array<ParamSegment, kMaxMergeLanes> lanes;
    const int laneCount = std::min(out.segmentCount(param), kMaxMergeLanes);
    std::copy_n(slot, laneCount, lanes.begin());
    const auto laneSpan =
        std::span<const ParamSegment>{lanes}.first(static_cast<std::size_t>(laneCount));

    std::array<int, kMaxMergeKnots> knots;
    int knotCount = 0;
    const auto addKnot = [&](int sample) {
        if (sample >= 0 && sample < numSamples && knotCount < kMaxMergeKnots)
            knots[static_cast<std::size_t>(knotCount++)] = sample;
    };

    addKnot(0);
    for (const auto& segment : laneSpan)
        addKnot(segment.startSample);
    for (const auto& link : links)
        for (const auto& segment : link.shape)
            addKnot(segment.startSample);

    std::sort(knots.begin(), knots.begin() + knotCount);
    knotCount =
        static_cast<int>(std::unique(knots.begin(), knots.begin() + knotCount) - knots.begin());

    const auto valueAt = [&](int sample, bool arriving) {
        float value = segmentsAt(laneSpan, numSamples, sample, arriving);
        for (const auto& link : links)
            if (!link.shape.empty())
                value += magda::ParameterUtils::modulationOffset(
                    segmentsAt(link.shape, numSamples, sample, arriving), link.amount,
                    link.bipolar);
        return value;
    };

    const auto write = [&](int index, int startSample, int endSample) {
        const float start = valueAt(startSample, false);
        slot[index] = ParamSegment{startSample, start, stepped ? start : valueAt(endSample, true)};
    };

    const auto knotAt = [&](int i) { return knots[static_cast<std::size_t>(i)]; };

    if (knotCount <= capacity) {
        for (int i = 0; i < knotCount; ++i)
            write(i, knotAt(i), i + 1 < knotCount ? knotAt(i + 1) : numSamples);
        out.setSegmentCount(param, knotCount);
        return;
    }

    for (int i = 0; i < capacity - 1; ++i)
        write(i, knotAt(i), knotAt(i + 1));

    // A stepped parameter spends its last slot on the step the block ends on; a continuous one
    // ramps from where it got to.
    if (stepped && capacity > 1)
        write(capacity - 1, knotAt(knotCount - 1), numSamples);
    else
        write(capacity - 1, knotAt(capacity - 1), numSamples);
    out.setSegmentCount(param, capacity);
}

/// The base and the automation, with the unshaped links added: everything but the shapes.
void resolveLanes(ResolvedParams& out, int param, const ParamSpec& spec,
                  const ParamSources& sources, float offset) {
    auto* slot = out.slotFor(param);
    const int numSamples = out.numSamples();
    const int capacity = out.segmentCapacity();
    const bool stepped = magda::ParameterUtils::isStepped(spec.domain);

    // Positions, with the links added and nothing else done to them. The clamp
    // and the scale are applied where the stream is read, at the position being
    // asked about rather than at the ends of a segment, which is the only place
    // either is correct (ParamBlock.hpp says why).
    //
    // A stepped parameter holds its value across a segment: there is nothing
    // between two of its values for a ramp to pass through.
    const auto write = [&](int index, int startSample, float startNormalised, float endNormalised) {
        const float start = startNormalised + offset;
        slot[index] = ParamSegment{startSample, start, stepped ? start : endNormalised + offset};
    };

    const auto& automation = sources.automation;

    const int coverStart =
        automation.empty() ? 0 : std::clamp(automation.front().startSample, 0, numSamples);
    // Zero is the common case spelled shortest: an absolute lane covers the
    // whole block, and only a lane that stops inside one says where.
    const int coverEnd = automation.empty()
                             ? 0
                             : (sources.automationEnd <= 0
                                    ? numSamples
                                    : std::clamp(sources.automationEnd, coverStart, numSamples));

    int covered = 0;
    for (const auto& segment : automation) {
        if (segment.startSample >= coverEnd)
            break;
        ++covered;
    }

    const bool coversFirstSample = covered > 0 && coverStart == 0;

    // The value the block opens with, which is all a device that reads once for
    // the block ever sees, and all there is to write when nothing moves.
    const float openingValue = coversFirstSample ? automation.front().startValue : sources.base;

    if (covered == 0 || !spec.segmentAccurate) {
        write(0, 0, openingValue, openingValue);
        out.setSegmentCount(param, 1);
        return;
    }

    // The virtual list: the base before the lane, the lane, the base after it.
    // Never built anywhere, because building it would allocate; walked instead,
    // which is what the index arithmetic below is for.
    const int leading = coverStart > 0 ? 1 : 0;
    const int trailing = coverEnd < numSamples ? 1 : 0;
    const int total = leading + covered + trailing;

    // The last thing in the list, which is where a list too long for its slot
    // has to arrive whatever it does on the way.
    const auto& lastCovered = automation[static_cast<std::size_t>(covered - 1)];
    const int finalStart = trailing > 0 ? coverEnd : std::max(lastCovered.startSample, 0);
    const float finalStartNormalised = trailing > 0 ? sources.base : lastCovered.startValue;
    const float finalEndNormalised = trailing > 0 ? sources.base : lastCovered.endValue;

    int written = 0;
    int index = 0;

    // False when the list has run out of slots. The segment being offered is
    // the last one that fits and more were coming, so what goes in that slot is
    // the rest of the list coarsened into one, and the two ways of doing that
    // are not interchangeable.
    //
    // A continuous parameter ramps from here to where the lane ends, which
    // passes through every value in between and arrives on time. A stepped one
    // cannot: it has no in-between, and a ramp written for it is flattened to
    // its own start, which would throw the destination away. It spends the slot
    // on the step the lane ends on instead, holding the value it already had
    // until that step arrives. Either way the block ends where the lane says.
    //
    // With a single slot there is nothing to spend: the step would land at its
    // own sample and leave the start of the block reading a value the parameter
    // does not have yet, so the opening value is kept and the destination is
    // what goes, which is the reading a device that asked for one value per
    // block gets anyway.
    const auto offer = [&](int startSample, float startNormalised, float endNormalised) {
        const bool more = index < total - 1;
        if (more && written == capacity - 1 && (!stepped || written > 0)) {
            if (stepped)
                write(written++, finalStart, finalStartNormalised, finalStartNormalised);
            else
                write(written++, startSample, startNormalised, finalEndNormalised);
            return false;
        }

        write(written++, startSample, startNormalised, endNormalised);
        ++index;
        return written < capacity;
    };

    bool room = true;

    if (leading > 0)
        room = offer(0, sources.base, sources.base);

    for (int i = 0; room && i < covered; ++i) {
        const auto& segment = automation[static_cast<std::size_t>(i)];
        room = offer(std::max(segment.startSample, 0), segment.startValue, segment.endValue);
    }

    if (room && trailing > 0)
        offer(coverEnd, sources.base, sources.base);

    out.setSegmentCount(param, written);
}

}  // namespace

void resolveParam(ResolvedParams& out, int param, const ParamSpec& spec,
                  const ParamSources& sources) {
    if (out.slotFor(param) == nullptr)
        return;

    // The scale travels with the values, because a position is only a value
    // once something says what it is a position in.
    out.setDomain(param, spec.domain);

    const bool shaped = spec.segmentAccurate && spec.modulatable &&
                        std::ranges::any_of(sources.modulation,
                                            [](const auto& link) { return !link.shape.empty(); });

    resolveLanes(out, param, spec, sources, modulationSum(spec, sources.modulation, shaped));

    if (shaped)
        addShapes(out, param, sources.modulation, magda::ParameterUtils::isStepped(spec.domain));
}

int bakeCurve(std::span<const magda::AutomationPoint> curve, const ParamSpec& spec,
              const BlockInfo& block, std::span<ParamSegment> out) {
    if (curve.empty() || out.empty())
        return 0;

    const auto valueAt = [&curve](double beat) {
        return static_cast<float>(magda::sdk::automation::valueAtBeat(curve, beat));
    };

    const float opening = valueAt(block.beats.start);

    // One value for the block, held, for a device that did not ask for more.
    // Also the whole answer for a block with no time in it, which is what a
    // stopped transport renders.
    if (!spec.segmentAccurate || block.numSamples <= 0 || block.beats.end <= block.beats.start) {
        out[0] = ParamSegment{0, opening, opening};
        return 1;
    }

    // Whether the run a beat falls in holds its value rather than travelling to
    // the next one. A step is not a bend that happens to be steep: a segment
    // written as a ramp would glide a device through values the drawn curve
    // never has.
    const auto holdsFrom = [&curve](double beat) {
        const auto* opener = magda::sdk::automation::segmentOpening(curve, beat);
        return opener != nullptr && opener->curveType == magda::AutomationCurveType::Step;
    };

    // Where the curve ends up over this block, and where it gets there. Both
    // are needed before the walk, because a walk that runs out of room has to
    // spend its last segment on arriving rather than on where it had got to.
    //
    // Two endings, and the difference is the block's far edge. A run that
    // travels arrives at the value the boundary has, which is the value the
    // next block opens on. A run that holds arrives at the last knot inside
    // this block: a step sitting exactly on the boundary belongs to the next
    // block, and writing its value here would pull it earlier by however long
    // the run before it lasts.
    const float ending = valueAt(block.beats.end);
    const auto boundary = std::lower_bound(
        curve.begin(), curve.end(), block.beats.end,
        [](const magda::AutomationPoint& point, double beat) { return point.beatPosition < beat; });
    const bool hasKnotInside = boundary != curve.begin();
    const int endingSample =
        hasKnotInside ? block.eventForBeat((boundary - 1)->beatPosition).value : 0;
    const float endingHeld = hasKnotInside ? valueAt((boundary - 1)->beatPosition) : opening;

    int written = 0;
    int startSample = 0;
    float startValue = opening;
    bool holds = holdsFrom(block.beats.start);
    bool overflowed = false;

    // Close the run in progress at @p beat and open the next one there. The
    // value at a knot is the curve's value after it, which for a step is the
    // jump and for everything else is where the previous run arrived.
    const auto closeAt = [&](double beat) {
        // A segment starts where a value takes effect, which is an event: one
        // sample of this block, never the boundary past its last (#2336).
        const auto sample = block.eventForBeat(beat).value;
        const auto value = valueAt(beat);

        if (sample > startSample) {
            out[static_cast<std::size_t>(written++)] =
                ParamSegment{startSample, startValue, holds ? startValue : value};
            startSample = sample;
        }

        startValue = value;
        holds = holdsFrom(beat);
    };

    const auto inside = [&block](double beat) {
        return beat > block.beats.start && beat < block.beats.end;
    };

    // The run the block opens inside, rather than the top of the lane: an
    // unrolled clip lane is as long as the arrangement, and every knot behind
    // the playhead is one this block was never going to emit.
    const auto opener = std::lower_bound(
        curve.begin(), curve.end(), block.beats.start,
        [](const magda::AutomationPoint& point, double beat) { return point.beatPosition < beat; });
    auto index = static_cast<std::size_t>(std::distance(curve.begin(), opener));
    if (index > 0)
        --index;

    // Every knot the block contains, in beat order: each breakpoint, and the
    // apex of a hard corner, which is where that curve changes direction
    // between two breakpoints rather than at one.
    for (std::size_t i = index; i < curve.size(); ++i) {
        if (curve[i].beatPosition >= block.beats.end)
            break;
        if (written + 1 >= static_cast<int>(out.size())) {
            overflowed = true;
            break;
        }

        if (inside(curve[i].beatPosition))
            closeAt(curve[i].beatPosition);

        if (i + 1 < curve.size())
            if (const auto corner = magda::sdk::automation::hardCornerOf(curve[i], curve[i + 1])) {
                if (written + 1 >= static_cast<int>(out.size())) {
                    overflowed = true;
                    break;
                }
                if (inside(corner->beat))
                    closeAt(corner->beat);
            }
    }

    // A bake that ran out of room spends its last segment on arriving, and the
    // shape of that arrival belongs to the run the block ends in rather than to
    // the run the walk gave up in. Curve type is a property of a point, so a
    // knot the walk never reached can open a run of the other kind: a step run
    // that overflowed can end in a ramp, and a ramp that overflowed can end in
    // a step.
    //
    // Either way the run before it holds a little longer, which is the same
    // coarsening ResolvedParams makes one level down when a curve outgrows its
    // slot: the steps in between are what is lost, never the arrival.
    if (overflowed && hasKnotInside) {
        const auto sample = std::max(endingSample, startSample);
        const bool finalHolds = holdsFrom((boundary - 1)->beatPosition);

        out[static_cast<std::size_t>(written++)] =
            finalHolds ? ParamSegment{sample, endingHeld, endingHeld}
                       : ParamSegment{sample, endingHeld, ending};
    } else {
        out[static_cast<std::size_t>(written++)] =
            ParamSegment{startSample, startValue, holds ? startValue : ending};
    }

    return written;
}

namespace {

/// What a link reading modifier @p index gets. The runtime's, where there is
/// one; otherwise the model's own reading, which is what every modifier
/// published before it had an engine.
float modifierValue(const ParamTable& table, const ModRuntime* mods, int index, int output,
                    std::span<const InputModulation> input) {
    if (index < 0 || index >= static_cast<int>(table.modifiers.size()))
        return 0.0f;

    if (!input.empty() && input[index].active)
        return input[index].value;

    return mods != nullptr ? mods->value(index, output)
                           : table.modifiers[static_cast<std::size_t>(index)].value;
}

/// The rate one modifier carries, and whether that rate is a musical division.
/// Two kinds have one; an envelope's stage lengths and a follower's time
/// constants are times rather than a frequency, and the lane that would drive
/// them does not exist.
struct ModRateLane {
    LfoRate rate;
    bool tempoSync = false;
    bool exists = false;
};

ModRateLane rateLaneOf(const ParamModifier& modifier) {
    switch (modifier.kind) {
        case ModKind::Lfo:
            return {modifier.lfo.rate, modifier.lfo.tempoSync, true};
        case ModKind::Random:
            return {modifier.random.rate, modifier.random.tempoSync, true};
        case ModKind::Adsr:
        case ModKind::Follower:
            return {};
    }
    return {};
}

/// The rate a modifier runs at this block: what its own settings say, unless
/// something reaches its Rate parameter, which resolved earlier in the order
/// precisely so this can read it.
LfoRate rateFor(const ResolvedParams& out, const ParamModifier& modifier) {
    auto lane = rateLaneOf(modifier);
    if (!lane.exists || modifier.rate == INVALID_PARAM_ID)
        return lane.rate;

    const auto resolved = out[modifier.rate];
    if (resolved.empty())
        return lane.rate;

    // One lane, two meanings, decided by the same flag that decides what the
    // period is: a frequency when the modifier is free, and a division when it
    // is synced.
    if (lane.tempoSync)
        lane.rate.rateType = rateTypeFromLaneValue(resolved.value());
    else
        lane.rate.hz = resolved.value();

    return lane.rate;
}

void resolveOneParam(const ParamTable& table, ResolvedParams& out, const ModRuntime* mods,
                     std::span<ModContribution> links, std::span<ParamSegment> segments,
                     const BlockInfo& block, ParamId param,
                     std::span<const InputModulation> input = {}) {
    const auto index = static_cast<std::size_t>(param);
    const auto reaching = table.linksFor(param);

    std::size_t used = 0;
    std::optional<float> held;
    for (const auto& link : reaching) {
        if (used >= links.size())
            break;

        // A held value stands in for the stored one (ModulatorOutput::Hold), and needs a
        // runtime to have been played at all.
        if (link.hold) {
            if (mods != nullptr && link.source.kind == ParamSourceRef::Kind::Modifier)
                held = modifierValue(table, mods, link.source.index, link.output, input);
            continue;
        }

        float value = 0.0f;
        std::span<const ParamSegment> shape;
        switch (link.source.kind) {
            case ParamSourceRef::Kind::Parameter:
                // Already resolved: that is what the order is for.
                value = out.sourceValue(link.source.index);
                break;

            case ParamSourceRef::Kind::Modifier:
                // Already advanced, for the same reason.
                value = modifierValue(table, mods, link.source.index, link.output, input);
                if (mods != nullptr)
                    shape = mods->shape(link.source.index);
                break;
        }

        links[used++] = ModContribution{value, link.amount, link.bipolar, shape};
    }

    const auto baked = bakeCurve(table.curveFor(param), table.specs[index], block, segments);

    ParamSources sources;
    sources.base = held.value_or(table.base[index]);
    sources.modulation = links.first(used);
    sources.automation =
        std::span<const ParamSegment>{segments}.first(static_cast<std::size_t>(std::max(baked, 0)));
    sources.automationEnd = block.numSamples;

    resolveParam(out, param, table.specs[index], sources);
}

}  // namespace

void resolveParams(const ParamTable& table, ResolvedParams& out, std::span<ModContribution> links,
                   std::span<ParamSegment> segments, const BlockInfo& block, ModRuntime* mods) {
    resolveParamSteps(table, out, links, segments, block, mods, table.order, table.movingOrder);
}

void resolveParamSteps(const ParamTable& table, ResolvedParams& out,
                       std::span<ModContribution> links, std::span<ParamSegment> segments,
                       const BlockInfo& block, ModRuntime* mods, std::span<const ParamStep> order,
                       std::span<const ParamStep> movingOrder) {
    // Emptied first, and then refused. A table that does not fit is not a
    // reason to keep rendering last block's values: those were resolved for a
    // parameter set this one no longer has, and a device reading them would be
    // holding a frozen project rather than an unresolved one.
    //
    // Kept instead for the table they were resolved from, whose undriven
    // parameters resolve to the same stored value every block.
    const bool kept =
        table.size() == out.size() && out.beginBlockKeeping(block.numSamples, table.serial);

    // Indexed by the same ParamId, so a size that disagrees is two things
    // prepared against different tables. Refused whole: half a table of
    // parameters is a project with some of its values from somewhere else.
    if (table.size() != out.size()) {
        out.beginBlock(block.numSamples);
        return;
    }

    // The modifier list is indexed the same way, and a runtime sized for a
    // different one holds another modifier's phase at every index. Rather than
    // refuse the whole block over it, the modifiers fall back to the values
    // the table carries, which is what they published before they could move.
    const bool runnable =
        mods != nullptr && mods->size() == static_cast<int>(table.modifiers.size());
    if (runnable)
        mods->beginBlock(block);

    // Nothing behind the modifiers, so what a link reads is the table's own
    // value rather than an index into a runtime sized for another list.
    const ModRuntime* reading = runnable ? mods : nullptr;

    for (const auto& step : kept ? movingOrder : order) {
        switch (step.kind) {
            case ParamStep::Kind::Parameter:
                if (step.index >= 0 && step.index < table.size())
                    resolveOneParam(table, out, reading, links, segments, block, step.index);
                break;

            case ParamStep::Kind::Modifier:
                if (runnable && step.index >= 0 &&
                    step.index < static_cast<int>(table.modifiers.size())) {
                    const auto& modifier = table.modifiers[static_cast<std::size_t>(step.index)];
                    mods->advance(step.index, table, rateFor(out, modifier));
                }
                break;
        }
    }

    out.markResolved(table.serial);
}

void resolveParamsDrivenBy(int modifier, const ParamTable& table, ResolvedParams& out,
                           const ModRuntime& mods, const BlockInfo& block, ParamId first,
                           int count) {
    std::array<ModContribution, 64> links;
    std::array<ParamSegment, ResolvedParams::kDefaultSegmentCapacity> segments;
    const int end = std::min(first + count, table.size());
    for (ParamId param = std::max(first, 0); param < end; ++param)
        if (std::ranges::any_of(table.linksFor(param), [modifier](const ParamLink& link) {
                return link.source.kind == ParamSourceRef::Kind::Modifier &&
                       link.source.index == modifier;
            }))
            resolveOneParam(table, out, &mods, links, segments, block, param);
}

void resolveInputParams(const ParamTable& table, ResolvedParams& out, ResolvedParams& scratch,
                        std::span<ModContribution> links, std::span<ParamSegment> segments,
                        const BlockInfo& block, const ModRuntime& mods,
                        std::span<const ParamStep> order, std::span<const ParamStep> moving,
                        std::span<InputModulation> modulation, std::span<const int> delays,
                        int delay, double sampleRate) {
    // Most latency groups have no moving controls. In particular a long
    // chain of static plugins should add no extra curve or generator work.
    if (std::none_of(moving.begin(), moving.end(), [&](const ParamStep& step) {
            return step.kind == ParamStep::Kind::Parameter && delays[step.index] == delay;
        }))
        return;
    const auto timing = modTimingFor(block, sampleRate);
    const auto clock = modBlockFor(block, timing);
    const bool kept = scratch.beginBlockKeeping(block.numSamples, table.serial);
    for (const auto& step : kept ? moving : order) {
        const auto i = step.index;
        if (step.kind == ParamStep::Kind::Modifier) {
            const auto& mod = table.modifiers[i];
            auto& local = modulation[i];
            local.active = false;
            if (!mod.enabled || mod.program != nullptr)
                continue;
            if (mod.kind == ModKind::Lfo && mod.lfo.sync == ModSync::Transport) {
                auto settings = mod.lfo;
                settings.rate = rateFor(scratch, mod);
                local.value = advanceLfo(local.lfo, settings, table.modCurveFor(i), clock, timing);
                local.active = true;
            } else if (mod.kind == ModKind::Random && mod.random.sync == ModSync::Transport) {
                // The executor sampled this walk's history before the resolve.
                local.active = true;
            }
            continue;
        }
        // Only macros and modifier rates can feed later steps. Other
        // destinations are independent and only need their own clock.
        const auto kind = table.keys[i].kind;
        if (delays[i] != delay && kind != ParamKey::Kind::Macro && kind != ParamKey::Kind::ModParam)
            continue;
        resolveOneParam(table, scratch, &mods, links, segments, block, i, modulation);
        if (delays[i] == delay) {
            const int count = scratch.segmentCount(i);
            std::copy_n(scratch.slotFor(i), count, out.slotFor(i));
            out.setSegmentCount(i, count);
        }
    }
    scratch.markResolved(table.serial);
}

}  // namespace magda::engine
