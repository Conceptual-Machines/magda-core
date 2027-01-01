// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/Crossover.hpp"
#include "param/ParamTable.hpp"
#include "plan/RenderPlan.hpp"

namespace magda {
struct TrackInfo;
}

/**
 * @file PlanValues.hpp
 * @brief The values a plan's ops read, resolved out of the model.
 *
 * The plan carries no gain, no fader position, no send level and no mute: it is
 * topology, and topology changes at human speed. Everything a mixer move can
 * touch lives here instead, resolved into a flat per-op table off the audio
 * thread and read by index during the block. Moving a fader therefore never
 * compiles a plan.
 */

namespace magda::engine {

/**
 * @brief What one op needs from the model to render a block.
 *
 * Deliberately one shape for every value-carrying op: a Gain sets both channels
 * alike, a Fader splits volume across them through the pan law, a SendTap
 * carries the send level. The executor applies gains; it does not know what a
 * pan law is.
 */
struct OpValue {
    float gainLeft = 1.0f;
    float gainRight = 1.0f;

    /// A rack chain's level from its selector zone, applied over both gains.
    float zoneGain = 1.0f;

    /// The op contributes nothing this block. Silence rather than a zero gain,
    /// because the one thing that sets it (a rack chain taken out of the mix by
    /// mute or by a sibling's solo) gates the chain's MIDI as well as its
    /// audio, and no gain can silence a MIDI stream.
    bool silent = false;

    /// Whether a Subtract takes its dry side away, which is whether the device
    /// or rack it is keyed to is soloing its delta. Its own field rather than a
    /// gain on the dry edge, because the safe reading of a value that does not
    /// apply is "unchanged", and for a difference that is taking nothing away
    /// rather than taking all of it. kUnityValue would otherwise mean every
    /// delta in the plan, which for a device that passes its input through is
    /// the whole track going quiet.
    bool subtractsDry = false;

    /// Whether a Device op puts out the key it was handed instead of what it
    /// made of its input (#2329). A value like the delta above, so monitoring a
    /// sidechain rebuilds nothing; the device still runs, so its own metering
    /// and smoothing carry on and switching back is not a click. Nothing to
    /// listen to is silence, which is what a slot monitoring an unconnected key
    /// should sound like.
    bool listensToSidechain = false;

    /// DeviceProcess: the slot is bypassed and the device takes the bypass itself (#3831).
    bool bypassed = false;

    /// Whether this op contributes to an observable result or owns state that
    /// must continue advancing. Resolved off the audio thread; true is the
    /// conservative default for absent, stale and hand-built value tables.
    bool required = true;

    /// The input an OutputSelect lets through: 0 the master, n the nth audition source (#3081).
    std::uint8_t heardInput = 0;

    /// A BandSplit's crossovers, low to high. Values rather than topology, so dragging one
    /// recompiles nothing; split into arrays to keep every other op's value small.
    std::uint8_t crossoverCount = 0;
    std::array<float, kMaxCrossovers> crossoverHz{};
    std::array<CrossoverSlope, kMaxCrossovers> crossoverSlope{};

    /// A KeyFilter's cutoffs; 0 switches that filter out.
    float keyHighPassHz = 0.0f;
    float keyLowPassHz = 0.0f;

    /// A split with variations (#3915): the chains that take turns, by bit in port order, and the
    /// rack's chain selector, negative where the chains' selector zones are not to be read.
    std::uint64_t playableChains = ~std::uint64_t{0};
    float chainSelector = -1.0f;
    /// A multichannel rack's split (#3938): the channel live MIDI plays, 0 for the one its own
    /// MIDI channel numbers.
    int liveChannel = 0;

    /// A NoteDelay's delay: milliseconds, or beats when synced. Negative keeps the delay the
    /// line last ran at, which is what a table that does not apply should do.
    float noteDelay = -1.0f;
    bool noteDelaySynced = false;
};

/**
 * @brief What an op renders with when no table applies to the plan.
 *
 * Unity and audible, which is the only safe reading of values that were
 * resolved against something else: a gain nobody asked for is a mix nobody
 * mixed, and a silence nobody asked for is a track that has gone missing.
 */
inline constexpr OpValue kUnityValue{};

/**
 * @brief Per-op values for one compiled plan, indexed by OpId.
 *
 * Published to the audio thread as a whole; the executor never mutates it.
 * Carries the fingerprint of the plan it was resolved against, because values
 * and plans are published separately: a table left over from a plan that has
 * since been swapped would otherwise be applied by index to whatever op now
 * sits there.
 */
struct PlanValues {
    std::uint64_t planFingerprint = 0;
    std::vector<OpValue> ops;

    /**
     * @brief The parameters behind the same plan (#2117).
     *
     * The other half of what a plan reads out of the model, and it travels here
     * rather than beside it because the two answer one question at two
     * granularities: what a mixer move did to an op, and what a knob, a macro
     * or a modifier did to a device's own parameters. Both are resolved off the
     * audio thread against one plan, both are published whole, and a device
     * hearing one of them from a previous plan is the same bug either way.
     *
     * Shared rather than owned so that a table outlives the publish that
     * replaced it for exactly as long as the audio thread is still inside it,
     * and so that holding one costs a pointer wherever it is held.
     *
     * A fresh one per publish, for now: resolvePlanValues compiles the table
     * every time it resolves the op values, so a fader move pays the model walk
     * and the topological sort as well. That is a vector and a sort off the
     * audio thread at the speed a mouse moves, which is affordable and not
     * free. Reusing the previous table when the compile would be identical is
     * what the shared pointer leaves room for; deciding that needs something
     * that says the model has not changed, and nothing says it yet.
     *
     * Null for a plan resolved without one, which is every test that is not
     * about parameters and every render of a project that has none.
     */
    std::shared_ptr<const ParamTable> params;
};

/**
 * @brief Resolve the model into per-op values for a compiled plan.
 *
 * Runs off the audio thread. Reads the same model the plan was compiled from,
 * and matches ops to it by OpKey rather than by walking the model in compile
 * order, so the two cannot drift out of step.
 *
 * Returns one message per thing it could not resolve, in op order. As with the
 * compiler's diagnostics, nothing is dropped in silence.
 *
 * @param tracks  every non-master track, as passed to compileRenderPlan
 * @param master  the master track
 * @param lanes   the automation lanes the project has, and the clips they name.
 *                Empty is a project with no automation, and every render that
 *                is not about it.
 */
std::vector<std::string> resolvePlanValues(const RenderPlan& plan,
                                           const std::vector<TrackInfo>& tracks,
                                           const TrackInfo& master, PlanValues& values,
                                           std::span<const magda::AutomationLaneInfo> lanes = {},
                                           std::span<const magda::AutomationClipInfo> clips = {});

/**
 * @brief Let @p input of the plan's output select be heard: 0 the master, n the nth audition
 *        source (#3081). Off the audio thread; a plan without a select is left alone.
 */
void selectHeardInput(const RenderPlan& plan, int input, PlanValues& values);

/**
 * @brief Mark pure ops that no observable or stateful op needs.
 *
 * Runs off the audio thread. A malformed plan or a value table resolved for a
 * different plan leaves every op required.
 */
void resolveRequiredOps(const RenderPlan& plan, PlanValues& values);

/**
 * @brief Gain a volume fader applies, given a linear volume from the model.
 *
 * Mirrors the current engine's fader, which stores a slider position rather
 * than a gain: the position clamps to [0, 1], so the fader tops out at +6 dB
 * and floors at -100 dB, and a value outside that range is clipped rather than
 * scaled. Exposed because the null-diff harness compares against exactly this.
 */
float faderGainFromVolume(float volume);

/** As faderGainFromVolume, for the model fields that store dB. */
float faderGainFromDecibels(float decibels);

/**
 * @brief Per-channel gains for the linear pan law, the only law MAGDA uses.
 *
 * Boosts the near side rather than attenuating the far one: centre is unity,
 * hard left is (2, 0). A pad or track mixed through a constant-power law would
 * sit 3 dB quieter than the same signal on a track, which is the bug this law
 * exists to avoid.
 */
void applyLinearPanLaw(float gain, float pan, float& left, float& right);

/**
 * @brief Pan as the fader stores it: a deadband around centre, then clamped.
 *
 * Exposed because the fader is resolved in two places now. What a publish knows
 * is where the model left the pan; what a block knows is where a lane has moved
 * it to, and both have to be read through the same deadband or a pan lane would
 * pass through a centre the model never has.
 */
float faderPanPosition(float pan);

}  // namespace magda::engine
