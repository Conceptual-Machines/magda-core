// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <span>

#include "exec/RenderContext.hpp"
#include "param/ModRuntime.hpp"
#include "param/ParamBlock.hpp"
#include "param/ParamSpec.hpp"
#include "param/ParamTable.hpp"

/**
 * @file ParamResolve.hpp
 * @brief The lanes writing a parameter, and the one place they are resolved.
 *
 * Three things write a parameter and they do not write the same thing.
 *
 * The base is what the parameter is: the stored value, moved by a knob, a
 * control surface, a preset load or a host write. Automation is a curve playing
 * over it, which covers as much of a block as it covers and no more. Modulation
 * is what the modifiers linked to the parameter add to whatever the first two
 * settled on.
 *
 * They are separate lanes rather than one value written by turns, and that is
 * the whole point of the arrangement. A host write goes into a lane modulation
 * never touches, so nothing can overwrite it.
 *
 * Precedence, in full:
 *
 *  - Automation replaces the base wherever a lane covers the block, and the
 *    base is what the parameter is everywhere else. A lane that covers half a
 *    block leaves the other half to the base, which is what an automation clip
 *    starting mid-block does.
 *  - Modulation is added to whichever of the two applied, in the normalised
 *    domain, with each link's depth and polarity applied at the link.
 *  - One clamp, after every contribution, and then the parameter's own scale.
 *    A device never receives a value outside its range and never has to check.
 *    Both happen where the stream is read rather than here, at the position
 *    being asked about rather than at the ends of a segment, which is the only
 *    place either is correct once a ramp is involved (ParamBlock.hpp).
 *  - A stepped parameter is quantised by the scale, which is where the steps
 *    are, and never ramped, because there is nothing between two of its values.
 *
 * Which authority state a lane is in is not decided here. The model owns that
 * (AutomationStateMachine), and a lane handed to a block is one the model has
 * already decided is playing; write, touch and latch change what the model
 * does with a gesture rather than what a block does with a lane.
 */

namespace magda::engine {

/**
 * @brief What one modulation link adds to a parameter this block.
 *
 * One value for the block, unless the modifier has a shape inside it (a
 * note-triggered one, #3530), which a segment-accurate parameter reads instead.
 */
struct ModContribution {
    /// The modifier's output, 0 to 1. An inactive modifier outputs 0, which is
    /// what invertOutput exists to make usable for a level curve.
    float value = 0.0f;

    /// The link's depth, -1 to 1. Per link rather than per modifier, because
    /// one modifier drives several parameters by different amounts.
    float amount = 0.0f;

    /// Whether the modifier's 0 to 1 maps to -1 to +1 before the depth is
    /// applied. Per link, like the depth.
    bool bipolar = false;

    /// The modifier's output across the block, 0 to 1, in the block's samples. Empty where it
    /// holds @ref value throughout.
    std::span<const ParamSegment> shape;
};

/** @brief The lanes writing one parameter over one block. */
struct ParamSources {
    /// The stored value, normalised. What the parameter is where no automation
    /// covers it.
    float base = 0.0f;

    /// The curve playing over it, normalised, in this block's sample domain.
    /// Empty when no lane covers any of the block.
    std::span<const ParamSegment> automation;

    /// One past the last sample the lane covers. The block length for a lane
    /// that runs to the end of it, and less for a lane that stops inside it,
    /// where the base takes over again. Ignored when there is no lane.
    int automationEnd = 0;

    /// The links reaching this parameter. Empty for a parameter nothing
    /// modulates, which is almost all of them.
    std::span<const ModContribution> modulation;
};

/**
 * @brief Resolve one parameter's lanes into what its device reads.
 *
 * On the audio thread, once per parameter per block, after
 * ResolvedParams::beginBlock(). Writes into @p out at @p param and touches
 * nothing else.
 *
 * The only place the precedence above is implemented. A device that wanted to
 * know whether its cutoff came from a curve or a knob would have to be told,
 * and nothing tells it.
 */
void resolveParam(ResolvedParams& out, int param, const ParamSpec& spec,
                  const ParamSources& sources);

/**
 * @brief The stretch of an automation curve one block covers (#2118).
 *
 * Writes the block's sample domain: normalised values, sample offsets, ready to
 * be handed to resolveParam as its automation lane. Returns how many segments
 * it wrote, which is zero for a parameter with no curve.
 *
 * One segment for a parameter its device reads once per block, holding the
 * value the curve has at the block's first sample: a parameter settles at the
 * block boundary unless it asks for more.
 *
 * A parameter that asked for segment accuracy gets a segment per knot the block
 * contains: every breakpoint, and the apex of a hard corner, which is where
 * that curve turns between two breakpoints rather than at one. A step holds
 * rather than travelling, because a step written as a ramp would glide a device
 * through values the drawn curve never has.
 *
 * What is approximated is the bend of a curved segment, which reads as a
 * straight line between the knots either side of it. Over a few milliseconds
 * that is a difference no device has yet asked to hear; subdividing is what to
 * do when one does.
 */
int bakeCurve(std::span<const magda::AutomationPoint> curve, const ParamSpec& spec,
              const BlockInfo& block, std::span<ParamSegment> out);

/**
 * @brief Resolve every parameter of @p table for one block (#2117).
 *
 * On the audio thread, once per block, before any device runs. Walks the
 * table's resolution order, so a macro driving a macro driving a device
 * parameter needs no second pass: whatever a step reads has already been
 * resolved when it is reached.
 *
 * The order covers the modifiers too (#2119), which is what lets a macro drive
 * an LFO's rate while the LFO drives a cutoff, in the same single pass. @p mods
 * is where their phase lives; without one, every modifier reads the value the
 * table carries, which is the model's own and does not move between publishes.
 *
 * @p links is where one parameter's contributions are gathered, and it has to
 * hold ParamTable::maxLinksPerParam of them. @p segments is where its curve is
 * baked, and it has to hold as many as @p out has room for. Both are passed in
 * rather than owned because this runs on the audio thread and the room has to
 * have been found before the block started; a parameter with more links than
 * there is room for keeps the ones that fit, which cannot happen against a
 * scratch sized from the table it is used with.
 *
 * @p block is what says which stretch of every curve is being asked about, and
 * how many samples that stretch lasts.
 *
 * A table whose size does not match what @p out was prepared for is refused
 * whole rather than resolved partly: the two are indexed by the same ParamId,
 * and a mismatch means they were prepared against different plans.
 */
void resolveParams(const ParamTable& table, ResolvedParams& out, std::span<ModContribution> links,
                   std::span<ParamSegment> segments, const BlockInfo& block,
                   ModRuntime* mods = nullptr);

/**
 * @brief resolveParams over one side's share of the table (#1898): @p order and @p movingOrder
 *        are slices of the table's own, closed under what their steps read.
 */
void resolveParamSteps(const ParamTable& table, ResolvedParams& out,
                       std::span<ModContribution> links, std::span<ParamSegment> segments,
                       const BlockInfo& block, ModRuntime* mods, std::span<const ParamStep> order,
                       std::span<const ParamStep> movingOrder);

/**
 * @brief Resolves again the parameters modifier @p modifier drives among the @p count from
 *        @p first, after it was played again inside the block.
 *
 * Its scratch is on the stack: device ops call this from any thread, each for its own parameters.
 */
void resolveParamsDrivenBy(int modifier, const ParamTable& table, ResolvedParams& out,
                           const ModRuntime& mods, const BlockInfo& block, ParamId first,
                           int count);

/// Timeline-locked generators need a distinct phase at each destination
/// latency. Triggered voices and free-running modulators advance only once.
struct InputModulation {
    LfoState lfo;
    float value = 0;
    bool active = false;
};

/// Re-evaluate moving lanes (including their macro and rate dependencies)
/// for one delayed input. Copy only destinations at this latency.
void resolveInputParams(const ParamTable& table, ResolvedParams& out, ResolvedParams& scratch,
                        std::span<ModContribution> links, std::span<ParamSegment> segments,
                        const BlockInfo& block, const ModRuntime& mods,
                        std::span<const ParamStep> order, std::span<const ParamStep> moving,
                        std::span<InputModulation> modulation, std::span<const int> delays,
                        int delay, double sampleRate);

}  // namespace magda::engine
