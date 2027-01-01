// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/AutomationInfo.hpp"
#include "core/ModInfo.hpp"
#include "core/ModulatorType.hpp"
#include "param/ModBridge.hpp"
#include "param/ParamKey.hpp"
#include "param/ParamSpec.hpp"

/**
 * @file ParamTable.hpp
 * @brief Every parameter behind one plan, and what writes each of them.
 *
 * The plan is topology and carries no values (RenderPlan.hpp). PlanValues is
 * what a mixer move can touch, resolved per op. This is the third piece:
 * what a device reads, resolved per parameter, where a parameter's scale,
 * stored value and links are settled against the plan they belong to.
 *
 * Built off the audio thread, published with the values, and read on the
 * audio thread by ParamResolve.hpp, which turns it into the value streams
 * devices see. Immutable once published, like everything else that crosses
 * that line.
 *
 * Fingerprinted against the plan for the same reason PlanValues is:
 * parameters are addressed by index, and a table resolved against a plan
 * that has since been swapped would put one device's cutoff on another.
 */

namespace magda::engine {

/** @brief Where one link's modulation comes from. */
struct ParamSourceRef {
    enum class Kind : std::uint8_t {
        Parameter,  ///< another parameter's own value, which is what a macro is
        Modifier,   ///< a modifier's output
    };

    Kind kind = Kind::Parameter;

    /// A ParamId, or an index into ParamTable::modifiers.
    int index = INVALID_PARAM_ID;

    bool operator==(const ParamSourceRef& o) const = default;
};

/** @brief One thing writing one parameter's modulation lane. */
struct ParamLink {
    ParamSourceRef source;

    /// Depth and polarity, per link rather than per source: one macro drives
    /// several parameters by different amounts and directions, and that is
    /// where MAGDA keeps them.
    float amount = 0.0f;
    bool bipolar = false;

    /// Which output of an extension modifier this link reads, or -1 for the modifier's value.
    int output = -1;
    /// The output replaces the parameter's stored value rather than adding (ModulatorOutput).
    bool hold = false;
};

/**
 * @brief One modifier instance, as the thing links read.
 *
 * A source with an identity, so a link can name one and the resolution
 * order can account for it, plus what it takes to run it.
 *
 * Four kinds, four settings structs side by side rather than a union or
 * variant: only one is ever live, costing about a hundred bytes of padding
 * per modifier, spent once off the audio thread. A variant would save that
 * at the cost of a discriminated read on the block path, and the table's
 * whole design is that what crosses to the audio thread is flat and
 * copyable.
 */
struct ParamModifier {
    /// The modifier itself: its owner's scope and its id, with no parameter
    /// index (see ParamKey::modId).
    ParamKey key;

    /// Its output, 0 to 1, as the model last saw it. What a kind with no
    /// engine publishes, and what a block with no runtime behind it reads.
    float value = 0.0f;

    ModKind kind = ModKind::Lfo;

    /// A modifier the model has switched off contributes nothing: its links
    /// are not carried, since a bipolar link reading a zero output would
    /// push its parameter down by the link's own depth, and the model's
    /// answer is that there is no modifier there.
    bool enabled = true;

    /// What the modifier is, for whichever @ref kind it is. The other three
    /// are left at their defaults and never read.
    LfoSettings lfo;
    AdsrSettings adsr;
    RandomSettings random;
    FollowerSettings follower;

    /**
     * @brief The track whose signal this modifier listens to, or
     *        INVALID_TRACK_ID.
     *
     * Set for any modifier that listens at all: a follower (nothing but its
     * source), or a MIDI-/audio-triggered one (waiting on that track's notes
     * or level). A free-running or timeline-locked modifier listens to
     * nothing, keeping a plan from carrying a track's signal nobody reads.
     *
     * Which track it is is ModSources.hpp's rule, called by both compilers.
     * Carried on the modifier rather than the plan since it isn't topology,
     * and read by the executor to decide who's on the far end of each
     * modulation tap.
     */
    magda::TrackId source = magda::INVALID_TRACK_ID;

    /// Where in @ref source's chain it listens. Only read for a modifier
    /// listening to audio; a note reaches its listeners from one point,
    /// since MIDI has no fader to sit either side of.
    magda::ModTapPoint tap = magda::ModTapPoint::PreFx;

    /// The notes of another track that trigger it, inclusive (#3757).
    int triggerNoteLow = 0;
    int triggerNoteHigh = 127;

    /// The innermost rack chain around it whose notes are delayed (#3578), for a modifier
    /// listening to its own track. Its notes come from that chain's tap, not the track's.
    magda::RackId noteDelayRack = magda::INVALID_RACK_ID;
    magda::ChainId noteDelayChain = magda::INVALID_CHAIN_ID;

    /// How long after its note a note-triggered modifier starts (#3531).
    magda::ChainNoteDelay startDelay;
    float velocityDepth = 0.0f;
    float velocityCurve = 0.0f;

    /// A level curve's own settings (ModInfo, #3720).
    bool playsThrough = false;
    bool retrigger = true;
    bool sampleAccurate = false;
    float triggerThreshold = 0.1f;
    float triggerHoldSeconds = 0.05f;

    /**
     * @brief The modifier's own Rate parameter, or INVALID_PARAM_ID.
     *
     * Carried only when something reaches it (a lane over the rate, a
     * macro, or another modifier). Most modifiers have a rate nothing
     * touches, and a parameter each for them would be a table mostly made
     * of numbers that never move.
     *
     * Its value is a frequency or a division ordinal depending on tempo
     * sync, the same lane the model's Rate control writes
     * (AutomationInfo's makeHzRateInfo / makeSyncDivisionInfo). The LFO and
     * random walk share it; an envelope's stage lengths and a follower's
     * time constants aren't rates and have none.
     */
    ParamId rate = INVALID_PARAM_ID;

    /// An extension's modulator (#3638): its compiled state, null for the built-in kinds. Its
    /// type carries the voice across tables; it has one output per link in the model's order.
    std::shared_ptr<const magda::ModulatorProgram> program;
    juce::String extensionType;
    int outputs = 0;
    /// Takes its notes where the track's switch keys are taken out (#3922), not at the instrument.
    bool hearsSwitchKeys = false;
};

/// Whether @p modifier takes its notes from the modulation tap keyed @p tap: a delayed chain's
/// tap for the modifiers inside it, the track's own for every other. One with switch keys has the
/// tap at the start of the track instead.
inline bool hearsNotesAt(const ParamModifier& modifier, const OpKey& tap) {
    if (modifier.hearsSwitchKeys || tap.role == OpRole::SwitchKeyTap)
        return modifier.hearsSwitchKeys && tap.role == OpRole::SwitchKeyTap;
    return modifier.noteDelayRack == tap.rackId && modifier.noteDelayChain == tap.chainId;
}

/**
 * @brief One step of the order a block resolves in.
 *
 * Parameters and modifiers depend on each other in both directions: a
 * parameter reads the modifiers linked to it, a modifier reads the Rate
 * parameter driving it. One order over both lets a macro drive an LFO's
 * rate while the LFO drives a cutoff, in one pass, with no second look and
 * no fixed point.
 */
struct ParamStep {
    enum class Kind : std::uint8_t {
        Parameter,  ///< resolve the parameter at @ref index
        Modifier,   ///< advance the modifier at @ref index
    };

    Kind kind = Kind::Parameter;
    int index = 0;

    bool operator==(const ParamStep&) const = default;
};

/**
 * @brief The parameters of one plan, with their scales, values and links.
 *
 * Flat and index-parallel: a ParamId indexes keys, specs and base alike.
 * Links are stored once, in one vector, with each parameter's own in a
 * half-open range of it.
 */
struct ParamTable {
    /// The plan this was resolved against. Zero for a table belonging to no
    /// plan, which is what a test resolving parameters on their own has.
    std::uint64_t planFingerprint = 0;

    std::vector<ParamKey> keys;
    std::vector<ParamSpec> specs;

    /// The stored value, normalised. What a knob, a control surface or a
    /// host write moves, and what the parameter is where no automation
    /// covers it.
    std::vector<float> base;

    /// The device parameter index each entry carries, or -1. An entry's
    /// position is not the slot it stands for (#2629).
    std::vector<int> slots;

    /// Whether a lane, macro or modifier writes the parameter over its stored
    /// value.
    std::vector<std::uint8_t> driven;

    /// Links reaching parameter i: links[linkOffsets[i], linkOffsets[i + 1]).
    /// One vector rather than one per parameter, since almost no parameter
    /// has a link and a vector each would be an allocation each.
    std::vector<ParamLink> links;
    std::vector<int> linkOffsets;

    std::vector<ParamModifier> modifiers;

    /**
     * @brief The curves drawn on the modifiers, in one arena.
     *
     * modCurvePoints[modCurveOffsets[i], modCurveOffsets[i + 1]) is the
     * cycle modifier i has drawn on it; empty means a built-in waveform,
     * which is almost all of them. One arena rather than a vector each, for
     * the reason the links have one.
     */
    std::vector<magda::CurvePointData> modCurvePoints;
    std::vector<int> modCurveOffsets;

    /**
     * @brief The lane playing over each parameter, in beats.
     *
     * Breakpoints, as the model draws them: curvePoints[curveOffsets[i],
     * curveOffsets[i + 1]) is the curve over parameter i; empty is a
     * parameter with no lane, an empty lane, or one the model isn't
     * currently playing.
     *
     * Beats rather than samples, and not baked into segments here, since a
     * block decides which part of a curve is being asked about and how long
     * it lasts -- resolving into samples at publish time would force a
     * republish on every tempo move.
     *
     * A clip-based lane arrives already flattened (loops unrolled, gaps
     * held at the nearest clip edge, overlaps resolved by the lane's own
     * precedence) -- the model's answer to what the lane is (#1087), which
     * the engine reuses rather than recomputing.
     */
    std::vector<magda::AutomationPoint> curvePoints;
    std::vector<int> curveOffsets;

    /**
     * @brief The order the block resolves in.
     *
     * Every parameter and every modifier, once each, arranged so anything a
     * step reads has already been resolved when reached -- a macro driving
     * an LFO's rate while the LFO drives a device parameter needs no second
     * pass and no fixed point, and the audio thread just walks a vector.
     */
    std::vector<ParamStep> order;

    /// @ref order without the parameters nothing drives: what a block re-resolves while its
    /// table is unchanged, since an undriven parameter resolves to its stored value every time.
    std::vector<ParamStep> movingOrder;

    /**
     * @brief The two sides of the render (#1898): what may be rendered ahead (0) and what the
     *        callback runs (1), against the plan the table was resolved for.
     *
     * @ref order and @ref movingOrder split by side, and the side of each parameter, modifier
     * and plan op. Filled with the table rather than when a plan is prepared, so a values publish
     * that moves the order moves the slices with it. Empty on a table built without a plan,
     * which resolves whole on one side and is never split.
     */
    std::array<std::vector<ParamStep>, 2> sideOrder;
    std::array<std::vector<ParamStep>, 2> sideMovingOrder;
    std::vector<std::uint8_t> paramSide;
    std::vector<std::uint8_t> modifierSide;
    std::vector<std::uint8_t> opSide;
    /// Whether every op reads the side it runs on, which promotion makes true. A table where
    /// it is not cannot be rendered side by side.
    bool sidesAgree = false;

    /// Distinct per compiled table, so a resolver can tell the table it resolved last from a
    /// new one at the same address. Zero for a table built by hand, which is resolved whole.
    std::uint64_t serial = 0;

    /// The most links any one parameter has, i.e. how much room the block
    /// resolver needs to gather one parameter's contributions.
    int maxLinksPerParam = 0;

    /**
     * @brief Identity of the layout: which parameter is at which ParamId.
     *
     * What the plan's fingerprint is to the op values, one level down. Two
     * tables of the same size can still put different parameters at the
     * same address (a macro dropped from one scope and picked up in another
     * leaves the count alone but moves every device window after it), so
     * anything holding an index resolved against one table must be able to
     * tell the other table isn't it.
     *
     * Over the keys in order, and nothing else: values, links and the
     * resolution order all change without moving a parameter, and a
     * fingerprint that moved with them would turn every knob into a
     * structural edit.
     */
    std::uint64_t layoutFingerprint = 0;

    /**
     * @brief Identity of the modifier list: which modifier is at which index.
     *
     * What @ref layoutFingerprint is to the parameters, needed separately
     * because modifiers aren't parameters: a scope gaining a page of them
     * moves every modifier after it without touching a key, and the runtime
     * holding each one's phase is indexed the same way. Without it, a
     * values publish would hand one LFO's phase to another.
     */
    std::uint64_t modifierFingerprint = 0;

    /** Where one device's parameters sit in the table. */
    struct DeviceWindow {
        ParamId first = 0;
        int count = 0;
    };

    /// Contiguous per device, one entry per parameter it declared, ascending by
    /// slot. Which slot an entry carries is @ref slots.
    std::unordered_map<DeviceKey, DeviceWindow, DeviceKeyHash> deviceWindows;

    /// What the model asked for that this could not express, in the order
    /// it was met. Never a silent drop, exactly as the plan compiler's are.
    std::vector<std::string> diagnostics;

    /// Parameters by their key. Built with the table, since both the link
    /// resolution that fills it and the lane binding that will read it
    /// (#2118) ask the same question.
    std::unordered_map<ParamKey, ParamId, ParamKeyHash> byKey;

    int size() const {
        return static_cast<int>(keys.size());
    }

    /// The parameter @p key names, or INVALID_PARAM_ID.
    ParamId find(const ParamKey& key) const {
        const auto found = byKey.find(key);
        return found == byKey.end() ? INVALID_PARAM_ID : found->second;
    }

    /// The links reaching @p param, empty when nothing modulates it.
    std::span<const ParamLink> linksFor(ParamId param) const;

    /// The lane playing over @p param, empty when none is.
    std::span<const magda::AutomationPoint> curveFor(ParamId param) const;

    /// The cycle drawn on modifier @p modifier, empty when it plays a built-in
    /// waveform.
    std::span<const magda::CurvePointData> modCurveFor(int modifier) const;

    /// Where @p device's parameters are, or a window of nothing.
    DeviceWindow windowFor(const DeviceKey& device) const {
        const auto found = deviceWindows.find(device);
        return found == deviceWindows.end() ? DeviceWindow{} : found->second;
    }

    /// The slots @p window carries, one per entry, ascending.
    std::span<const int> slotsIn(const DeviceWindow& window) const;

    /// Whether each of @p window's entries is driven, one per entry.
    std::span<const std::uint8_t> drivenIn(const DeviceWindow& window) const;

    /// The parameter at @p slot of @p device, or INVALID_PARAM_ID for a slot
    /// the window does not carry.
    ParamId deviceParam(const DeviceKey& device, int slot) const;
};

/**
 * @brief The layout fingerprint of a sequence of keys.
 *
 * Exposed because the thing that has to agree about a layout isn't always
 * the thing that built it: an executor prepared against one table meets
 * another, and asks whether the parameter at an index is still the
 * parameter that index was resolved for.
 */
std::uint64_t paramLayoutFingerprint(const std::vector<ParamKey>& keys);

/**
 * @brief The modifier fingerprint of a modifier list.
 *
 * Exposed for the same reason the layout's is: the thing holding a
 * modifier's phase was prepared against one list and has to be able to
 * tell the table it meets is not it.
 */
std::uint64_t paramModifierFingerprint(const std::vector<ParamModifier>& modifiers);

}  // namespace magda::engine
