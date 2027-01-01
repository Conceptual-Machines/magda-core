// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>
#include <tuple>
#include <vector>

#include "core/ChainZones.hpp"
#include "core/TypeIds.hpp"
#include "core/VariationPicker.hpp"

/**
 * @file RenderPlan.hpp
 * @brief The native engine's render plan IR.
 *
 * A render plan is a flat, dependency-ordered list of ops. It encodes signal
 * topology only: tracks, devices, routing, sends. Clip positions, automation
 * curves, modulation and parameter values are NOT in the plan: ops read those
 * through separately swapped snapshots, so editing them never triggers a
 * compile. Structural recompiles therefore happen only at human speed.
 *
 * A published plan is immutable. Every structural change compiles a new plan
 * and swaps it in atomically; the differ carries runtime state across the swap
 * by matching ops on their OpKey.
 *
 * Not everything in a plan came from the compiler. A plan published while an
 * edit is being faded in carries Crossfade ops the compiler never emitted, put
 * there by a pass over its output (see PlanCrossfade.hpp); they are ordinary
 * ops in every other respect, and they leave again at the next publish.
 *
 * Latency compensation splits along the same seam. Where the delay lines go is
 * topology and lives here as Delay ops; how many samples each one holds is a
 * property of a loaded plugin, which the model cannot know and the compiler has
 * never seen, so it is resolved when the plan is prepared against its bindings.
 * A plugin whose reported latency changes therefore re-prepares rather than
 * recompiling, and the plan, its fingerprint and everything keyed on an OpKey
 * come through untouched.
 */

namespace magda::engine {

/** Index of an op inside RenderPlan::ops. */
using OpId = int;
constexpr OpId INVALID_OP_ID = -1;

/** Which kind of signal a port carries. */
enum class SignalKind : std::uint8_t { Audio, Midi };

/**
 * @brief One output port: what it carries, and for audio, how wide.
 *
 * The bus is stereo, so a port is at most stereo. A mono port is one channel
 * that every reader hears on both sides of its slot, the way the current
 * engine reads a one-pin source off pin 1 twice. The producing op copies it
 * across, so nothing downstream has to know. Zero channels means the port
 * carries nothing; it is kept so port positions do not shift when a device
 * reports no audio output.
 */
struct PortDesc {
    SignalKind kind = SignalKind::Audio;
    std::uint8_t channels = 2;

    // Implicit, so existing {SignalKind::Audio} port lists still mean what they
    // did: a bare kind is the bus at full width.
    PortDesc(SignalKind k = SignalKind::Audio)
        : kind(k), channels(k == SignalKind::Audio ? 2 : 0) {}
    PortDesc(SignalKind k, std::uint8_t c) : kind(k), channels(c) {}

    bool operator==(const PortDesc&) const = default;
};

/** Packed callback channels driven by one hardware Output op. */
struct HardwareOutputRoute {
    int leftChannel = 0;
    int rightChannel = 1;

    bool valid() const {
        return leftChannel >= 0 &&
               (rightChannel == -1 || (rightChannel >= 0 && rightChannel != leftChannel));
    }
    bool operator==(const HardwareOutputRoute&) const = default;
};

// Output ports of a Device op, in order. Port 0 is the device's audio output,
// and it is the one the chain carries on from. A device that writes MIDI has it
// at port 1. Anything after that is a multi-out instrument's further output
// pairs, in pair order, and those leave the chain rather than continuing along
// it: each is read by the MultiOut track whose MultiOutTrackLink names that
// pair, the way the current engine gives the pair its own RackInstance reading
// its own pins. The order is what makes the two existing shapes, {Audio} and
// {Audio, Midi}, special cases of it rather than something a reader has to tell
// apart.

/// Output pairs past the main one that one Device op may carry.
///
/// Not a limit the model has. `InstrumentRackManager::wrapMultiOutInstrument`
/// adds one rack pin per channel with no clamp, and a device's pairs are read
/// off the plugin's own buses, so the model will describe as many as the plugin
/// reports. (The clamp in `RackSyncManager` is the user-rack chain mechanism,
/// which is unrelated: see the aux-output note in PlanCompiler::emitRack.)
///
/// What is bounded is the executor, which gathers a device's pair blocks on the
/// stack because the parallel executor runs Device ops on any thread and shared
/// storage would be two devices writing one array. This is that budget, and it
/// is generous next to the widest plugins in use: 64 pairs is 128 channels.
/// A device with more is reported by the compiler rather than quietly shortened.
constexpr int kMaxMultiOutPairs = 64;

/**
 * @brief What an op computes.
 *
 * The vocabulary is deliberately small: anything a device does beyond
 * processing (its gain trim, its meter tap) is its own op, so the differ can
 * carry, rebuild and crossfade those pieces independently. Fusing adjacent
 * cheap ops is a later back-end pass over the same flat list.
 */
enum class OpKind : std::uint8_t {
    /// A track's audio clips: the arrangement, and whichever session slot a launch handle has
    /// playing (#2301). One op, because outside a hand-over only one of them sounds.
    ClipAudio,
    ClipMidi,  ///< MIDI clip playback for one track

    /// The session's MIDI for one track: whichever slot a launch handle currently has playing
    /// (#2301). One op per track rather than per slot, so adding a scene does not reshape
    /// the plan.
    SessionMidi,
    AudioInput,  ///< live hardware audio input
    MidiInput,   ///< live MIDI input
    Device,      ///< a device instance (instrument, effect, MIDI or analysis)
    MixAudio,   ///< ordered sum of audio inputs (summing order is compiled, never scheduling order)
    MergeMidi,  ///< ordered merge of MIDI inputs
    MidiNoteGate,  ///< passes a note range through, transposed onto a root
    Subtract,      ///< one audio input minus another: what a delta solo hears
    Delay,         ///< latency compensation on one edge; the sample count is bound at prepare time
    Crossfade,     ///< an edge as it was and as it is, ramped from one to the other
    Gain,          ///< scalar gain
    Fader,         ///< volume + pan, and the MIDI its stage passes on
    SendTap,       ///< pre/post-fader tap feeding another track
    Meter,         ///< level tap read by the UI
    ModSource,     ///< a track's signal as the modulation system reads it
    Output,        ///< hardware output

    /// The master path or one audition source, chosen by value and crossfaded on a switch
    /// (#3081). Input 0 is the master; it runs at the callback, so a switch is heard at once.
    OutputSelect,

    // A hardware insert, which is these two with the outside world between them
    // (#2245). Not a device with special cases: the plan already has ops for
    // things that consume a signal and things that produce one.
    InsertSend,    ///< audio or MIDI leaving the machine; consumes, produces nothing
    InsertReturn,  ///< what comes back, and where the round trip's latency is declared

    // A routing loop's one-block carry, in the same two halves. An internal
    // input route that closes a cycle cannot be an ordering edge, and every
    // plan input references an earlier op, so the edge is cut and rejoined
    // through storage: the return hands on what the send wrote last block
    // (#2612). Which of the two a track gets is decided by topology alone, so
    // the monitor switch never moves it.
    /// The source's signal into the carry; consumes, produces nothing. Its
    /// second input is the paired return, which it does not read: the carry is
    /// read before it is written, and on a parallel schedule only an edge says
    /// so.
    FeedbackSend,
    FeedbackReturn,  ///< last block's carry, read a block before the send fills it

    /// A deterministic port as the callback reads it: where an op that runs at the callback
    /// (live, or driving hardware) takes a signal that may be rendered ahead (#1898). Passes
    /// its input through; deterministic itself, so it renders with its producer.
    Handoff,

    /// Notes routed to one output per rack chain by that chain's zones (#3007).
    MidiZoneSplit,
    /// A multiband rack's input split into its bands, one audio output per band, low to high.
    BandSplit,
    /// A sidechain key's high-pass and low-pass; the cutoffs are values.
    KeyFilter,
    /// A rack chain's MIDI, heard later by the chain's note delay (#3578). Reports no latency.
    NoteDelay,
};

/// The most audition sources an OutputSelect carries beside the master path (#3081).
constexpr std::size_t kMaxAuditionSources = 8;

/// The most outputs a MidiZoneSplit has: its executor routes a note by a 64-bit port mask.
constexpr std::size_t kMaxZoneRoutes = 64;

/**
 * @brief The op's structural role at its model location.
 *
 * Model ID alone does not identify an op: one device contributes a process op,
 * a gain op and a meter op, all keyed on the same DeviceId. The role is the
 * second half of the differ's identity key.
 */
enum class OpRole : std::uint8_t {
    ClipAudio,                ///< the track's audio clips, arrangement and session
    ClipMidi,                 ///< the track's MIDI clip source
    LiveAudioInput,           ///< the track's live audio input
    LiveInputMeter,           ///< the live audio input's level tap, ahead of the monitor gate
    LiveMidiInput,            ///< the track's live MIDI input
    LiveInputGate,            ///< whether the track hears its live audio input
    SessionMidi,              ///< the track's session MIDI
    TrackAudioInput,          ///< sum of everything feeding the track's chain head
    TrackMidiInput,           ///< merge of everything feeding the track's chain head
    DeviceProcess,            ///< the device itself
    DeviceInject,             ///< an instrument's output summing into the bus flowing past it
    DeviceDelta,              ///< the device's output minus the dry input it was handed
    DeviceGain,               ///< the device slot's gain trim
    DeviceSidechainGain,      ///< the trim on the key feeding the device's sidechain slot
    DeviceSidechainFilter,    ///< the key's high-pass and low-pass, after its trim
    DeviceSidechainNoteGate,  ///< the notes a MIDI sidechain source passes to the device
    DeviceMeter,              ///< the device slot's level tap
    ChainMidiMerge,           ///< raw chain MIDI merged with a device's MIDI output
    PadNoteGate,              ///< one pad chain's note range and transposition
    RackChainFader,           ///< one rack chain's volume + pan
    RackMix,                  ///< sum of a rack's chains
    RackMidiMix,              ///< merge of a rack's chain MIDI outputs
    RackFader,                ///< the rack's output volume + pan
    RackDelta,                ///< the rack's output minus the dry input it was handed
    RackMeter,                ///< the rack's own level tap, at what leaves it
    TrackFader,               ///< the track fader
    TrackMeter,               ///< the track's post-fader, pre-mute level tap
    TrackMute,                ///< mute and solo, applied after the meter and sidechain tap
    SendTap,                  ///< one send slot
    ModulationTap,            ///< one track's signal, read by the modifiers listening to it
    HardwareOutput,           ///< one track or master hardware output
    OutputSelect,             ///< the master's output select (#3081)
    OutputMeter,              ///< the level of what the output select lets through
    InsertSend,               ///< one insert's send
    InsertReturn,             ///< one insert's return
    TrackMidiOut,             ///< a track's MIDI to its hardware MIDI Out, an InsertSend (#3048)
    MidiOutChannel,           ///< the channel a track's hardware MIDI Out sends on (#2209)
    MidiOutRoute,             ///< a track's MIDI Out to another track, keyed to the sender (#2209)

    // Both halves of a cut input route, keyed to the track that reads it, with
    // OpKey::index naming the track it reads from. The source is in the
    // identity because nothing else about the carry carries it: the return's
    // inputs are empty, so a route moved between sources would otherwise
    // compile to the same ops and the differ would hand the new route the old
    // one's carry.
    FeedbackSend,    ///< the source's signal into the track's carry
    FeedbackReturn,  ///< the carry, as the track's input mix reads it

    /// Where the monitor switch lands on a route from another track, the way
    /// LiveInputGate carries it for a hardware input (#2612). Keyed the same
    /// way: index 0 audio, 1 MIDI.
    InputRouteGate,

    // Latency compensation. A delay sits on one edge, so its identity is the
    // op it feeds plus the input slot it fills: the role says which op that is,
    // and OpKey::index says which slot. Two ops of the same kind never share a
    // location, so this is unique wherever the compiler emits it, which
    // validatePlan's key check is what actually guarantees.
    MixInputDelay,           ///< aligns one input of a MixAudio
    MergeInputDelay,         ///< aligns one input of a MergeMidi
    DeviceInputDelay,        ///< aligns one input slot of a Device
    FaderInputDelay,         ///< aligns one input slot of a Fader
    SubtractInputDelay,      ///< aligns one input slot of a Subtract
    OutputSelectInputDelay,  ///< aligns one input slot of an OutputSelect
    ChainCutInputDelay,      ///< aligns one input slot of a RackChainCut

    // A fade sits on one edge, like a delay, so its identity is the op it feeds
    // plus the slot it fills. Unlike a delay it has no role of its own to say
    // which op that is, because it can land on any of them, so everything that
    // identifies the edge goes into OpKey::index instead (see crossfadeIndex).
    // Two fades at one model location, on a fader and on the meter behind it,
    // would otherwise be the same key and the differ would carry one into the
    // other; so would two send taps on one track, which differ by nothing but
    // the index of their slot.
    EdgeCrossfade,  ///< ramps one input slot of the op it is keyed to

    /// A handoff, keyed at its producer's location; OpKey::index orders the handoffs there.
    Handoff,

    RackChainSplit,      ///< a rack's notes, split across its chains by their zones
    RackBandSplit,       ///< a multiband rack's input, split into its bands
    InsertMidiChannel,   ///< the channel an external instrument's MIDI send goes out on (#3164)
    RackChainNoteDelay,  ///< one rack chain's note delay (#3578)
    RackChainCut,        ///< one chain with a variation, cut by a repeated note (#3915)
    ChainMidiOut,        ///< the MIDI leaving a device or rack; a tap's key, never an op's (#3798)
    SwitchKeyTap,        ///< a track's MIDI with its switch keys, for who takes them (#3922)
    SwitchKeyGate,       ///< the track's MIDI without its switch keys
};

// The four things that identify a fade, packed into OpKey::index, low bits
// first. Everything about the edge it sits on is in there, because the location
// fields of the key belong to the op it feeds and two ops at one location can
// both be faded at once.
//
// Depth is what keeps a fade that is still running distinct from the one
// stacked in front of it. A second edit arriving mid-fade cannot use the first
// fade's destination as its old side without stepping to it, so the running
// fade stays in the plan as the new one's old side, and the pair needs two
// keys. It only ever grows outwards: the fade already there keeps its depth,
// and therefore its ramp, for as long as it runs.
constexpr unsigned kCrossfadeSlotBits = 10;
constexpr unsigned kCrossfadeIndexBits = 12;
constexpr unsigned kCrossfadeDepthBits = 3;

/// One past the largest slot, consumer index and depth a fade's key can hold.
constexpr int kCrossfadeMaxSlot = static_cast<int>(1U << kCrossfadeSlotBits);
constexpr int kCrossfadeMaxIndex = static_cast<int>(1U << kCrossfadeIndexBits);
constexpr int kCrossfadeMaxDepth = static_cast<int>(1U << kCrossfadeDepthBits);

/**
 * @brief The key index of a fade on one edge.
 *
 * @param consumerRole   role of the op the fade feeds
 * @param consumerIndex  that op's own key index, which is what tells two send
 *                       taps on one track apart
 * @param slot           the input slot of that op the fade fills
 * @param depth          how many fades are already stacked on this edge
 */
constexpr int crossfadeIndex(OpRole consumerRole, int consumerIndex, int slot, int depth) {
    constexpr auto depthShift = kCrossfadeIndexBits + kCrossfadeSlotBits;
    constexpr auto roleShift = kCrossfadeDepthBits + depthShift;
    return static_cast<int>((static_cast<unsigned>(consumerRole) << roleShift) |
                            (static_cast<unsigned>(depth) << depthShift) |
                            (static_cast<unsigned>(consumerIndex) << kCrossfadeSlotBits) |
                            static_cast<unsigned>(slot));
}

/** The role of the op a fade with this key index feeds. */
constexpr OpRole crossfadeConsumerRole(int index) {
    return static_cast<OpRole>(static_cast<unsigned>(index) >>
                               (kCrossfadeDepthBits + kCrossfadeIndexBits + kCrossfadeSlotBits));
}

/** How many fades this one is stacked on. */
constexpr int crossfadeDepth(int index) {
    return static_cast<int>(
        (static_cast<unsigned>(index) >> (kCrossfadeIndexBits + kCrossfadeSlotBits)) &
        static_cast<unsigned>(kCrossfadeMaxDepth - 1));
}

/** The key index of the op a fade with this key index feeds. */
constexpr int crossfadeConsumerIndex(int index) {
    return static_cast<int>((static_cast<unsigned>(index) >> kCrossfadeSlotBits) &
                            static_cast<unsigned>(kCrossfadeMaxIndex - 1));
}

/** The input slot a fade with this key index fills. */
constexpr int crossfadeSlot(int index) {
    return static_cast<int>(static_cast<unsigned>(index) &
                            static_cast<unsigned>(kCrossfadeMaxSlot - 1));
}

/**
 * @brief Whether an op's output is computable ahead of the transport.
 *
 * Deterministic ops depend only on the model, the transport position and
 * parameter lanes, so an anticipative executor may render them ahead of time.
 * Live ops depend on the outside world (hardware input) and can never be run
 * early; liveness propagates downstream from a live source. Carried on every op
 * from day one so the anticipative executor does not need a new plan format.
 */
enum class LivenessDomain : std::uint8_t { Deterministic, Live };

/**
 * @brief Stable identity of one device instance in the project model.
 *
 * DeviceId is allocated independently for the main FX, post-FX and mixer-
 * analysis sections. It is unique inside one section, across tracks and rack
 * chains, but the same integer may name one device in each section. Runtime
 * ownership therefore needs the section as well as the integer.
 */
struct DeviceKey {
    ChainSegment segment = ChainSegment::Fx;
    DeviceId deviceId = INVALID_DEVICE_ID;

    DeviceKey() = default;
    explicit DeviceKey(DeviceId id) : deviceId(id) {}
    DeviceKey(ChainSegment section, DeviceId id) : segment(section), deviceId(id) {}

    bool operator==(const DeviceKey& o) const {
        return segment == o.segment && deviceId == o.deviceId;
    }
    bool operator!=(const DeviceKey& o) const {
        return !(*this == o);
    }
    bool operator<(const DeviceKey& o) const {
        return std::tie(segment, deviceId) < std::tie(o.segment, o.deviceId);
    }
};

struct DeviceKeyHash {
    std::size_t operator()(const DeviceKey& key) const noexcept {
        auto seed = std::hash<DeviceId>{}(key.deviceId);
        const auto segment = std::hash<unsigned>{}(static_cast<unsigned>(key.segment));
        seed ^= segment + static_cast<std::size_t>(0x9e3779b9U) + (seed << 6U) + (seed >> 2U);
        return seed;
    }
};

/**
 * @brief An op's identity across plan swaps.
 *
 * The differ hash-joins old and new plans on this key. It is a flat value type
 * on purpose: no heap, comparable and hashable, so identity work never
 * allocates. Only the fields relevant to the op's location are set; the rest
 * stay invalid.
 */
struct OpKey {
    TrackId trackId = INVALID_TRACK_ID;
    RackId rackId = INVALID_RACK_ID;
    ChainId chainId = INVALID_CHAIN_ID;
    DeviceId deviceId = INVALID_DEVICE_ID;
    OpRole role = OpRole::TrackAudioInput;
    /// Disambiguates repeats of the same role at the same location (send slot).
    int index = 0;
    /// Which independently allocated device-id space this location belongs to.
    ChainSegment segment = ChainSegment::Fx;

    DeviceKey deviceKey() const {
        return DeviceKey{segment, deviceId};
    }

    bool operator==(const OpKey& o) const {
        return trackId == o.trackId && rackId == o.rackId && chainId == o.chainId &&
               deviceId == o.deviceId && role == o.role && index == o.index && segment == o.segment;
    }
    bool operator!=(const OpKey& o) const {
        return !(*this == o);
    }
    bool operator<(const OpKey& o) const;
};

/// The key of the Meter op at @p trackId's output. One definition, because a
/// host looking a meter up under a key one field out reads nothing (#2570).
inline OpKey trackMeterKey(TrackId trackId) {
    return OpKey{trackId,           INVALID_RACK_ID,    INVALID_CHAIN_ID,
                 INVALID_DEVICE_ID, OpRole::TrackMeter, 0};
}

/// The key of the Meter op on what the output select lets through (#3081).
inline OpKey outputMeterKey() {
    return OpKey{MASTER_TRACK_ID,   INVALID_RACK_ID,     INVALID_CHAIN_ID,
                 INVALID_DEVICE_ID, OpRole::OutputMeter, 0};
}

/// The key of @p trackId's live audio input meter, ahead of its monitor gate.
inline OpKey liveInputMeterKey(TrackId trackId) {
    return OpKey{trackId,           INVALID_RACK_ID,        INVALID_CHAIN_ID,
                 INVALID_DEVICE_ID, OpRole::LiveInputMeter, 0};
}

/// The key of the gate @p trackId's MIDI input arrives through when it names another track.
inline OpKey midiInputRouteKey(TrackId trackId) {
    return OpKey{trackId,           INVALID_RACK_ID,        INVALID_CHAIN_ID,
                 INVALID_DEVICE_ID, OpRole::InputRouteGate, 1};
}

/// The key of the gate @p senderId's MIDI Out reaches another track through (#2209).
inline OpKey midiOutRouteKey(TrackId senderId) {
    return OpKey{senderId,          INVALID_RACK_ID,      INVALID_CHAIN_ID,
                 INVALID_DEVICE_ID, OpRole::MidiOutRoute, 0};
}

/// The key of the Meter op at @p rackId's output, for the same reason (#2649).
/// A rack id is the project's, so the segment is what the rack stands in
/// rather than part of its identity -- one rack, one meter.
inline OpKey rackMeterKey(TrackId trackId, RackId rackId, ChainSegment segment) {
    return OpKey{trackId,           rackId, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                 OpRole::RackMeter, 0,      segment};
}

/** A reference to one output port of an earlier op. */
struct PortRef {
    OpId op = INVALID_OP_ID;
    int port = 0;

    bool valid() const {
        return op != INVALID_OP_ID;
    }
    bool operator==(const PortRef& o) const {
        return op == o.op && port == o.port;
    }
};

/** An unconnected input slot. Legal wherever the op's arity declares a slot
 *  that this model configuration does not fill (an effect with no MIDI input,
 *  a device with no sidechain source). */
constexpr PortRef noInput() {
    return PortRef{};
}

/** @brief One chain of a rack with variations or channels, and the one it plays (#3915). */
struct HitRoute {
    ChainId chain = INVALID_CHAIN_ID;
    /// 0 plays on every hit.
    int variation = 0;
    /// Its channel in a multichannel rack, where it plays only the notes naming it (#3938).
    int channel = 0;

    bool operator==(const HitRoute&) const = default;
};

/** @brief How a rack picks the variation each hit plays (#3915). */
struct HitRules {
    VariationOrder order = VariationOrder::Forward;
    /// A hit fades out what its note still plays in the other variations.
    bool cutRepeats = false;
    /// The key that picks variation 1, the ones above it the rest; negative for none (#3918).
    int firstKey = -1;
    /// Each note plays the one chain whose channel it names (#3938).
    bool multichannel = false;

    bool operator==(const HitRules&) const = default;
};

/// On a split's hits port a chain's number opens its gate, and its number past this closes it.
inline constexpr int kHitCutOffset = static_cast<int>(kMaxZoneRoutes);

/**
 * @brief One node of the render plan.
 *
 * Input arity is fixed per OpKind (see arityOf), so slot meaning is positional
 * and stable: unfilled slots hold an invalid PortRef rather than shifting the
 * remaining inputs down.
 */
struct PlanOp {
    OpKind kind = OpKind::MixAudio;
    OpKey key;
    LivenessDomain liveness = LivenessDomain::Deterministic;
    /// Live because a modulation component it reads is (#1898): a live source with no plan edge.
    bool liveByModulation = false;
    /// Live because its track plays session clips or an instrument, which answer at the callback
    /// (#1898).
    bool liveByPlayback = false;
    std::vector<PortRef> inputs;
    std::vector<PortDesc> outputs;

    /// Callback channels for an Output op. Right channel -1 is mono.
    HardwareOutputRoute hardwareOutput;

    /// Channels of audio a Device op reads from its first input port. The port
    /// belongs to the chain and stays stereo; a device declaring one input
    /// channel gets only the first. That matches the current engine, which
    /// wires pin 1 and leaves pin 2 unconnected. It is not a downmix. Zero for
    /// every other op kind, and for a device not connected to the bus at all.
    std::uint8_t audioInputChannels = 0;

    /// The notes a MidiNoteGate passes, inclusive, and the semitone shift it
    /// applies to what it passes.
    ///
    /// Topology rather than a value: a note range is not something a mixer move
    /// can touch, so it belongs here beside audioInputChannels rather than in
    /// the value table, and editing a pad's range recompiles the way adding a
    /// device does. `noteGateTranspose` is `rootNote - lowNote`, resolved at
    /// compile time so the audio thread adds one number instead of doing the
    /// arithmetic per event. Zero for every other op kind.
    std::uint8_t noteGateLow = 0;
    std::uint8_t noteGateHigh = 127;
    std::int8_t noteGateTranspose = 0;

    /// The channel a MidiNoteGate rewrites what it passes to, 1-16, or 0 to leave it (#2209).
    std::uint8_t noteGateChannel = 0;

    /// The notes inside that range a MidiNoteGate still keeps out: a track's switch keys (#3922).
    std::bitset<128> noteGateOut;

    /// A MidiZoneSplit's zones, one per output port and in port order, at most
    /// kMaxZoneRoutes. Topology for the same reason a note gate's range is.
    std::vector<ChainZones> zoneRoutes;

    /// A MidiZoneSplit whose chains have variations (#3915): one route per zone, else empty.
    /// Its port 0 then carries what opens and closes the chains' gates, and the chains follow
    /// from port 1.
    std::vector<HitRoute> hitRoutes;
    HitRules hitRules;

    /// A pad fader's level and pan, as parameter indices of the device that
    /// owns the pad (OpKey::deviceId).
    ///
    /// A rack chain's fader is not addressable in the model and keeps whatever
    /// the value table published. A Drum Grid's pads are the exception: their
    /// level and pan are real automatable parameters of the Drum Grid, so a lane,
    /// a macro or a modifier can play over them and the fader has to read the
    /// table like a track's does. -1 for every other fader.
    int padLevelParam = -1;
    int padPanParam = -1;

    /// A rack chain fader's zones, of which the executor reads the selector
    /// zone when the rack's chain selector is modulated (#1808).
    ChainZones chainZones;

    /// A choked pad's fader (#3534): the grid's notes its pad plays, and those that choke it.
    /// The fader's MIDI input is the grid's, read for these and not passed on.
    std::bitset<128> chokeOwn;
    std::bitset<128> chokedBy;
};

/** @brief The master's Output op, which also feeds the master tap (#3424). */
inline bool isMasterOutput(const PlanOp& op) {
    return op.kind == OpKind::Output && op.key.trackId == MASTER_TRACK_ID;
}

/** @brief An insert's send, which reads the insert's CC knobs (#3164). Not a track's MIDI Out. */
inline bool readsInsertControls(const PlanOp& op) {
    return op.kind == OpKind::InsertSend && op.key.role == OpRole::InsertSend;
}

/** @brief Producer ops an op waits on, each counted once however many slots it feeds. */
inline std::vector<OpId> distinctProducers(const PlanOp& op) {
    std::vector<OpId> producers;
    producers.reserve(op.inputs.size());
    for (const auto& input : op.inputs) {
        if (input.valid() && !std::ranges::contains(producers, input.op))
            producers.push_back(input.op);
    }
    return producers;
}

/**
 * @brief A compiled, immutable render plan.
 *
 * Ops are stored in dependency order: every input references an op at a lower
 * index. That makes the reference executor a straight walk of the vector, and
 * lets the parallel executor's scheduling constants be baked here at compile
 * time rather than rebuilt on the audio thread every block.
 */
/// Where the MIDI leaving one device or rack can be read, for its MIDI dot (#3798).
struct MidiOutPoint {
    OpKey key;     ///< Role ChainMidiOut, at the device or rack.
    OpKey source;  ///< The op whose output it is; by key, so passes that renumber ops keep it.
    int port = 0;
    OpKey site;  ///< Its track, and the rack chain it sits in, if any.
};

struct RenderPlan {
    static constexpr int kVersion = 1;

    int version = kVersion;
    std::vector<PlanOp> ops;

    /// Ops that drive hardware; the block is finished when these have run.
    std::vector<OpId> outputOps;

    std::vector<MidiOutPoint> midiOutPoints;

    // --- Scheduling constants, baked by bakeScheduling() ---

    /// Per op: how many distinct producer ops it waits on. The executor memcpys
    /// this into its live countdown array per block instead of walking the graph.
    std::vector<std::uint16_t> dependencyCounts;

    /// Reversed edges in CSR form: consumers of op i are
    /// consumerEdges[consumerOffsets[i] .. consumerOffsets[i + 1]).
    std::vector<int> consumerOffsets;
    std::vector<OpId> consumerEdges;

    /// Ops with no dependencies, seeded into the ready queue at block start.
    std::vector<OpId> initialReadyOps;

    /// Model configurations the compiler could not express, in compile order.
    /// Never a silent drop: anything the plan does not implement says so here.
    std::vector<std::string> diagnostics;
};

/**
 * @brief Fixed number of input slots for an op kind, or -1 when variadic.
 *
 * Device slots are [audio, MIDI, sidechain audio].
 */
int arityOf(OpKind kind);

/** The scheduling constants a plan's topology implies. */
struct PlanScheduling {
    std::vector<std::uint16_t> dependencyCounts;
    std::vector<int> consumerOffsets;
    std::vector<OpId> consumerEdges;
    std::vector<OpId> initialReadyOps;
};

/**
 * @brief Work out the scheduling constants for @p plan, without writing them.
 *
 * A pure function of the ops and their inputs, which is what lets the executor
 * check a plan's constants rather than take them on trust.
 */
PlanScheduling scheduleOf(const RenderPlan& plan);

/** Fill in dependencyCounts, consumer edges and initialReadyOps. */
void bakeScheduling(RenderPlan& plan);

/**
 * @brief Whether a plan's baked constants are the ones its topology implies.
 *
 * Not a size check. The parallel executor's whole safety story is that the
 * schedule it copies in every block came from the compiler, and every way of
 * being wrong here is expensive: a count too high or a seed op missing leaves
 * ops nobody will ever release, so the block never finishes and the callback
 * spins for ever; a count too low releases an op while its producers are still
 * writing, which is a race on a shared buffer; an offset or an edge out of
 * range walks off the end of an array. None of it is visible to validatePlan,
 * which reads the topology, and none of it is in the fingerprint, which is
 * computed from the topology too.
 *
 * So the constants are recomputed and compared. It runs off the audio thread,
 * once per prepare, and it is the same linear pass that produced them.
 */
bool carriesSchedule(const RenderPlan& plan);

/**
 * @brief Structural identity of a plan, over its ops, keys and edges.
 *
 * Anything resolved against a plan and published separately from it (values,
 * snapshots) carries this so the audio thread can tell that the two belong
 * together. Op count is not identity: a structural edit can replace or reorder
 * ops and keep the count, and a stale table applied by index would then put one
 * op's gain or mute on another. Two plans that compile to the same structure
 * hash the same, which is correct: values resolved for either one fit both.
 */
std::uint64_t planFingerprint(const RenderPlan& plan);

/**
 * @brief Structural checks over a compiled plan.
 *
 * Returns one message per violation, empty when the plan is well formed.
 * Checks dependency ordering, input arity, port existence and signal-kind
 * agreement between producer and consumer.
 *
 * It also enforces the differ's two preconditions, which are cheap here and
 * expensive anywhere else: OpKey uniqueness, because the differ hash-joins on
 * the key and a collision carries one op's state into another rather than
 * failing; and liveness provenance in both directions, because an over-tagged
 * Live op is silently correct while quietly shrinking what the anticipative
 * executor may precompute.
 *
 * Delays get the same treatment: one edge each, no stacking, and a key that
 * names the slot they fill. Latency resolution reads a delay's count off the op
 * it feeds, which is only well defined while that holds.
 */
std::vector<std::string> validatePlan(const RenderPlan& plan);

const char* toString(OpKind kind);
const char* toString(OpRole role);
const char* toString(SignalKind kind);
const char* toString(LivenessDomain domain);

/** Canonical device identity text, e.g. "D7", "PostFx/D7". */
std::string toString(const DeviceKey& key);
std::ostream& operator<<(std::ostream& out, const DeviceKey& key);

/** Canonical key text, e.g. "T1/R4/C5/D7:deviceProcess" or "T1/PF/D7:deviceProcess". */
std::string toString(const OpKey& key);

}  // namespace magda::engine
