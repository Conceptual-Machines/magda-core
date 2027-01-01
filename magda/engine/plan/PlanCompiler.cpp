// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "plan/PlanCompiler.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/ChainRoutingModel.hpp"
#include "core/ChainWalk.hpp"
#include "core/DrumGridPads.hpp"
#include "core/ModulatorType.hpp"
#include "core/RackChannels.hpp"
#include "core/RackInfo.hpp"
#include "core/TrackChain.hpp"
#include "core/TrackInfo.hpp"
#include "param/ModSources.hpp"
#include "param/ParamKey.hpp"
#include "plan/RackNesting.hpp"
#include "plan/TrackRouting.hpp"

namespace magda::engine {
namespace {

/// The audio + MIDI pair flowing through a chain at one point.
struct ChainSignal {
    PortRef audio;
    PortRef midi;
};

/// Where a chain element lives, for op keys. Device ids are unique within one
/// section, not across the three independently allocated section id spaces, so
/// the section travels with the innermost rack and chain.
struct ChainSite {
    TrackId trackId = INVALID_TRACK_ID;
    RackId rackId = INVALID_RACK_ID;
    ChainId chainId = INVALID_CHAIN_ID;
    ChainSegment segment = ChainSegment::Fx;
};

/// Whether anything the compiler will actually emit consumes MIDI. Walks only
/// the live elements, so a bypassed instrument does not keep the track's MIDI
/// source ops in the plan with nothing to read them, and neither does anything
/// under a rack instance emitRack will pass the signal through.
bool elementsConsumeMidi(const std::vector<ChainElement>& elements, RackNesting& nesting) {
    return std::ranges::any_of(elements, [&](const ChainElement& element) {
        if (isDevice(element)) {
            const auto& device = getDevice(element);
            return !device.bypassed && device.consumesMidi();
        }
        if (isRack(element)) {
            const auto& rack = getRack(element);
            if (rack.bypassed || nesting.encloses(rack.id))
                return false;

            const RackNesting::Scope scope{nesting, rack.id};
            return std::ranges::any_of(rack.chains, [&](const ChainInfo& chain) {
                return chain.isActive() && elementsConsumeMidi(chain.elements, nesting);
            });
        }
        return false;
    });
}

/// Whether a rack produces the track's sound rather than processing it, which
/// is what puts the trigger tap after it rather than in front of it.
///
/// Only what will be emitted counts: a bypassed nested rack and one that
/// contains itself are both passed through, and neither makes a sound for the
/// tap to sit behind.
bool rackHasInstrument(const RackInfo& rack, RackNesting& nesting) {
    if (nesting.encloses(rack.id))
        return false;

    const RackNesting::Scope scope{nesting, rack.id};
    return std::ranges::any_of(rack.chains, [&](const ChainInfo& chain) {
        if (!chain.isActive())
            return false;
        return std::ranges::any_of(chain.elements, [&](const ChainElement& element) {
            if (isDevice(element)) {
                const auto& device = getDevice(element);
                return !device.bypassed && device.isInstrument;
            }
            if (isRack(element)) {
                const auto& nested = getRack(element);
                return !nested.bypassed && rackHasInstrument(nested, nesting);
            }
            return false;
        });
    });
}

bool sectionConsumesMidi(const std::vector<PostFxChainElement>& section) {
    return std::ranges::any_of(section, [](const PostFxChainElement& element) {
        return !element.device.bypassed && element.device.consumesMidi();
    });
}

/// Tracks whose signal a device in `elements` reads as a sidechain input.
/// `type` narrows the search to audio or MIDI sidechains; nullopt takes both.
///
/// Only devices the compiler will actually emit are walked. A sidechain on a
/// bypassed device is not a dependency, and treating it as one can invent a
/// cycle that costs a real connection when the cycle breaker resolves it.
void collectSidechainSources(const std::vector<ChainElement>& elements,
                             std::optional<SidechainConfig::Type> type, std::set<TrackId>& out,
                             RackNesting& nesting) {
    const auto collect = [&](const SidechainConfig& sidechain) {
        if (sidechain.isActive() && (!type.has_value() || sidechain.type == *type))
            out.insert(sidechain.sourceTrackId);
    };

    for (const auto& element : elements) {
        if (isDevice(element)) {
            const auto& device = getDevice(element);
            if (!device.bypassed)
                collect(device.sidechain);
        } else if (isRack(element)) {
            const auto& rack = getRack(element);
            // An instance that is passed through connects no sidechain, and
            // counting one orders this track behind a source it never reads -
            // which the cycle breaker pays for with a real connection.
            if (rack.bypassed || nesting.encloses(rack.id))
                continue;

            const RackNesting::Scope scope{nesting, rack.id};
            for (const auto& chain : rack.chains)
                if (chain.isActive())
                    collectSidechainSources(chain.elements, type, out, nesting);
        }
    }
}

void collectSidechainSources(const std::vector<PostFxChainElement>& section,
                             std::optional<SidechainConfig::Type> type, std::set<TrackId>& out) {
    for (const auto& element : section)
        if (!element.device.bypassed && element.device.sidechain.isActive() &&
            (!type.has_value() || element.device.sidechain.type == *type))
            out.insert(element.device.sidechain.sourceTrackId);
}

void collectSidechainSources(const TrackInfo& track, std::optional<SidechainConfig::Type> type,
                             std::set<TrackId>& out) {
    // Chain power gates the insert chain; the flat sections sit outside it.
    // This walks exactly what emitTrack emits, which is the point: emission
    // resolves a sidechain on any device in any section, so collection has to
    // reach every section too or the two can silently drift apart.
    if (track.chain.enabled) {
        RackNesting nesting;
        collectSidechainSources(track.chain.fxChainElements, type, out, nesting);
    }

    collectSidechainSources(track.chain.postFxChainElements, type, out);
    collectSidechainSources(track.chain.mixerAnalysisElements, type, out);
}

class Compiler {
  public:
    Compiler(const std::vector<TrackInfo>& tracks, const TrackInfo& master,
             const CompileOptions& options)
        : tracks_(tracks), master_(master), options_(options) {}

    RenderPlan run();

  private:
    /// @p op, live when @p track plays session clips, sends MIDI to hardware or is an
    /// instrument being played (CompileOptions).
    OpId playedLive(const TrackInfo& track, OpId op) {
        if (options_.sessionTracks.contains(track.id) ||
            (options_.playedInstruments &&
             (sendsMidiOut(track) ||
              (chainConsumesMidi(track) && options_.playedInstruments->contains(track.id))))) {
            auto& planOp = plan_.ops[static_cast<std::size_t>(op)];
            planOp.liveness = LivenessDomain::Live;
            planOp.liveByPlayback = true;
        }
        return op;
    }

    /// Whether @p track, reading MIDI or not, gets a live MIDI input (CompileOptions).
    bool hearsLiveMidi(const TrackInfo& track, bool readsMidi) const {
        return !options_.playedInstruments || !readsMidi || sendsMidiOut(track) ||
               options_.playedInstruments->contains(track.id);
    }

    OpId addOp(OpKind kind, const OpKey& key, std::vector<PortRef> inputs,
               std::vector<PortDesc> outputs);
    void diagnose(std::string message);

    /// Neither switched off nor held off by a device this build does not have (#3101).
    bool renders(const TrackInfo& track) const {
        return track.enabled && !options_.tracksMissingDevices.contains(track.id);
    }

    const TrackInfo* findTrack(TrackId id) const;

    /// The top-level FX device @p deviceId on @p trackId, which is where a
    /// multi-out instrument sits and the only place a MultiOutTrackLink can
    /// name: the link carries no section, and TrackManager::getDevice resolves
    /// it against the track's own chain rather than inside its racks.
    const DeviceInfo* findMultiOutSource(TrackId trackId, DeviceId deviceId) const;

    /// Whether @p link will actually carry signal to @p reader, which is what
    /// ordering has to agree with. Everything emission checks is checked here:
    /// the link resolved to a pair of a real multi-out device and this reader
    /// won it, the source track's insert chain is running, and the instrument
    /// is not bypassed.
    bool multiOutPairIsConnected(const MultiOutTrackLink& link, TrackId reader) const;
    TrackId resolveSendDestination(const SendInfo& send) const;
    std::vector<const TrackInfo*> computeTrackOrder();

    /// Whether the track has clips and inputs of its own. Aux, Group, MultiOut
    /// and Master tracks only pass on what reaches them from elsewhere.
    bool carriesClips(const TrackInfo& track) const;

    /**
     * @brief The routing each input field resolves to.
     *
     * Resolved whether or not the track is monitoring, so the switch never
     * decides what exists: it lands on the gate an input from another track
     * arrives through, or on the live routing snapshot for a MIDI device, and
     * flipping it publishes values (#2612). A route from another track is still
     * an ordering dependency as well as a connection, and one that closes a
     * cycle is cut and carried instead (see carriedRoutes_).
     */
    TrackRoute audioInputRoute(const TrackInfo& track) const;
    TrackRoute midiInputRoute(const TrackInfo& track) const;
    /// The track @p track's MIDI Out sends to, if it names one (#2209).
    TrackRoute midiOutputRoute(const TrackInfo& track) const;
    /// Whether @p sender's MIDI Out reaches @p receiver, not refused as a loop.
    bool sendsMidiOutTo(TrackId sender, TrackId receiver) const;

    /**
     * @brief The op the live audio input reaches @p trackId's chain through.
     *
     * Where the monitor switch lands: silent while the track is not listening,
     * so flipping it publishes values and rebuilds nothing (#2612).
     */
    PortRef emitLiveInputGate(TrackId trackId, PortRef source);

    /**
     * @brief One input route the ordering pass could not give an edge to.
     *
     * The record, not the two ops: everything the carry needs to be emitted,
     * paired and identified is decided once here and lowered into a
     * FeedbackSend and a FeedbackReturn, rather than inferred later from key
     * fields at each site that touches one.
     */
    struct CarriedRoute {
        TrackId destination = INVALID_TRACK_ID;  ///< the track that reads it
        TrackId source = INVALID_TRACK_ID;       ///< the track it reads
        PortRef returnPort;                      ///< what the destination reads, once emitted
        OpId sendOp = INVALID_OP_ID;             ///< what fills the carry, once emitted
    };

    /// The same switch on a route from another track. @p signal is 0 for audio
    /// and 1 for MIDI, which is also what tells the two gates apart.
    PortRef emitInputRouteGate(TrackId trackId, int signal, PortRef source);

    /// The read half of a cut route: what the send left last block.
    PortRef emitFeedbackReturn(CarriedRoute& carried);

    /// The write half of every cut route, emitted once every track has.
    void emitFeedbackSends();

    /// Settle the liveness a carry passes on, once both halves exist.
    void settleCarryLiveness();

    /// The track this track's audio output feeds; the master by default.
    static TrackId resolveAudioDestination(const TrackInfo& track);

    void emitTrack(const TrackInfo& track);

    /// The track's chain, fader, sends, meter and mute, from @p signal on.
    /// Returns what leaves the mute.
    PortRef emitStrip(const TrackInfo& track, ChainSignal signal);

    /// Send @p out where @p track's output routing names.
    void routeOutput(const TrackInfo& track, PortRef out);

    /// The master path and each audition source, aligned, into the select and its meter.
    PortRef emitOutputSelect(PortRef master);
    /// The master's output stages (#3831), heard and never captured.
    PortRef emitOutputStages(const TrackInfo& master, PortRef out);
    HardwareOutputRoute masterHardwareOutput(const TrackInfo& master);

    /// The Pad track that is pad @p padId's channel on grid @p gridId, or null.
    const TrackInfo* padChannelFor(DeviceId gridId, ChainId padId) const;

    /// The track's live MIDI input op, whether it is routed to a device or
    /// only auditioned. One per track either way, since the store keys inputs
    /// by TrackId.
    PortRef emitLiveMidiInput(TrackId trackId);

    /// One op per track any modifier listens to, after every track has been
    /// emitted so that every tap exists to read.
    void emitModulationTaps();
    static std::bitset<128> switchKeysOf(const TrackInfo& track);
    PortRef takeSwitchKeys(const TrackInfo& track, PortRef midi);

    ChainSignal emitElements(const std::vector<ChainElement>& elements, const ChainSite& site,
                             ChainSignal signal);
    ChainSignal emitDevice(const DeviceInfo& device, const ChainSite& site, ChainSignal signal);
    ChainSignal emitInsert(const DeviceInfo& device, const ChainSite& site, ChainSignal signal);
    ChainSignal emitRack(const RackInfo& rack, const ChainSite& site, ChainSignal signal);
    /// Notes where the MIDI leaving @p rackId's @p deviceId, or the rack itself, can be read.
    void addMidiOutPoint(const ChainSite& site, RackId rackId, DeviceId deviceId, PortRef midi);
    OpId emitBandSplit(const RackInfo& rack, const ChainSite& site, PortRef input);
    /// The chain's notes through its delay, where it has one or something reaches it.
    PortRef emitNoteDelay(const ChainInfo& chain, const ChainSite& site, PortRef midi);
    /// The gate that fades chain @p index out as its rack's split says so on @p hits.
    PortRef emitChainCut(const ChainSite& site, PortRef audio, PortRef hits, int index);
    void collectNoteDelayTargets(const TrackInfo& track);
    ChainSignal emitPadRack(const DeviceInfo& device, const ChainSite& site, ChainSignal signal);

    /// Delta solo: @p wet minus @p dry, which is what the device or rack the
    /// key names added to the signal. Both sides go through alignInputs, so
    /// the dry edge meets the wet one through the same PDC delay every other
    /// fan-in uses rather than through a second latency concept. What that
    /// delay resolves to is the whole distance the wet path travelled, the
    /// processing's own latency included.
    ///
    /// Emitted whether or not anything is soloing its delta, because the delay
    /// on the dry edge is a delay line and a delay line is history. One that
    /// came into being at the moment the button was pressed would hand back
    /// silence for its whole length, so a device with any real latency would
    /// leak its wet signal for that long and then step. The current engine
    /// keeps the same line running for the same reason: PluginNode builds it
    /// from the plugin's latency alone and writes into it every block, and only
    /// the read is conditional. So the subtraction is what the model decides,
    /// and it decides it in the value layer (OpValue::subtractsDry) where a
    /// toggle costs no recompile at all.
    PortRef emitDelta(const OpKey& key, PortRef wet, PortRef dry);

    /// The same thing around a rack instance. Two call sites, because a rack
    /// with no chains still has an output of its own to measure: its fader is
    /// applied on the wet path whether or not there are chains under it.
    PortRef emitRackDelta(const ChainSite& site, RackId rackId, PortRef wet, PortRef dry);
    PortRef emitRackMeter(const ChainSite& site, RackId rackId, PortRef source);

    /// Sums `sources` into one audio port, always through an op so the op's
    /// identity survives sources appearing and disappearing.
    PortRef emitMix(const OpKey& key, const std::vector<PortRef>& sources);

    /// Puts a Delay op on each connected input of an op that has more than one,
    /// so latency compensation has somewhere to land. @p key and @p kind are
    /// the consuming op's, which is what the delays are keyed to.
    std::vector<PortRef> alignInputs(const OpKey& key, OpKind kind, std::vector<PortRef> inputs);

    const std::vector<TrackInfo>& tracks_;
    const TrackInfo& master_;
    CompileOptions options_;

    RenderPlan plan_;
    /// Post-fader, pre-mute output of each emitted track. This is where audio
    /// sidechains tap, matching where the current engine inserts the sidechain
    /// send: after the plugin list (the fader included) and before the muting
    /// node, so a muted source still feeds the compressor keying off it.
    std::map<TrackId, PortRef> trackSidechainTap_;
    /**
     * @brief Where an audio trigger keys off each emitted track.
     *
     * Not the sidechain tap, and the difference is the whole of what a source
     * fader does. The trigger tap sits at the front of the chain, or
     * immediately after the instrument that makes the sound, so a hit is
     * detected on what the track played; the follower tap sits at the far end,
     * post-FX and post-fader, so a follower tracks what the track sends. Riding
     * the source fader therefore moves a follower and leaves the triggers
     * alone, and a plan reading one point for both would lose that.
     */
    std::map<TrackId, PortRef> trackTriggerTap_;

    /// The fader's input: the processed track before its fader moves it.
    std::map<TrackId, PortRef> trackPostFxTap_;

    const std::map<TrackId, PortRef>& tapsAt(ModTapPoint point) const {
        switch (point) {
            case ModTapPoint::PreFx:
                return trackTriggerTap_;
            case ModTapPoint::PostFx:
                return trackPostFxTap_;
            case ModTapPoint::PostFader:
                break;
        }
        return trackSidechainTap_;
    }

    /// The rack instances open around the point emission has reached. The model
    /// is a tree of owned values, so the loop is in the ids rather than the
    /// pointers, and an id is only a repeat relative to what it sits inside.
    RackNesting nesting_;

    /// The track whose trigger tap is still being looked for, and whether the
    /// instrument that ends the search has gone by. Top level only: the search
    /// is over the track's own element list.
    TrackId triggerTapTrack_ = INVALID_TRACK_ID;
    bool triggerTapFound_ = false;
    /// Post-mute output: what the track's destination and any track taking this
    /// track as its audio input actually receive.
    std::map<TrackId, PortRef> trackRoutedOutput_;
    /// What each audition track puts out, waiting for the master's output select (#3081).
    std::map<TrackId, PortRef> auditionOutputs_;
    /// Chain-head MIDI of each emitted track: MIDI sidechains and internal MIDI
    /// routes read it, which is the source track's incoming MIDI rather than
    /// whatever its own chain made of it.
    std::map<TrackId, PortRef> trackMidiInput_;
    /// The MIDI a note-triggered modifier hears (#3305): what reaches the track's
    /// instrument, after any MIDI device in front of it, or what the chain ends
    /// with when it has none.
    std::map<TrackId, PortRef> trackNoteTap_;
    /// Signals waiting to be summed into a track that has not been emitted yet:
    /// child track outputs, incoming send taps and multi-out pairs.
    std::map<TrackId, std::vector<PortRef>> pendingInputs_;
    /// Which MultiOut track reads each output pair of each multi-out instrument,
    /// collected before emission because the device has to declare its ports in
    /// one go and only the tracks know which pairs anyone reads. Keyed on the
    /// device's own track and id: a link names no section, and a multi-out
    /// instrument is an FX-section device, which is the one space those ids can
    /// come from.
    std::map<std::pair<TrackId, DeviceId>, std::map<int, TrackId>> multiOutTargets_;
    /// Each pad's channel, by grid and pad. A channel is emitted inside its
    /// grid rather than in the track order (#3010).
    std::map<std::pair<DeviceId, ChainId>, const TrackInfo*> padChannels_;
    /// Tracks whose MIDI another track reads, through a MIDI sidechain or an
    /// internal MIDI route. Their MIDI clips have to be compiled even when
    /// their own chain has nothing that consumes MIDI.
    std::set<TrackId> midiSourceTracks_;

    /// Audio routes on a cycle, by the track that reads them. What the
    /// destination hears is the source's previous block.
    std::map<TrackId, CarriedRoute> carriedRoutes_;

    /// Tracks whose MIDI input route lies on a cycle. Reported where the cycle
    /// is found and left unconnected: see the ordering pass for why.
    std::set<TrackId> refusedMidiRoutes_;

    /// The tracks whose MIDI Out names each track, by destination (#2209). Any
    /// number may send to one, so a loop is refused per sender.
    std::map<TrackId, std::vector<TrackId>> midiOutSenders_;
    std::set<std::pair<TrackId, TrackId>> refusedMidiOutRoutes_;

    /// Settle one input route that lies on a cycle: carry it when it is audio,
    /// refuse it when it is MIDI.
    void resolveCyclicRoute(std::size_t destination, std::size_t source, int signal);

    /// Every point a modifier somewhere in the project reads (ModSources.hpp),
    /// and every track one of them reads for notes. One op each at the end.
    std::set<ModTap> modulationTaps_;
    std::set<TrackId> noteSourceTracks_;

    /// Chain note delays a link or a lane reaches, as ChainNoteDelay keys.
    std::set<ParamKey> noteDelayTargets_;
    /// A delayed chain's notes, which the modifiers inside it hear instead of the track's.
    std::vector<std::pair<OpKey, PortRef>> chainNoteTaps_;
    /// What each track with switch keys is sent before they are taken out (#3922).
    std::vector<std::pair<OpKey, PortRef>> switchKeyTaps_;
};

OpId Compiler::addOp(OpKind kind, const OpKey& key, std::vector<PortRef> inputs,
                     std::vector<PortDesc> outputs) {
    PlanOp op;
    op.kind = kind;
    op.key = key;
    op.inputs = std::move(inputs);
    op.outputs = std::move(outputs);

    // Liveness flows downstream: an op is live if it reads anything live. Live
    // sources set their own domain at the call site.
    op.liveness = LivenessDomain::Deterministic;
    for (const auto& input : op.inputs) {
        if (input.valid() &&
            plan_.ops[static_cast<std::size_t>(input.op)].liveness == LivenessDomain::Live) {
            op.liveness = LivenessDomain::Live;
            break;
        }
    }

    plan_.ops.push_back(std::move(op));
    return static_cast<OpId>(plan_.ops.size()) - 1;
}

void Compiler::diagnose(std::string message) {
    plan_.diagnostics.push_back(std::move(message));
}

const TrackInfo* Compiler::findTrack(TrackId id) const {
    if (id == master_.id)
        return &master_;
    const auto found =
        std::ranges::find_if(tracks_, [id](const TrackInfo& track) { return track.id == id; });
    return found == tracks_.end() ? nullptr : &*found;
}

const DeviceInfo* Compiler::findMultiOutSource(TrackId trackId, DeviceId deviceId) const {
    const auto* track = findTrack(trackId);
    if (track == nullptr)
        return nullptr;

    for (const auto& element : track->chain.fxChainElements)
        if (isDevice(element) && getDevice(element).id == deviceId)
            return &getDevice(element);
    return nullptr;
}

bool Compiler::multiOutPairIsConnected(const MultiOutTrackLink& link, TrackId reader) const {
    const auto targets = multiOutTargets_.find({link.sourceTrackId, link.sourceDeviceId});
    if (targets == multiOutTargets_.end())
        return false;

    // Not just that the pair was claimed, but that this reader is the one that
    // claimed it: a second track on the same pair is reported and carries
    // nothing, so it has no dependency either.
    const auto pair = targets->second.find(link.outputPairIndex);
    if (pair == targets->second.end() || pair->second != reader)
        return false;

    const auto* source = findTrack(link.sourceTrackId);
    const auto* device = findMultiOutSource(link.sourceTrackId, link.sourceDeviceId);
    return source != nullptr && renders(*source) && source->chain.enabled && device != nullptr &&
           !device->bypassed;
}

bool Compiler::carriesClips(const TrackInfo& track) const {
    return track.id != master_.id && track.type != TrackType::Aux &&
           track.type != TrackType::Group && track.type != TrackType::MultiOut &&
           track.type != TrackType::Pad;
}

const TrackInfo* Compiler::padChannelFor(DeviceId gridId, ChainId padId) const {
    const auto found = padChannels_.find({gridId, padId});
    return found == padChannels_.end() ? nullptr : found->second;
}

TrackRoute Compiler::audioInputRoute(const TrackInfo& track) const {
    if (!carriesClips(track) || track.audioInputDevice.isEmpty())
        return {RouteKind::None, INVALID_TRACK_ID};
    return parseTrackRoute(track.audioInputDevice);
}

TrackRoute Compiler::midiInputRoute(const TrackInfo& track) const {
    if (!carriesClips(track) || track.midiInputDevice.isEmpty())
        return {RouteKind::None, INVALID_TRACK_ID};
    return parseTrackRoute(track.midiInputDevice);
}

TrackRoute Compiler::midiOutputRoute(const TrackInfo& track) const {
    if (!carriesClips(track) || !track.midiOutputDevice.startsWith("track:"))
        return {RouteKind::None, INVALID_TRACK_ID};
    return parseTrackRoute(track.midiOutputDevice);
}

bool Compiler::sendsMidiOutTo(TrackId sender, TrackId receiver) const {
    const auto senders = midiOutSenders_.find(receiver);
    return senders != midiOutSenders_.end() && std::ranges::contains(senders->second, sender) &&
           !refusedMidiOutRoutes_.contains({receiver, sender});
}

TrackId Compiler::resolveAudioDestination(const TrackInfo& track) {
    const auto route = parseTrackRoute(track.audioOutputDevice);
    if (route.namesTrack())
        return route.trackId;
    if (route.kind == RouteKind::Malformed || track.audioOutputDevice.isEmpty() ||
        track.audioOutputDevice == "master") {
        return MASTER_TRACK_ID;
    }
    return INVALID_TRACK_ID;
}

TrackId Compiler::resolveSendDestination(const SendInfo& send) const {
    if (send.destTrackId != INVALID_TRACK_ID)
        return send.destTrackId;

    // Older projects stored the aux bus index only.
    const auto found = std::ranges::find_if(tracks_, [&send](const TrackInfo& track) {
        return track.auxBusIndex >= 0 && track.auxBusIndex == send.busIndex;
    });
    return found == tracks_.end() ? INVALID_TRACK_ID : found->id;
}

void Compiler::resolveCyclicRoute(std::size_t destination, std::size_t source, int signal) {
    const auto destId = tracks_[destination].id;
    const auto sourceId = tracks_[source].id;

    // Audio is carried and MIDI is refused. A block of delay renders an audio
    // loop because whatever gain is in the loop scales what goes round, so it
    // dies away. A note has no gain: every event that came back would be sent
    // round again, and the carry would grow for as long as the transport ran.
    if (signal == 0) {
        carriedRoutes_[destId] = {destId, sourceId, PortRef{}};
        return;
    }

    if (signal == 2) {
        refusedMidiOutRoutes_.insert({destId, sourceId});
        diagnose("track " + std::to_string(sourceId) + ": MIDI Out to track " +
                 std::to_string(destId) +
                 (destination == source ? " is the track itself" : " is upstream of it") +
                 ", and a MIDI loop repeats every note it carries, so it is not connected");
        return;
    }

    refusedMidiRoutes_.insert(destId);
    diagnose("track " + std::to_string(destId) + ": MIDI input track " + std::to_string(sourceId) +
             (destination == source ? " is the track itself" : " is downstream of it") +
             ", and a MIDI loop repeats every note it carries, so the input is not connected");
}

std::vector<const TrackInfo*> Compiler::computeTrackOrder() {
    const auto numTracks = tracks_.size();
    std::map<TrackId, std::size_t> indexById;
    for (std::size_t i = 0; i < numTracks; ++i)
        indexById[tracks_[i].id] = i;

    // The chord track is a monitor lane: it sounds while somebody is listening
    // and never reaches a file (CompileOptions::monitorTracks, #2446).
    std::vector<bool> skipped(numTracks, false);
    for (std::size_t i = 0; i < numTracks; ++i)
        skipped[i] = !tracks_[i].carriesSignal() ||
                     (!options_.monitorTracks && tracks_[i].type == TrackType::Chord);

    // One ordering constraint. Held as a list rather than adjacency because a
    // cycle is resolved by withdrawing a particular edge, and an edge has to be
    // findable, classifiable and removable to be withdrawn.
    struct Edge {
        std::size_t from = 0;  ///< compiles first
        std::size_t to = 0;
        int routeSignal = -1;  ///< -1 not a route, 0 audio, 1 MIDI input, 2 MIDI Out
        bool active = true;
    };
    std::vector<Edge> edges;

    // A pad channel compiles inside its grid's track, so every edge it has is
    // that track's.
    std::vector<std::size_t> compiledIn(numTracks);
    for (std::size_t i = 0; i < numTracks; ++i) {
        compiledIn[i] = i;
        const auto& track = tracks_[i];
        if (track.padLink && padChannelFor(track.padLink->gridId, track.padLink->padId) == &track)
            if (const auto grid = indexById.find(track.parentId); grid != indexById.end())
                compiledIn[i] = grid->second;
    }

    const auto addEdge = [&](std::size_t from, std::size_t to, int routeSignal = -1) {
        from = compiledIn[from];
        to = compiledIn[to];
        if (from == to || skipped[from] || skipped[to])
            return;
        edges.push_back({from, to, routeSignal, true});
    };
    const auto indexOf = [&](TrackId id) -> long {
        const auto it = indexById.find(id);
        return it == indexById.end() ? -1 : static_cast<long>(it->second);
    };

    for (std::size_t i = 0; i < numTracks; ++i) {
        const auto& track = tracks_[i];
        if (skipped[i])
            continue;

        // A track's audio has to exist before whatever sums it.
        if (const auto destination = indexOf(resolveAudioDestination(track)); destination >= 0)
            addEdge(i, static_cast<std::size_t>(destination));

        for (const auto& send : track.sends)
            if (send.enabled)
                if (const auto destination = indexOf(resolveSendDestination(send));
                    destination >= 0)
                    addEdge(i, static_cast<std::size_t>(destination));

        // Sidechains, internal input routes and multi-out pairs read another
        // track, so that track comes first. Every edge here has to correspond
        // to a connection emission will actually make, which is why the
        // multi-out edge asks the same question emission does rather than
        // reading the link's numbers. An edge for a pair nothing will carry can
        // invent a cycle, and resolving a cycle costs a connection: a real one
        // would go so that an imaginary one could have its ordering.
        std::set<TrackId> upstream;
        collectSidechainSources(track, std::nullopt, upstream);
        if (track.multiOutLink && multiOutPairIsConnected(*track.multiOutLink, track.id))
            upstream.insert(track.multiOutLink->sourceTrackId);

        // An input route is an edge like the rest, marked as one because it is
        // the only kind a cycle may withdraw. It is kept out of the set above so
        // that withdrawing it cannot take a sidechain from the same track with
        // it.
        const auto addRouteEdge = [&](const TrackRoute& route, int signal) {
            if (!route.namesTrack())
                return;
            const auto source = indexOf(route.trackId);
            if (source < 0 || skipped[static_cast<std::size_t>(source)])
                return;

            // A track routed from itself is a loop of one, which no ordering can
            // satisfy, so it is settled here rather than found as a component.
            if (compiledIn[static_cast<std::size_t>(source)] == compiledIn[i]) {
                resolveCyclicRoute(i, i, signal);
                return;
            }

            addEdge(static_cast<std::size_t>(source), i, signal);
        };
        addRouteEdge(audioInputRoute(track), 0);
        addRouteEdge(midiInputRoute(track), 1);
        if (const auto senders = midiOutSenders_.find(track.id); senders != midiOutSenders_.end())
            for (const auto sender : senders->second)
                addRouteEdge({RouteKind::Track, sender}, 2);

        // Deliberately not the modulation sources. A modifier listening to
        // another track needs that track's tap to exist, and it does: the taps
        // are emitted after every track, so they see every tap point whatever
        // order the tracks went in. What a modulation feed does not need is to
        // come first, because nothing in the block reads it in the block that
        // produced it. The audio side is one block behind by construction
        // (ModFollower.hpp), and the MIDI side is read from the prefix, which
        // runs before the graph rather than inside it.
        //
        // Making it an ordering edge costs real routing. A track routed into
        // the very track its own modifiers listen to is an ordinary project and
        // a cycle here, and a cycle costs an edge: the audio edge would go so
        // that a modulation feed which did not need ordering could have it.
        for (const auto sourceId : upstream)
            if (const auto source = indexOf(sourceId); source >= 0)
                addEdge(static_cast<std::size_t>(source), i);
    }

    // Strongly connected components of the active graph. Every cycle lies
    // wholly inside one, and nothing else does: that is what separates a track
    // on a cycle from one merely waiting behind it, which is the distinction a
    // stalled topological sort cannot make (Tarjan, iterative to keep a deep
    // project off the C++ stack).
    const auto componentsOf = [&] {
        std::vector<int> component(numTracks, -1);
        std::vector<int> index(numTracks, -1);
        std::vector<int> lowlink(numTracks, 0);
        std::vector<bool> onStack(numTracks, false);
        std::vector<std::size_t> stack;
        std::vector<std::vector<std::size_t>> adjacency(numTracks);

        for (const auto& edge : edges)
            if (edge.active)
                adjacency[edge.from].push_back(edge.to);

        int nextIndex = 0;
        int nextComponent = 0;

        for (std::size_t root = 0; root < numTracks; ++root) {
            if (skipped[root] || index[root] >= 0)
                continue;

            // Each frame is a node and how far its successors have been walked.
            std::vector<std::pair<std::size_t, std::size_t>> frames{{root, 0}};
            index[root] = lowlink[root] = nextIndex++;
            stack.push_back(root);
            onStack[root] = true;

            while (!frames.empty()) {
                auto& [node, cursor] = frames.back();
                if (cursor < adjacency[node].size()) {
                    const auto next = adjacency[node][cursor++];
                    if (index[next] < 0) {
                        index[next] = lowlink[next] = nextIndex++;
                        stack.push_back(next);
                        onStack[next] = true;
                        frames.emplace_back(next, 0);
                    } else if (onStack[next]) {
                        lowlink[node] = std::min(lowlink[node], index[next]);
                    }
                    continue;
                }

                if (lowlink[node] == index[node]) {
                    while (true) {
                        const auto member = stack.back();
                        stack.pop_back();
                        onStack[member] = false;
                        component[member] = nextComponent;
                        if (member == node)
                            break;
                    }
                    ++nextComponent;
                }

                const auto finished = node;
                frames.pop_back();
                if (!frames.empty())
                    lowlink[frames.back().first] =
                        std::min(lowlink[frames.back().first], lowlink[finished]);
            }
        }

        return component;
    };

    // Resolve one edge inside each cyclic component until none is left. An
    // audio route is carried, a MIDI route is refused, and a component made of
    // nothing but sends, outputs and sidechains has nowhere to put a block of
    // delay, so a connection is lost and said so.
    //
    // Recomputed after every resolution: a component may hold more than one
    // cycle, and withdrawing an edge from one says nothing about the rest.
    while (true) {
        const auto component = componentsOf();
        std::vector<int> size(numTracks, 0);
        for (std::size_t i = 0; i < numTracks; ++i)
            if (!skipped[i])
                ++size[static_cast<std::size_t>(component[i])];

        Edge* audio = nullptr;
        Edge* midi = nullptr;
        Edge* any = nullptr;
        for (auto& edge : edges) {
            if (!edge.active || component[edge.from] != component[edge.to] ||
                size[static_cast<std::size_t>(component[edge.from])] < 2)
                continue;

            if (edge.routeSignal == 0 && audio == nullptr)
                audio = &edge;
            else if (edge.routeSignal >= 1 && midi == nullptr)
                midi = &edge;
            if (any == nullptr)
                any = &edge;
        }

        if (audio != nullptr) {
            audio->active = false;
            resolveCyclicRoute(audio->to, audio->from, 0);
            continue;
        }
        if (midi != nullptr) {
            midi->active = false;
            resolveCyclicRoute(midi->to, midi->from, midi->routeSignal);
            continue;
        }
        if (any == nullptr)
            break;

        // Says that the cycle exists and that an ordering was forced, not what
        // that costs. Withdrawing an edge is not the same as losing the
        // connection it ordered: another edge between the same two tracks can
        // still order them the right way round, and then emission connects it.
        // What is actually lost is reported where it is discovered, by the
        // track that finds its source uncompiled and by the sweep over what
        // arrived too late.
        any->active = false;
        diagnose("routing cycle: track " + std::to_string(tracks_[any->from].id) + " and track " +
                 std::to_string(tracks_[any->to].id) +
                 " each have to compile first, and neither is joined by an input route that could "
                 "carry a block, so one is compiled before its sources");
    }

    std::vector<std::vector<std::size_t>> successors(numTracks);
    std::vector<int> indegree(numTracks, 0);
    for (const auto& edge : edges) {
        if (!edge.active)
            continue;
        successors[edge.from].push_back(edge.to);
        ++indegree[edge.to];
    }

    std::set<std::size_t> ready;
    std::size_t remaining = 0;
    for (std::size_t i = 0; i < numTracks; ++i) {
        if (skipped[i] || compiledIn[i] != i)
            continue;
        ++remaining;
        if (indegree[i] == 0)
            ready.insert(i);
    }

    // No stall is possible: the graph is acyclic by here.
    std::vector<const TrackInfo*> order;
    order.reserve(remaining);
    while (!ready.empty()) {
        const auto next = *ready.begin();
        ready.erase(ready.begin());
        order.push_back(&tracks_[next]);
        for (const auto successor : successors[next])
            if (--indegree[successor] == 0)
                ready.insert(successor);
    }

    return order;
}

PortRef Compiler::emitLiveMidiInput(TrackId trackId) {
    const OpKey key{trackId,           INVALID_RACK_ID,       INVALID_CHAIN_ID,
                    INVALID_DEVICE_ID, OpRole::LiveMidiInput, 0};
    const auto op = addOp(OpKind::MidiInput, key, {}, {SignalKind::Midi});
    plan_.ops[static_cast<std::size_t>(op)].liveness = LivenessDomain::Live;
    return PortRef{op, 0};
}

PortRef Compiler::emitMix(const OpKey& key, const std::vector<PortRef>& sources) {
    return PortRef{addOp(OpKind::MixAudio, key, alignInputs(key, OpKind::MixAudio, sources),
                         {SignalKind::Audio}),
                   0};
}

PortRef Compiler::emitLiveInputGate(TrackId trackId, PortRef source) {
    const OpKey key{trackId,           INVALID_RACK_ID,       INVALID_CHAIN_ID,
                    INVALID_DEVICE_ID, OpRole::LiveInputGate, 0};
    return PortRef{addOp(OpKind::Gain, key, {source}, {SignalKind::Audio}), 0};
}

PortRef Compiler::emitInputRouteGate(TrackId trackId, int signal, PortRef source) {
    const OpKey key{trackId,           INVALID_RACK_ID,        INVALID_CHAIN_ID,
                    INVALID_DEVICE_ID, OpRole::InputRouteGate, signal};

    // The MIDI gate is a note gate at its identity range: everything through,
    // or nothing when the value says silent. That is exactly what the switch
    // has to do to a MIDI route, and the op already does it.
    if (signal == 1)
        return PortRef{addOp(OpKind::MidiNoteGate, key, {source}, {SignalKind::Midi}), 0};
    return PortRef{addOp(OpKind::Gain, key, {source}, {SignalKind::Audio}), 0};
}

PortRef Compiler::emitFeedbackReturn(CarriedRoute& carried) {
    const OpKey key{carried.destination, INVALID_RACK_ID,        INVALID_CHAIN_ID,
                    INVALID_DEVICE_ID,   OpRole::FeedbackReturn, carried.source};
    // Liveness is settled afterwards, by settleCarryLiveness: what reaches the
    // carry is the source track's output, and the source has not compiled yet.
    const auto op = addOp(OpKind::FeedbackReturn, key, {}, {SignalKind::Audio});
    carried.returnPort = PortRef{op, 0};
    return carried.returnPort;
}

void Compiler::settleCarryLiveness() {
    // Liveness runs forward along the inputs, and addOp settles each op as it is
    // emitted. A carry is the one edge that runs the other way: the return is
    // emitted before the send that fills it, so when its loop turns out to carry
    // a hardware input there is nothing to propagate from yet.
    //
    // So it is settled here, by running the carry edges and a forward pass until
    // neither changes anything. It terminates because liveness only ever turns
    // on, and there are finitely many ops. Exact rather than conservative: a
    // loop of clips stays deterministic and an anticipative executor may still
    // render it ahead.
    const auto live = [this](OpId op) {
        return op != INVALID_OP_ID &&
               plan_.ops[static_cast<std::size_t>(op)].liveness == LivenessDomain::Live;
    };

    for (bool changed = true; changed;) {
        changed = false;

        for (const auto& [destId, carried] : carriedRoutes_) {
            if (carried.sendOp == INVALID_OP_ID || !carried.returnPort.valid())
                continue;

            const auto& send = plan_.ops[static_cast<std::size_t>(carried.sendOp)];
            if (!send.inputs.empty() && live(send.inputs.front().op) &&
                !live(carried.returnPort.op)) {
                plan_.ops[static_cast<std::size_t>(carried.returnPort.op)].liveness =
                    LivenessDomain::Live;
                changed = true;
            }
        }

        for (auto& op : plan_.ops) {
            if (op.liveness == LivenessDomain::Live)
                continue;

            if (std::ranges::any_of(op.inputs, [&](const PortRef& input) {
                    return input.valid() && live(input.op);
                })) {
                op.liveness = LivenessDomain::Live;
                changed = true;
            }
        }
    }
}

void Compiler::emitFeedbackSends() {
    // After every track, because a send reads the source's own output and the
    // source is the track that compiles last: that is what put the route on a
    // cycle. Nothing reads a send, so where it lands in the plan does not
    // matter.
    for (const auto& [destId, carried] : std::map<TrackId, CarriedRoute>(carriedRoutes_)) {
        if (!carried.returnPort.valid())
            continue;

        const auto source = trackRoutedOutput_.find(carried.source);
        if (source == trackRoutedOutput_.end()) {
            diagnose("track " + std::to_string(destId) + ": audio input track " +
                     std::to_string(carried.source) +
                     " is not compiled, its carried route is silent");
            continue;
        }

        const OpKey key{destId,
                        INVALID_RACK_ID,
                        INVALID_CHAIN_ID,
                        INVALID_DEVICE_ID,
                        OpRole::FeedbackSend,
                        carried.source};

        // The return is the second input and is never read: it is the edge that
        // makes every schedule read the carry before this block overwrites it.
        carriedRoutes_[destId].sendOp =
            addOp(OpKind::FeedbackSend, key, {source->second, carried.returnPort}, {});
    }
}

PortRef Compiler::emitDelta(const OpKey& key, PortRef wet, PortRef dry) {
    return PortRef{addOp(OpKind::Subtract, key, alignInputs(key, OpKind::Subtract, {wet, dry}),
                         {SignalKind::Audio}),
                   0};
}

/// The level a rack strip draws: what leaves the rack, its own volume and pan
/// applied and its delta taken, which is the same place a device slot's meter
/// stands in its own chain of four (#2649).
PortRef Compiler::emitRackMeter(const ChainSite& site, RackId rackId, PortRef source) {
    if (!options_.deviceMeters)
        return source;

    return PortRef{addOp(OpKind::Meter, rackMeterKey(site.trackId, rackId, site.segment), {source},
                         {SignalKind::Audio}),
                   0};
}

PortRef Compiler::emitRackDelta(const ChainSite& site, RackId rackId, PortRef wet, PortRef dry) {
    // The dry edge the current engine keeps around every rack instance,
    // delayed to match the wet path. One level up from a device's, and the
    // same shape: the rack's output, its own volume and pan included, minus
    // what reached it.
    const OpKey key{site.trackId,      rackId, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                    OpRole::RackDelta, 0,      site.segment};
    return emitDelta(key, wet, dry);
}

std::vector<PortRef> Compiler::alignInputs(const OpKey& key, OpKind kind,
                                           std::vector<PortRef> inputs) {
    // One input is its own maximum, so its compensation is zero in every
    // configuration and the delay would be a copy that never delays anything.
    // Two or more is the only case where paths can arrive apart, and the
    // compiler cannot tell whether they will: latency belongs to instances it
    // has never seen. So the delays go in wherever they could be needed, and
    // prepare resolves the ones that are not to nothing at all.
    const auto connected =
        std::ranges::count_if(inputs, [](const PortRef& p) { return p.valid(); });
    if (connected < 2)
        return inputs;

    const auto role = [kind, &key] {
        switch (kind) {
            case OpKind::MixAudio:
                return OpRole::MixInputDelay;
            case OpKind::MergeMidi:
                return OpRole::MergeInputDelay;
            case OpKind::Device:
                return OpRole::DeviceInputDelay;
            case OpKind::Fader:
                // At one location with its chain's fader, whose delays it must not share.
                return key.role == OpRole::RackChainCut ? OpRole::ChainCutInputDelay
                                                        : OpRole::FaderInputDelay;
            case OpKind::Subtract:
                return OpRole::SubtractInputDelay;
            case OpKind::OutputSelect:
                return OpRole::OutputSelectInputDelay;
            default:
                jassertfalse;  // nothing else fans in
                return OpRole::MixInputDelay;
        }
    }();

    for (std::size_t slot = 0; slot < inputs.size(); ++slot) {
        auto& input = inputs[slot];
        if (!input.valid())
            continue;

        // The kind it carries, at the bus's width whatever the producer
        // declared. A width belongs to the device boundary it describes: the
        // executor widens a narrow device port over its slot before anything
        // reads it, so a delay behind a mono device is carrying the bus and
        // saying otherwise would spread a device's shape across the plan.
        const auto& producer = plan_.ops[static_cast<std::size_t>(input.op)];
        OpKey delayKey = key;
        delayKey.role = role;
        delayKey.index = static_cast<int>(slot);
        input =
            PortRef{addOp(OpKind::Delay, delayKey, {input},
                          {PortDesc{producer.outputs[static_cast<std::size_t>(input.port)].kind}}),
                    0};
    }

    return inputs;
}

/**
 * @brief A hardware insert: a send op, a return op, and the outside world
 *        between them (#2245).
 *
 * Two ops rather than a device with special cases, which is the difference
 * #1893 asked for: the plan already has ops that consume a signal and ops that
 * produce one, and an insert is one of each.
 *
 * What that buys is the alignment. The return op declares the round trip when
 * the plan is prepared, exactly as a device declares its latency, and the same
 * pass compensates it: a chain with an insert in it lines up with a chain
 * without one because nothing here knows what an insert is. There is no
 * insert-shaped code in the latency pass and there is not meant to be.
 *
 * A half configured insert is reported rather than guessed at. An end with a
 * type and no device named it is an insert somebody started and did not finish,
 * and an end with no type at all is a signal that carries on past it untouched:
 * either way the diagnostic is what makes the difference visible instead of the
 * chain quietly going somewhere or quietly going nowhere.
 */
ChainSignal Compiler::emitInsert(const DeviceInfo& device, const ChainSite& site,
                                 ChainSignal signal) {
    const auto& config = device.insert;

    const auto where = [&] {
        return "insert " + std::to_string(device.id) + " on track " + std::to_string(site.trackId);
    };

    const auto named = [&](InsertConfig::Endpoint type, const juce::String& name, const char* end) {
        if (type == InsertConfig::Endpoint::None || name.isNotEmpty())
            return;

        diagnose(where() + ": the " + end + " names no hardware device, so nothing " +
                 (std::string(end) == "send" ? "leaves the machine" : "comes back"));
    };

    named(config.sendType, config.sendDevice, "send");
    named(config.returnType, config.returnDevice, "return");

    OpKey key{site.trackId,       site.rackId, site.chainId, device.id,
              OpRole::InsertSend, 0,           site.segment};

    // The send, which is a sink: what it writes leaves the machine, so it
    // declares no output and nothing downstream reads it. Both inputs are
    // always present as slots and either may be unconnected, because the two
    // configurations that matter differ in exactly that -- an external effect
    // sends audio and no MIDI, an external instrument the reverse -- and a
    // variadic arity would make which slot is which a question about the
    // configuration rather than about the op.
    const auto audioOut =
        config.sendType == InsertConfig::Endpoint::Audio ? signal.audio : noInput();
    auto midiOut = config.sendType == InsertConfig::Endpoint::MIDI ? signal.midi : noInput();
    if (midiOut.valid()) {
        // The instrument listens on one channel, so its notes are moved onto it (#3164).
        key.role = OpRole::InsertMidiChannel;
        const auto gate = addOp(OpKind::MidiNoteGate, key, {midiOut}, {SignalKind::Midi});
        plan_.ops[static_cast<std::size_t>(gate)].noteGateChannel =
            static_cast<std::uint8_t>(juce::jlimit(1, 16, config.midiChannel));
        midiOut = PortRef{gate, 0};
        key.role = OpRole::InsertSend;
    }
    addOp(OpKind::InsertSend, key, alignInputs(key, OpKind::InsertSend, {audioOut, midiOut}), {});

    // And the return, which is a source. Its ports are declared from what the
    // insert says comes back rather than from what it was sent: an external
    // instrument is fed MIDI and answers with audio, so the two ends are not
    // the same shape and never were.
    ChainSignal out = signal;

    if (config.returnType == InsertConfig::Endpoint::None) {
        // A send with nothing coming back. The chain carries on with what it
        // had, which is the failure that leaves a person still hearing their
        // track, and the diagnostic is what stops that reading as an insert
        // that worked.
        if (config.sendType != InsertConfig::Endpoint::None)
            diagnose(where() +
                     ": sends but declares no return, so the chain carries on with the signal it "
                     "already had and nothing the hardware did is heard");

        return out;
    }

    std::vector<PortDesc> outputs;
    const bool returnsAudio = config.returnType == InsertConfig::Endpoint::Audio;
    outputs.push_back(returnsAudio ? PortDesc{SignalKind::Audio, 2} : PortDesc{SignalKind::Midi});

    key.role = OpRole::InsertReturn;
    const auto returnOp = addOp(OpKind::InsertReturn, key, {}, std::move(outputs));
    // What comes back is the outside world's, so it cannot be rendered ahead of the hardware.
    plan_.ops[static_cast<std::size_t>(returnOp)].liveness = LivenessDomain::Live;

    // What comes back replaces what went out, for the end it came back on. The
    // other end of the chain is untouched: an external instrument is handed the
    // chain's MIDI and answers with audio, and the MIDI carries on past it the
    // way it carries on past any instrument.
    //
    // Audio that never left carries on too, beside the return, the way an
    // instrument's output is added to the bus: a clip bounced in place on an
    // external instrument's track is heard (#2279).
    const PortRef returned{returnOp, 0};
    if (returnsAudio && config.sendType != InsertConfig::Endpoint::Audio && signal.audio.valid()) {
        key.role = OpRole::DeviceInject;
        out.audio = emitMix(key, {signal.audio, returned});
    } else if (returnsAudio) {
        out.audio = returned;
    } else {
        out.midi = returned;
    }

    return out;
}

ChainSignal Compiler::emitDevice(const DeviceInfo& device, const ChainSite& site,
                                 ChainSignal signal) {
    if (device.masterOutputStage &&
        (site.trackId != master_.id || site.segment != ChainSegment::PostFx)) {
        diagnose("device " + std::to_string(device.id) + " on track " +
                 std::to_string(site.trackId) +
                 ": an output stage runs only in the master's post-FX, not compiled");
        return signal;
    }

    // An insert is not a device in the plan (#2245). Ahead of the bypass check
    // below because bypass means the same thing for both and is handled the
    // same way: the pair is simply not emitted, and the chain flows past.
    if (device.insert.isActive() && !device.bypassed)
        return emitInsert(device, site, signal);

    // A multi-out instrument declares a port for every pair it has past the
    // main one, opened or not, so that a port's position is its pair number and
    // the device never has to ask what is being listened to. Which of them a
    // MultiOut track reads is a separate question, answered below.
    //
    // Top level and the FX section only, which is where a multi-out instrument
    // sits: a link names an id with no section, and TrackManager::getDevice
    // resolves it against the track's own chain rather than inside its racks.
    const bool ownsMultiOutPairs = site.rackId == INVALID_RACK_ID &&
                                   site.segment == ChainSegment::Fx && device.multiOut.isMultiOut;
    // Floored at zero: a device flagged multi-out with no pairs listed is a
    // plugin that has not finished reporting its channels yet, and it has to
    // come out as no extra ports rather than as a negative count.
    const auto declaredPairs =
        ownsMultiOutPairs ? std::max(static_cast<int>(device.multiOut.outputPairs.size()) - 1, 0)
                          : 0;
    const auto multiOutPairCount = std::min(declaredPairs, kMaxMultiOutPairs);
    if (declaredPairs > multiOutPairCount)
        diagnose("device " + std::to_string(device.id) + " on track " +
                 std::to_string(site.trackId) + ": " + std::to_string(declaredPairs) +
                 " output pairs is past the " + std::to_string(kMaxMultiOutPairs) +
                 " one device can carry, the rest are not compiled");

    const auto targets = multiOutTargets_.find({site.trackId, device.id});
    const bool hasTargets = ownsMultiOutPairs && targets != multiOutTargets_.end();

    // An output stage stays in the plan and fades to its own dry signal (#3831).
    if (device.bypassed && !device.masterOutputStage) {
        // Bypass removes the device from the plan, so there is no output to
        // measure a difference against and the chain passes through unchanged,
        // which is what the current engine does: bypass reaches it as
        // `Plugin::setEnabled(false)` and PluginNode's delta subtraction is
        // guarded on the plugin being enabled.
        //
        // The model's own setters cannot produce this pair - bypassing clears
        // delta solo and enabling delta solo clears bypass, for devices and for
        // racks (TrackManager::setDeviceBypassed and the rest) - so a project
        // holding both came in through deserialisation, which writes the two
        // fields straight into the struct. Reported rather than ignored,
        // because the delta button will be lit over a device that is passing
        // its input through, and nothing else would say why.
        if (device.deltaSolo)
            diagnose("device " + std::to_string(device.id) + " on track " +
                     std::to_string(site.trackId) +
                     ": delta solo on a bypassed device measures nothing, the chain passes "
                     "through unchanged");
        return signal;
    }

    const auto node = routing::makeRoutingNode(device);

    PortRef midiIn;
    if (node.usesExternalMidiSidechain()) {
        const auto source = trackMidiInput_.find(node.midiSidechainSourceTrackId);
        if (source != trackMidiInput_.end()) {
            midiIn = source->second;
            if (device.sidechain.filtersNotes()) {
                const OpKey gateKey{site.trackId,
                                    site.rackId,
                                    site.chainId,
                                    device.id,
                                    OpRole::DeviceSidechainNoteGate,
                                    0,
                                    site.segment};
                const auto gateOp =
                    addOp(OpKind::MidiNoteGate, gateKey, {midiIn}, {SignalKind::Midi});
                auto& gate = plan_.ops[static_cast<std::size_t>(gateOp)];
                gate.noteGateLow =
                    static_cast<std::uint8_t>(std::clamp(device.sidechain.noteLow, 0, 127));
                gate.noteGateHigh =
                    static_cast<std::uint8_t>(std::clamp(device.sidechain.noteHigh, 0, 127));
                midiIn = PortRef{gateOp, 0};
            }
        } else
            diagnose("device " + std::to_string(device.id) + " on track " +
                     std::to_string(site.trackId) + ": MIDI sidechain source track " +
                     std::to_string(node.midiSidechainSourceTrackId) + " produces no MIDI");
    } else if (node.receivesChainMidi()) {
        midiIn = signal.midi;
    }

    PortRef sidechainIn;
    if (device.sidechain.type == SidechainConfig::Type::Audio && device.sidechain.isActive()) {
        // The points a modifier chooses between (#2329): what the track played,
        // what its chain made of it, and what it sends after its fader.
        const auto& points = tapsAt(device.sidechain.tapPoint);
        const auto source = points.find(device.sidechain.sourceTrackId);
        if (source != points.end()) {
            // The key's trim, on the edge rather than inside the device.
            // Emitted wherever a key is connected, so moving it is a value and
            // never a recompile.
            const OpKey gainKey{
                site.trackId, site.rackId, site.chainId, device.id, OpRole::DeviceSidechainGain, 0,
                site.segment};
            sidechainIn =
                PortRef{addOp(OpKind::Gain, gainKey, {source->second}, {SignalKind::Audio}), 0};
            if (device.sidechain.filtersKey()) {
                const OpKey filterKey{site.trackId,
                                      site.rackId,
                                      site.chainId,
                                      device.id,
                                      OpRole::DeviceSidechainFilter,
                                      0,
                                      site.segment};
                sidechainIn = PortRef{
                    addOp(OpKind::KeyFilter, filterKey, {sidechainIn}, {SignalKind::Audio}), 0};
            }
        } else {
            diagnose("device " + std::to_string(device.id) + " on track " +
                     std::to_string(site.trackId) + ": audio sidechain source track " +
                     std::to_string(device.sidechain.sourceTrackId) + " is not routed");
        }
    }

    const auto producesMidi = node.outputsPluginMidi();

    // Channel widths, read off the plugin the way RackSyncManager reads them.
    // A transparent tap keeps full stereo: its output is its input, so
    // narrowing it would narrow the chain rather than the device.
    const bool transparent = device.isTransparentTap();
    const bool injector = !transparent && node.injectsAudio();

    // An external plugin is handed the bus and adapts its own channels, and
    // that is not a width the plan gets an opinion about (#2246).
    //
    // The adaptation is arithmetic rather than routing: a stereo bus into a
    // mono plugin is averaged, a mono bus into a stereo one is duplicated, and
    // a mono plugin's output is spread back over both sides. EngineExternalDevice
    // does every step of it, because every project hosting a plugin that is not
    // stereo was mixed against it.
    //
    // Narrowing the port first defeats that. The device would be handed the
    // left channel of the bus and the average would never be taken -- the
    // arithmetic would still be in the adapter, unreachable, and a mono plugin
    // would render one side of the project.
    const bool adaptsItsOwnChannels = device.format != PluginFormat::Internal;

    // The injector test still comes first: an instrument reads no bus, and
    // being external does not give it one to adapt.
    const auto inputWidth = transparent            ? 2
                            : injector             ? 0
                            : adaptsItsOwnChannels ? 2
                                                   : std::clamp(device.audioInputChannels, 0, 2);
    const auto outputWidth =
        transparent || adaptsItsOwnChannels ? 2 : std::clamp(device.audioOutputChannels, 0, 2);

    std::vector<PortDesc> outputs{
        PortDesc{SignalKind::Audio, static_cast<std::uint8_t>(outputWidth)}};
    if (producesMidi)
        outputs.emplace_back(SignalKind::Midi);

    // The further pairs are ports on the same op, after the main audio and any
    // MIDI. They carry the device's raw output: the slot's gain trim and meter
    // are the main pair's, and the current engine puts them on the instance the
    // track's chain reads rather than on the one an output pair gets. Pair p's
    // width is what pair p + 1 declares; pair 0 is the main output.
    const auto firstMultiOutPort = static_cast<int>(outputs.size());
    for (int pair = 0; pair < multiOutPairCount; ++pair) {
        const auto& declared = device.multiOut.outputPairs[static_cast<std::size_t>(pair) + 1];
        outputs.emplace_back(SignalKind::Audio,
                             static_cast<std::uint8_t>(std::clamp(declared.numChannels, 0, 2)));
    }

    // Only a device that reads the bus is connected to it.
    const PortRef audioIn = inputWidth > 0 ? signal.audio : noInput();

    OpKey key{site.trackId,          site.rackId, site.chainId, device.id,
              OpRole::DeviceProcess, 0,           site.segment};
    const auto processOp =
        addOp(OpKind::Device, key, alignInputs(key, OpKind::Device, {audioIn, midiIn, sidechainIn}),
              std::move(outputs));
    plan_.ops[static_cast<std::size_t>(processOp)].audioInputChannels =
        static_cast<std::uint8_t>(audioIn.valid() ? inputWidth : 0);

    // Pair n is port firstMultiOutPort + n - 1. A pair no track opened stays
    // unread, which is what the current engine does with a pin no RackInstance
    // was made for.
    if (hasTargets)
        for (const auto& [pairIndex, targetTrack] : targets->second)
            if (pairIndex <= multiOutPairCount)
                pendingInputs_[targetTrack].push_back(
                    PortRef{processOp, firstMultiOutPort + pairIndex - 1});

    ChainSignal out;

    // A transparent tap has no slot at all. Its output is its input, so the
    // difference it would take is silence whatever the signal, and the model
    // cannot ask for it: the delta button belongs to DeviceType::Effect alone
    // (DeviceSlotHeaderSpec's `visibility.delta`), and nothing else writes the
    // flag. A stored project can still carry one, because the field is
    // serialised on every device, and that is worth a word rather than a
    // silence - the plan hands back the chain where the flag asks for nothing
    // at all.
    if (transparent && device.deltaSolo)
        diagnose("device " + std::to_string(device.id) + " on track " +
                 std::to_string(site.trackId) +
                 ": delta solo on an analysis device has nothing to subtract, the chain passes "
                 "through unchanged");

    // No audio output means no gain or meter ops. A device that never read the
    // bus leaves it flowing; one that did read it leaves nothing behind.
    if (!transparent && outputWidth == 0) {
        out.audio = (injector || inputWidth == 0) ? signal.audio : noInput();
    } else if (transparent) {
        out.audio = PortRef{processOp, 0};
    } else {
        PortRef wet{processOp, 0};

        // A slot is four ops rather than three, and the first of them is where
        // its delta is taken: the device's output minus the dry signal it was
        // handed. The dry edge is that signal rather than the device's own
        // input slot, which may already carry a delay lining the audio up with
        // a sidechain: a delay reading a delay would count that edge's
        // compensation twice, and taken from in front of it the subtract's own
        // delay resolves to the whole distance instead, the input alignment
        // and the device's latency together. A device that was handed nothing
        // has nothing to subtract, so its delta is its whole output.
        //
        // Ahead of the slot's gain and meter, which is where the current
        // engine subtracts it too: those are MAGDA's own and sit outside the
        // plugin, so what they trim and report is the delta while one is
        // being heard.
        key.role = OpRole::DeviceDelta;
        wet = emitDelta(key, wet, inputWidth > 0 ? signal.audio : noInput());

        key.role = OpRole::DeviceGain;
        wet = PortRef{addOp(OpKind::Gain, key, {wet}, {SignalKind::Audio}), 0};

        if (options_.deviceMeters) {
            key.role = OpRole::DeviceMeter;
            wet = PortRef{addOp(OpKind::Meter, key, {wet}, {SignalKind::Audio}), 0};
        }

        // Where the chain carries on from. An instrument's output is added to
        // the bus rather than replacing it. That happens after the gain and
        // meter because the current engine puts both on the plugin itself, so
        // they measure the instrument alone.
        //
        // A device that never read the bus leaves it alone. Its own output
        // goes nowhere, but it still runs, and its MIDI may still be used.
        out.audio = injector || inputWidth > 0 ? wet : signal.audio;
        if (injector && signal.audio.valid()) {
            key.role = OpRole::DeviceInject;
            out.audio = emitMix(key, {signal.audio, wet});
        }
    }

    out.midi = signal.midi;
    if (producesMidi) {
        const PortRef deviceMidi{processOp, 1};
        if (node.passesRawMidiInput() && signal.midi.valid()) {
            key.role = OpRole::ChainMidiMerge;
            out.midi = PortRef{addOp(OpKind::MergeMidi, key,
                                     alignInputs(key, OpKind::MergeMidi, {signal.midi, deviceMidi}),
                                     {SignalKind::Midi}),
                               0};
        } else {
            out.midi = deviceMidi;
        }
    }

    return out;
}

/** @brief The chains a rack with variations plays, in order. */
std::vector<HitRoute> hitRoutesOf(const RackInfo& rack) {
    std::vector<HitRoute> routes;
    for (const auto& chain : rack.chains)
        if (chain.outputIndex == 0)
            routes.push_back({.chain = chain.id, .variation = chain.variation});
    return routes;
}

/// The chains of a multichannel rack, each playing the notes that name its channel (#3938).
std::vector<HitRoute> channelRoutesOf(const RackInfo& rack) {
    std::vector<HitRoute> routes;
    for (const auto& chain : rack.chains)
        if (chain.outputIndex == 0)
            routes.push_back({.chain = chain.id, .channel = chain.channel});
    return routes;
}

// A multiband rack's chains read their own band of the input rather than all of it.
OpId Compiler::emitBandSplit(const RackInfo& rack, const ChainSite& site, PortRef input) {
    if (!rack.isMultiband() || !input.valid())
        return INVALID_OP_ID;
    if (rack.chains.size() != rack.crossovers.size() + 1 ||
        rack.crossovers.size() > static_cast<std::size_t>(kMaxCrossovers)) {
        diagnose("multiband rack " + std::to_string(rack.id) + ": " +
                 std::to_string(rack.chains.size()) + " bands for " +
                 std::to_string(rack.crossovers.size()) +
                 " crossovers, its chains run in parallel instead");
        return INVALID_OP_ID;
    }
    const OpKey key{site.trackId,          rack.id, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                    OpRole::RackBandSplit, 0,       site.segment};
    return addOp(OpKind::BandSplit, key, {input},
                 std::vector<PortDesc>(rack.chains.size(), PortDesc{SignalKind::Audio}));
}

ChainSignal Compiler::emitRack(const RackInfo& rack, const ChainSite& site, ChainSignal signal) {
    if (rack.bypassed) {
        // The device case one level up, and unreachable the same way: the
        // model's setters keep a rack's bypass and its delta solo apart, so
        // both together arrived from a stored project.
        if (rack.deltaSolo)
            diagnose("rack " + std::to_string(rack.id) +
                     ": delta solo on a bypassed rack measures nothing, the chain passes through "
                     "unchanged");
        return signal;
    }

    // Refused rather than compiled to some depth (RackNesting.hpp), and passed
    // through the way a bypassed one is, so the rest of the chain still reaches
    // the fader. Every walk in front of emission carries the same nesting, so
    // nothing inside a loop that is not compiled becomes a dependency.
    if (nesting_.encloses(rack.id)) {
        diagnose(nesting_.cycle(rack.id) + ", it is not compiled and the chain passes through it");
        return signal;
    }

    const RackNesting::Scope scope{nesting_, rack.id};

    // A rack-level sidechain drives the rack's own followers and triggered
    // modifiers. It is still not a signal edge into the rack, because a rack
    // does not mix its sidechain into its chains; what it is is a dependency on
    // the source track, and that is now carried: the modulation tap emitted for
    // that track is the edge, and collectModulationSources is what puts the
    // source ahead of this rack's own track in the compile order (#2120).

    // A rack with no chains passes signal rather than silence: compiling it to
    // a zero-input mix would silence the track. It is not fully transparent
    // though, because rack volume and pan land on the instance's output gains,
    // which the current engine applies on the wet path whether or not there are
    // chains. So the mix is skipped and the rack fader still applies, which
    // also keeps the fader's identity stable when the first chain is added.
    // (Bypass is the genuinely transparent case, handled above: it routes the
    // dry path, which skips those gains entirely. A rack whose chains all go to
    // aux outputs does render silence on the main output, in the engine too.)
    if (rack.chains.empty()) {
        const OpKey faderKey{site.trackId,      rack.id, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                             OpRole::RackFader, 0,       site.segment};
        const PortRef faded{
            addOp(OpKind::Fader, faderKey, {signal.audio, noInput()}, {SignalKind::Audio}), 0};
        return {emitRackMeter(site, rack.id, emitRackDelta(site, rack.id, faded, signal.audio)),
                signal.midi};
    }

    std::vector<PortRef> chainAudio;
    std::vector<PortRef> chainMidi;

    // Split the notes across the chains only where a chain's key or velocity
    // zone chooses between them; otherwise every chain hears every note.
    std::vector<ChainId> splitChains;
    for (const auto& chain : rack.chains)
        if (chain.outputIndex == 0)
            splitChains.push_back(chain.id);
    OpId splitOp = INVALID_OP_ID;
    const auto* track = findTrack(site.trackId);
    const bool multichannel = track != nullptr && multichannelRackOf(*track) == &rack;
    const bool varied = !multichannel && rack.playsVariations();
    const int firstChainPort = varied || multichannel ? 1 : 0;
    const bool zoned =
        varied || multichannel || std::ranges::any_of(rack.chains, [](const ChainInfo& chain) {
            return chain.outputIndex == 0 && !chain.zones.notesOpen();
        });
    if (zoned && splitChains.size() > kMaxZoneRoutes) {
        diagnose("rack " + std::to_string(rack.id) + ": more than " +
                 std::to_string(kMaxZoneRoutes) + " chains, their zones are not applied");
    } else if (signal.midi.valid() && zoned) {
        const OpKey splitKey{site.trackId,           rack.id, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                             OpRole::RackChainSplit, 0,       site.segment};
        splitOp = addOp(
            OpKind::MidiZoneSplit, splitKey, {signal.midi},
            std::vector<PortDesc>(splitChains.size() + firstChainPort, PortDesc{SignalKind::Midi}));
        auto& split = plan_.ops[static_cast<std::size_t>(splitOp)];
        for (const auto& chain : rack.chains)
            if (chain.outputIndex == 0)
                split.zoneRoutes.push_back(chain.zones);
        if (varied) {
            split.hitRoutes = hitRoutesOf(rack);
            split.hitRules = {.order = rack.variationOrder,
                              .cutRepeats = rack.cutRepeats,
                              .firstKey = rack.variationKeys ? rack.variationKey : -1};
        } else if (multichannel) {
            split.hitRoutes = channelRoutesOf(rack);
            split.hitRules = {.multichannel = true};
        }
    }

    const OpId bandSplitOp = emitBandSplit(rack, site, signal.audio);

    for (const auto& chain : rack.chains) {
        if (chain.outputIndex != 0) {
            // Not the same mechanism as a multi-out track, which reads an
            // output pair of an instrument rather than a chain of a user rack.
            // A chain routed to an aux output is silent: RackSyncManager wires
            // it to output pins 3 and up, and the rack instance on the track
            // reads pins 1 and 2, so nothing is on the other end of them.
            // Compiling nothing is therefore correct, and it is reported
            // because the model says something the signal flow does not:
            // routing a chain to an aux output loses it, and silently dropping
            // it here would look like the plan's doing.
            diagnose("rack " + std::to_string(rack.id) + " chain " + std::to_string(chain.id) +
                     ": aux output " + std::to_string(chain.outputIndex) +
                     " reaches nothing, the chain is silent");
            continue;
        }

        const ChainSite chainSite{site.trackId, rack.id, chain.id, site.segment};

        auto chainSignal = signal;
        if (bandSplitOp != INVALID_OP_ID)
            chainSignal.audio = PortRef{bandSplitOp, static_cast<int>(&chain - rack.chains.data())};
        if (splitOp != INVALID_OP_ID) {
            const auto port = std::ranges::find(splitChains, chain.id) - splitChains.begin();
            chainSignal.midi = PortRef{splitOp, static_cast<int>(port) + firstChainPort};
        }
        if (!chain.bypassed)
            chainSignal.midi = emitNoteDelay(chain, chainSite, chainSignal.midi);
        const auto chainMidiIn = chainSignal.midi;
        if (!chain.bypassed)
            chainSignal = emitElements(chain.elements, chainSite, chainSignal);

        // A chain that leaves the MIDI stream untouched is transparent to it;
        // only chains that generate MIDI contribute to the rack's MIDI output.
        const auto generatesMidi = chainSignal.midi.valid() && !(chainSignal.midi == chainMidiIn);

        if (varied && rack.cutRepeats && chain.variation > 0 && splitOp != INVALID_OP_ID &&
            chainSignal.audio.valid())
            chainSignal.audio = emitChainCut(
                chainSite, chainSignal.audio, PortRef{splitOp, 0},
                static_cast<int>(std::ranges::find(splitChains, chain.id) - splitChains.begin()));

        // Both signals leave the chain through its fader, which is what makes
        // the chain switchable as a unit: mute and a sibling's solo take the
        // whole chain out of the mix in the current engine, and audio and MIDI
        // have to go together. Routing MIDI around the fader would leave
        // whatever a rack nested in this chain generates with no gate at all,
        // because those ops key on the nested rack rather than on this chain.
        const OpKey faderKey{site.trackId,           rack.id, chain.id,    INVALID_DEVICE_ID,
                             OpRole::RackChainFader, 0,       site.segment};
        std::vector<PortDesc> faderOutputs{SignalKind::Audio};
        if (generatesMidi)
            faderOutputs.emplace_back(SignalKind::Midi);

        const auto faderOp =
            addOp(OpKind::Fader, faderKey,
                  alignInputs(faderKey, OpKind::Fader,
                              {chainSignal.audio, generatesMidi ? chainSignal.midi : noInput()}),
                  std::move(faderOutputs));
        plan_.ops[static_cast<std::size_t>(faderOp)].chainZones = chain.zones;

        chainAudio.push_back(PortRef{faderOp, 0});
        if (generatesMidi)
            chainMidi.push_back(PortRef{faderOp, 1});
    }

    ChainSignal out;
    const OpKey mixKey{site.trackId,    rack.id, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                       OpRole::RackMix, 0,       site.segment};
    const auto mixed = emitMix(mixKey, chainAudio);

    const OpKey faderKey{site.trackId,      rack.id, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                         OpRole::RackFader, 0,       site.segment};
    out.audio = PortRef{addOp(OpKind::Fader, faderKey, {mixed, noInput()}, {SignalKind::Audio}), 0};
    out.audio = emitRackDelta(site, rack.id, out.audio, signal.audio);
    out.audio = emitRackMeter(site, rack.id, out.audio);

    if (chainMidi.empty()) {
        out.midi = signal.midi;
    } else if (chainMidi.size() == 1) {
        out.midi = chainMidi.front();
    } else {
        const OpKey midiKey{site.trackId,        rack.id, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                            OpRole::RackMidiMix, 0,       site.segment};
        out.midi =
            PortRef{addOp(OpKind::MergeMidi, midiKey,
                          alignInputs(midiKey, OpKind::MergeMidi, chainMidi), {SignalKind::Midi}),
                    0};
    }

    return out;
}

PortRef Compiler::emitChainCut(const ChainSite& site, PortRef audio, PortRef hits, int index) {
    const OpKey key{site.trackId,         site.rackId, site.chainId, INVALID_DEVICE_ID,
                    OpRole::RackChainCut, 0,           site.segment};
    const auto op = addOp(OpKind::Fader, key, alignInputs(key, OpKind::Fader, {audio, hits}),
                          {SignalKind::Audio});
    auto& gate = plan_.ops[static_cast<std::size_t>(op)];
    gate.chokeOwn.set(static_cast<std::size_t>(index));
    gate.chokedBy.set(static_cast<std::size_t>(index + kHitCutOffset));
    return PortRef{op, 0};
}

PortRef Compiler::emitNoteDelay(const ChainInfo& chain, const ChainSite& site, PortRef midi) {
    if (!midi.valid())
        return midi;
    ParamKey target;
    target.kind = ParamKey::Kind::ChainNoteDelay;
    target.scope = ParamKey::Scope::Rack;
    target.trackId = site.trackId;
    target.rackId = site.rackId;
    target.index = site.chainId;
    if (!chain.noteDelay.isActive() && noteDelayTargets_.count(target) == 0)
        return midi;

    const OpKey key{
        site.trackId, site.rackId, site.chainId, INVALID_DEVICE_ID, OpRole::RackChainNoteDelay, 0,
        site.segment};
    const PortRef delayed{addOp(OpKind::NoteDelay, key, {midi}, {SignalKind::Midi}), 0};
    if (noteSourceTracks_.count(site.trackId) != 0)
        chainNoteTaps_.emplace_back(OpKey{site.trackId, site.rackId, site.chainId,
                                          INVALID_DEVICE_ID, OpRole::ModulationTap,
                                          static_cast<int>(ModTapPoint::PreFx), site.segment},
                                    delayed);
    return delayed;
}

void Compiler::collectNoteDelayTargets(const TrackInfo& track) {
    const auto note = [this](const ControlTarget& target) {
        if (target.kind != ControlTarget::Kind::RackChainNoteDelay)
            return;
        if (const auto key = paramKeyFor(target))
            noteDelayTargets_.insert(*key);
    };
    // Disabled links count too, so switching one does not reshape the plan.
    const auto noteAll = [&note](const MacroArray& macros, const ModArray& mods) {
        for (const auto& macro : macros)
            for (const auto& link : macro.links)
                note(link.target);
        for (const auto& mod : mods)
            for (const auto& link : mod.links)
                note(link.target);
    };
    noteAll(track.macros, track.mods);
    chain_walk::forEachNode(
        track.chain.fxChainElements, ChainNodePath::trackLevel(track.id), chain_walk::Pads::Enter,
        [&noteAll](const DeviceInfo& device, const ChainNodePath&) {
            noteAll(device.macros, device.mods);
        },
        [&noteAll](const RackInfo& rack, const ChainNodePath&) {
            noteAll(rack.macros, rack.mods);
            return chain_walk::Descend::Into;
        });
}

/// A pad-per-chain device, expanded the way a rack is.
///
/// The device itself never becomes an op. Its pads are chains, and each one is
/// an instrument chain: it reads no audio, takes the notes its range claims, and
/// what it makes is summed with its siblings. That is what lets a Drum Grid
/// render under an engine that cannot host one.
ChainSignal Compiler::emitPadRack(const DeviceInfo& device, const ChainSite& site,
                                  ChainSignal signal) {
    const auto& pads = *device.pads.get();

    if (device.bypassed)
        return signal;

    // What reaches the device's own output and flows on down the chain.
    std::vector<PortRef> mainAudio;

    // The notes each choke group's playing pads answer to (#3534).
    const auto notesOf = [](const ChainInfo& pad) {
        std::bitset<128> notes;
        if (pad.answersToEveryNote())
            return notes.set();
        for (int note = std::clamp(pad.lowNote, 0, 127); note <= std::clamp(pad.highNote, 0, 127);
             ++note)
            notes.set(static_cast<std::size_t>(note));
        return notes;
    };
    std::array<std::bitset<128>, ChainInfo::kMaxChokeGroup + 1> groupNotes;
    for (const auto& pad : pads.chains)
        if (!pad.bypassed && pad.chokeGroup > 0 && pad.chokeGroup <= ChainInfo::kMaxChokeGroup)
            groupNotes[static_cast<std::size_t>(pad.chokeGroup)] |= notesOf(pad);

    for (const auto& pad : pads.chains) {
        if (pad.bypassed)
            continue;

        // A disabled pad channel takes its pad with it (#3101).
        if (const auto* channel = padChannelFor(device.id, pad.id);
            channel != nullptr && !renders(*channel)) {
            pendingInputs_.erase(channel->id);
            continue;
        }

        // A pad plugin's DeviceId arrives when the Drum Grid restores it, so a
        // project that has not been opened since carries none. Two such devices
        // in one pad would key the same op, and a plan that does not validate
        // costs the whole project rather than the pad.
        const auto unkeyable = std::ranges::any_of(pad.elements, [](const ChainElement& element) {
            return isDevice(element) && getDevice(element).id == INVALID_DEVICE_ID;
        });
        if (unkeyable) {
            diagnose("device " + std::to_string(device.id) + " on track " +
                     std::to_string(site.trackId) + " pad " + std::to_string(pad.id) +
                     ": a plugin has no device id, so the pad is not compiled");
            continue;
        }

        // The pad's own notes, transposed onto its root. A pad with no range
        // takes everything, which is what a plain parallel chain does.
        PortRef padMidi = signal.midi;
        if (padMidi.valid() && !pad.answersToEveryNote()) {
            const OpKey gateKey{site.trackId,        pads.id, pad.id,      device.id,
                                OpRole::PadNoteGate, 0,       site.segment};
            const auto gateOp = addOp(OpKind::MidiNoteGate, gateKey, {padMidi}, {SignalKind::Midi});
            auto& gate = plan_.ops[static_cast<std::size_t>(gateOp)];
            gate.noteGateLow = static_cast<std::uint8_t>(std::clamp(pad.lowNote, 0, 127));
            gate.noteGateHigh = static_cast<std::uint8_t>(std::clamp(pad.highNote, 0, 127));
            gate.noteGateTranspose =
                static_cast<std::int8_t>(std::clamp(pad.rootNote - pad.lowNote, -127, 127));
            padMidi = PortRef{gateOp, 0};
        }

        // No audio in: a pad generates rather than processes, so the bus flows
        // past it the way it flows past an instrument.
        const ChainSite padSite{site.trackId, pads.id, pad.id, site.segment};
        const auto padOut = emitElements(pad.elements, padSite, ChainSignal{noInput(), padMidi});

        // Keyed with the device that owns the pad, so the executor can reach its
        // parameters. A rack's own chain faders carry no device id, so the two
        // never collide.
        const OpKey faderKey{site.trackId,           pads.id, pad.id,      device.id,
                             OpRole::RackChainFader, 0,       site.segment};
        std::bitset<128> own, chokedBy;
        if (pad.chokeGroup > 0 && pad.chokeGroup <= ChainInfo::kMaxChokeGroup &&
            signal.midi.valid()) {
            own = notesOf(pad);
            chokedBy = groupNotes[static_cast<std::size_t>(pad.chokeGroup)] & ~own;
        }
        const auto chokeMidi = chokedBy.any() ? signal.midi : noInput();
        const auto faderOp = addOp(OpKind::Fader, faderKey,
                                   alignInputs(faderKey, OpKind::Fader, {padOut.audio, chokeMidi}),
                                   {SignalKind::Audio});
        if (chokedBy.any()) {
            auto& fader = plan_.ops[static_cast<std::size_t>(faderOp)];
            fader.chokeOwn = own;
            fader.chokedBy = chokedBy;
        }

        // A pad's level and pan are the Drum Grid's own parameters, so a lane, a
        // macro or a modifier over them has to reach this fader.
        //
        // By the pad's slot, which is its bottom note, and NOT by its chain id:
        // the device reaches these parameters the same way, and the two differ
        // whenever pads were not made in note order. Resolved by stable id from
        // there, so a device that declares none binds nothing and keeps the
        // published value.
        if (const auto slot = padParameterSlot(pad); slot >= 0) {
            auto& fader = plan_.ops[static_cast<std::size_t>(faderOp)];
            fader.padLevelParam = device.paramIndexFor("padLevel" + std::to_string(slot));
            fader.padPanParam = device.paramIndexFor("padPan" + std::to_string(slot));
        }

        // The pad's mixer channel (#3010): its chain, fader, sends, meter and
        // mute, here rather than in the track order, since it feeds back into
        // this grid. Routed elsewhere, it leaves the grid's mix.
        PortRef padOutput{faderOp, 0};
        if (const auto* channel = padChannelFor(device.id, pad.id)) {
            std::vector<PortRef> sources{padOutput};
            if (const auto pending = pendingInputs_.find(channel->id);
                pending != pendingInputs_.end()) {
                sources.insert(sources.end(), pending->second.begin(), pending->second.end());
                pendingInputs_.erase(pending);
            }
            const OpKey inputKey{channel->id,       INVALID_RACK_ID,         INVALID_CHAIN_ID,
                                 INVALID_DEVICE_ID, OpRole::TrackAudioInput, 0};
            const auto channelInput = emitMix(inputKey, sources);

            // A pad channel is a sidechain and modulation source like any track:
            // its pad's audio before its chain, and the notes as the grid played them.
            trackTriggerTap_[channel->id] = channelInput;
            if (signal.midi.valid() && midiSourceTracks_.contains(channel->id)) {
                PortRef played = signal.midi;
                if (!pad.answersToEveryNote()) {
                    const OpKey playedKey{site.trackId,        pads.id, pad.id,      device.id,
                                          OpRole::PadNoteGate, 1,       site.segment};
                    const auto gateOp =
                        addOp(OpKind::MidiNoteGate, playedKey, {signal.midi}, {SignalKind::Midi});
                    auto& gate = plan_.ops[static_cast<std::size_t>(gateOp)];
                    gate.noteGateLow = static_cast<std::uint8_t>(std::clamp(pad.lowNote, 0, 127));
                    gate.noteGateHigh = static_cast<std::uint8_t>(std::clamp(pad.highNote, 0, 127));
                    played = PortRef{gateOp, 0};
                }
                trackMidiInput_[channel->id] = played;
                trackNoteTap_[channel->id] = played;
            }

            padOutput = emitStrip(*channel, ChainSignal{channelInput, noInput()});
            if (resolveAudioDestination(*channel) != site.trackId) {
                routeOutput(*channel, padOutput);
                continue;
            }
        }
        mainAudio.push_back(padOutput);
    }

    if (mainAudio.empty())
        return signal;

    const OpKey mixKey{site.trackId,    pads.id, INVALID_CHAIN_ID, INVALID_DEVICE_ID,
                       OpRole::RackMix, 0,       site.segment};
    auto wet = emitMix(mixKey, mainAudio);

    // The device's own slot controls. An expanded Drum Grid is still a device in
    // the chain, so the gain and meter its slot carries have to sit where every
    // other instrument's do: on what the device made, before it reaches the bus.
    // Keyed where the device is, not where its pads are: these belong to the
    // Drum Grid's own slot, and the value layer resolves a device id against the
    // chain the device sits in.
    OpKey slotKey{site.trackId,       site.rackId, site.chainId, device.id,
                  OpRole::DeviceGain, 0,           site.segment};
    wet = PortRef{addOp(OpKind::Gain, slotKey, {wet}, {SignalKind::Audio}), 0};

    if (options_.deviceMeters) {
        slotKey.role = OpRole::DeviceMeter;
        wet = PortRef{addOp(OpKind::Meter, slotKey, {wet}, {SignalKind::Audio}), 0};
    }

    ChainSignal out = signal;
    if (signal.audio.valid()) {
        slotKey.role = OpRole::DeviceInject;
        out.audio = emitMix(slotKey, {signal.audio, wet});
    } else {
        out.audio = wet;
    }

    return out;
}

void Compiler::addMidiOutPoint(const ChainSite& site, RackId rackId, DeviceId deviceId,
                               PortRef midi) {
    if (!options_.deviceMeters || !midi.valid())
        return;
    plan_.midiOutPoints.push_back(
        {.key = OpKey{site.trackId, rackId, site.chainId, deviceId, OpRole::ChainMidiOut, 0,
                      site.segment},
         .source = plan_.ops[static_cast<std::size_t>(midi.op)].key,
         .port = midi.port,
         .site = OpKey{site.trackId, site.rackId, site.chainId, INVALID_DEVICE_ID,
                       OpRole::RackChainFader, 0, site.segment}});
}

ChainSignal Compiler::emitElements(const std::vector<ChainElement>& elements, const ChainSite& site,
                                   ChainSignal signal) {
    // Only the track's own list, and only while a trigger tap is still wanted.
    // A nested chain is not searched: an instrument inside a rack ends the
    // search at the rack, not inside it.
    const bool watchingForInstrument = !triggerTapFound_ && site.trackId == triggerTapTrack_ &&
                                       site.rackId == INVALID_RACK_ID &&
                                       site.segment == ChainSegment::Fx;

    for (const auto& element : elements) {
        bool endsTheSearch = false;
        if (isDevice(element)) {
            const auto& device = getDevice(element);
            endsTheSearch = !device.bypassed && device.isInstrument;
        } else if (isRack(element)) {
            endsTheSearch =
                !getRack(element).bypassed && rackHasInstrument(getRack(element), nesting_);
        }

        // The notes the instrument is about to play.
        if (watchingForInstrument && endsTheSearch && !triggerTapFound_)
            trackNoteTap_[site.trackId] = signal.midi;

        if (isDevice(element)) {
            const auto& device = getDevice(element);
            signal =
                device.pads ? emitPadRack(device, site, signal) : emitDevice(device, site, signal);
            addMidiOutPoint(site, site.rackId, device.id, signal.midi);
        } else if (isRack(element)) {
            signal = emitRack(getRack(element), site, signal);
            addMidiOutPoint(site, getRack(element).id, INVALID_DEVICE_ID, signal.midi);
        }

        // Immediately after whatever makes the sound on a track that has an
        // instrument: in front of it there is nothing to detect.
        if (watchingForInstrument && endsTheSearch && !triggerTapFound_) {
            trackTriggerTap_[site.trackId] = signal.audio;
            triggerTapFound_ = true;
        }
    }

    return signal;
}

void Compiler::emitTrack(const TrackInfo& track) {
    // A disabled track renders nothing, and what is routed into it goes no further (#3101).
    if (!renders(track)) {
        pendingInputs_.erase(track.id);
        if (track.id == master_.id) {
            const OpKey inputKey{track.id,          INVALID_RACK_ID,         INVALID_CHAIN_ID,
                                 INVALID_DEVICE_ID, OpRole::TrackAudioInput, 0};
            routeOutput(track, emitMix(inputKey, {}));
        }
        return;
    }

    // --- chain head ---

    // A multi-out pair arrives through pendingInputs_, put there by the device
    // that owns it, and nothing is reported here: whether the link names a pair
    // that exists was settled against the model in run(). Whether the device is
    // compiled at all is a separate question with its own answers, and none of
    // them is the link's doing. A pair whose instrument is bypassed, or whose
    // track has its insert chain powered off, is silent for the same reason
    // everything else on that chain is.

    // The frozen flag is not read here: live playback hands in a frozen track
    // already cut to its file (TrackFreeze.hpp), and a render wants the live chain.
    std::vector<PortRef> audioSources;
    if (carriesClips(track)) {
        const OpKey key{track.id,          INVALID_RACK_ID,   INVALID_CHAIN_ID,
                        INVALID_DEVICE_ID, OpRole::ClipAudio, 0};
        // The session plays through the same op, so putting a clip in a scene no more
        // recompiles a plan than dropping one on the timeline does (#2301).
        audioSources.push_back(
            PortRef{playedLive(track, addOp(OpKind::ClipAudio, key, {}, {SignalKind::Audio})), 0});
    }

    // Every input a track names is compiled, and the monitor switch is a value
    // on the gate it arrives through rather than a shape: flipping it publishes
    // values and rebuilds nothing (#2612).
    switch (const auto route = audioInputRoute(track); route.kind) {
        case RouteKind::Track: {
            // An internal route carries the source track's post-mute output.
            // Nothing about it is live, so liveness is left to propagate from
            // the source rather than asserted here. Metered ahead of the gate as
            // a hardware input is, which is also where a take records it (#3632).
            const auto metered = [&](PortRef routed) {
                const auto meter = addOp(OpKind::Meter, liveInputMeterKey(track.id), {routed},
                                         {SignalKind::Audio});
                return emitInputRouteGate(track.id, 0, PortRef{meter, 0});
            };
            if (const auto carried = carriedRoutes_.find(track.id);
                carried != carriedRoutes_.end()) {
                audioSources.push_back(metered(emitFeedbackReturn(carried->second)));
            } else if (const auto source = trackRoutedOutput_.find(route.trackId);
                       source != trackRoutedOutput_.end()) {
                audioSources.push_back(metered(source->second));
            } else {
                diagnose("track " + std::to_string(track.id) + ": audio input track " +
                         std::to_string(route.trackId) + " is not compiled, input not connected");
            }
            break;
        }
        case RouteKind::Malformed:
            diagnose("track " + std::to_string(track.id) + ": audio input routing '" +
                     track.audioInputDevice.toStdString() +
                     "' does not name a track, input not connected");
            break;
        case RouteKind::External: {
            const OpKey key{track.id,          INVALID_RACK_ID,        INVALID_CHAIN_ID,
                            INVALID_DEVICE_ID, OpRole::LiveAudioInput, 0};
            const auto op = addOp(OpKind::AudioInput, key, {}, {SignalKind::Audio});
            plan_.ops[static_cast<std::size_t>(op)].liveness = LivenessDomain::Live;

            // What the track is hearing (#2463): the input op's own output,
            // ahead of the gate, so a track that is recording without
            // monitoring still meters what it records.
            const auto meter = addOp(OpKind::Meter, liveInputMeterKey(track.id), {PortRef{op, 0}},
                                     {SignalKind::Audio});
            plan_.ops[static_cast<std::size_t>(meter)].liveness = LivenessDomain::Live;

            audioSources.push_back(emitLiveInputGate(track.id, PortRef{meter, 0}));
            break;
        }
        case RouteKind::None:
            break;
    }

    if (const auto pending = pendingInputs_.find(track.id); pending != pendingInputs_.end()) {
        audioSources.insert(audioSources.end(), pending->second.begin(), pending->second.end());
        pendingInputs_.erase(pending);
    }

    const OpKey inputKey{track.id,          INVALID_RACK_ID,         INVALID_CHAIN_ID,
                         INVALID_DEVICE_ID, OpRole::TrackAudioInput, 0};
    ChainSignal signal;
    signal.audio = emitMix(inputKey, audioSources);

    // The chain head is where an audio trigger keys off a track with no
    // instrument on it, which is every audio track. One with an instrument
    // moves it along to just past that instrument during the walk below.
    trackTriggerTap_[track.id] = signal.audio;
    triggerTapTrack_ = track.id;
    triggerTapFound_ = false;

    std::vector<PortRef> midiSources;
    const auto readsMidi =
        carriesClips(track) &&
        (chainConsumesMidi(track) || sendsMidiOut(track) || midiSourceTracks_.contains(track.id));
    if (readsMidi) {
        const OpKey key{track.id,          INVALID_RACK_ID,  INVALID_CHAIN_ID,
                        INVALID_DEVICE_ID, OpRole::ClipMidi, 0};
        midiSources.push_back(
            PortRef{playedLive(track, addOp(OpKind::ClipMidi, key, {}, {SignalKind::Midi})), 0});

        const OpKey sessionKey{track.id,          INVALID_RACK_ID,     INVALID_CHAIN_ID,
                               INVALID_DEVICE_ID, OpRole::SessionMidi, 0};
        midiSources.push_back(PortRef{
            playedLive(track, addOp(OpKind::SessionMidi, sessionKey, {}, {SignalKind::Midi})), 0});
    }
    // One live input op per track, whatever else is routed to it: a preview is
    // queued under the track's own audition source, and the store keys live
    // inputs by TrackId, so a second op here would be a second binding to one
    // object (CompileOptions::auditionMidi, #2579). A named device compiles one
    // whether or not the track monitors it; the live routing snapshot decides
    // what it reads (#2612).
    const auto route = midiInputRoute(track);
    if ((route.kind == RouteKind::External || (options_.auditionMidi && readsMidi)) &&
        hearsLiveMidi(track, readsMidi))
        midiSources.push_back(emitLiveMidiInput(track.id));

    switch (route.kind) {
        case RouteKind::Track: {
            // An internal MIDI route delivers the source track's incoming MIDI,
            // not what its own chain made of it.
            if (refusedMidiRoutes_.contains(track.id)) {
                // Reported where the loop was found.
            } else if (sendsMidiOutTo(route.trackId, track.id)) {
                // The source's MIDI Out names this track too. One connection made from both
                // ends, so it is delivered once, by the MIDI Out route below.
            } else if (const auto source = trackMidiInput_.find(route.trackId);
                       source != trackMidiInput_.end()) {
                const auto gate = emitInputRouteGate(track.id, 1, source->second);
                if (const auto* sender = findTrack(route.trackId))
                    plan_.ops[static_cast<std::size_t>(gate.op)].noteGateChannel =
                        static_cast<std::uint8_t>(sender->midiOutputChannel);
                midiSources.push_back(gate);
            } else {
                diagnose("track " + std::to_string(track.id) + ": MIDI input track " +
                         std::to_string(route.trackId) + " produces no MIDI, input not connected");
            }
            break;
        }
        case RouteKind::Malformed:
            diagnose("track " + std::to_string(track.id) + ": MIDI input routing '" +
                     track.midiInputDevice.toStdString() +
                     "' does not name a track, input not connected");
            break;
        case RouteKind::External:
        case RouteKind::None:
            break;
    }

    // Every track whose MIDI Out names this one, on its own channel. Keyed to the
    // sender, which has one MIDI Out, and silent while the sender is muted (#2209).
    if (const auto senders = midiOutSenders_.find(track.id); senders != midiOutSenders_.end()) {
        for (const auto senderId : senders->second) {
            if (refusedMidiOutRoutes_.contains({track.id, senderId}))
                continue;
            const auto source = trackMidiInput_.find(senderId);
            const auto* sender = findTrack(senderId);
            if (source == trackMidiInput_.end() || sender == nullptr) {
                diagnose("track " + std::to_string(senderId) + ": MIDI Out to track " +
                         std::to_string(track.id) + " produces no MIDI, not connected");
                continue;
            }
            const auto gate = addOp(OpKind::MidiNoteGate, midiOutRouteKey(senderId),
                                    {source->second}, {SignalKind::Midi});
            plan_.ops[static_cast<std::size_t>(gate)].noteGateChannel =
                static_cast<std::uint8_t>(sender->midiOutputChannel);
            midiSources.push_back(PortRef{gate, 0});
        }
    }

    if (!midiSources.empty()) {
        const OpKey key{track.id,          INVALID_RACK_ID,        INVALID_CHAIN_ID,
                        INVALID_DEVICE_ID, OpRole::TrackMidiInput, 0};
        signal.midi =
            PortRef{addOp(OpKind::MergeMidi, key, alignInputs(key, OpKind::MergeMidi, midiSources),
                          {SignalKind::Midi}),
                    0};
        trackMidiInput_[track.id] = signal.midi;
    }

    routeOutput(track, emitStrip(track, signal));
}

/// The keys the modulators on @p track take for themselves, wherever on it they live.
std::bitset<128> Compiler::switchKeysOf(const TrackInfo& track) {
    std::bitset<128> keys;
    const auto take = [&keys](const ModArray& mods) {
        for (const auto& mod : mods)
            if (mod.enabled && mod.type == ModType::Extension)
                if (const auto* type = findModulatorType(mod.extensionType);
                    type != nullptr && type->switchKeys)
                    keys |= type->switchKeys(mod);
    };
    take(track.mods);
    chain_walk::forEachNode(
        track.chain.fxChainElements, ChainNodePath::trackLevel(track.id), chain_walk::Pads::Enter,
        [&take](const DeviceInfo& device, const ChainNodePath&) { take(device.mods); },
        [&take](const RackInfo& rack, const ChainNodePath&) {
            take(rack.mods);
            return chain_walk::Descend::Into;
        });
    for (const auto& element : track.chain.postFxChainElements)
        take(element.device.mods);
    return keys;
}

PortRef Compiler::takeSwitchKeys(const TrackInfo& track, PortRef midi) {
    const auto keys = switchKeysOf(track);
    const auto sent = trackMidiInput_.find(track.id);
    if (keys.none() || sent == trackMidiInput_.end())
        return midi;

    OpKey key{track.id,          INVALID_RACK_ID,      INVALID_CHAIN_ID,
              INVALID_DEVICE_ID, OpRole::SwitchKeyTap, 0};
    switchKeyTaps_.emplace_back(key, sent->second);
    if (!midi.valid())
        return midi;

    key.role = OpRole::SwitchKeyGate;
    const auto gate = addOp(OpKind::MidiNoteGate, key, {midi}, {SignalKind::Midi});
    plan_.ops[static_cast<std::size_t>(gate)].noteGateOut = keys;
    return PortRef{gate, 0};
}

PortRef Compiler::emitStrip(const TrackInfo& track, ChainSignal signal) {
    const auto isMaster = track.id == master_.id;
    const ChainSite fxSite{track.id, INVALID_RACK_ID, INVALID_CHAIN_ID, ChainSegment::Fx};

    signal.midi = takeSwitchKeys(track, signal.midi);

    // --- chain ---

    // Chain power gates the whole insert chain without touching the devices'
    // own bypass flags. Post-FX and mixer analysis sit outside it.
    if (track.chain.enabled)
        signal = emitElements(track.chain.fxChainElements, fxSite, signal);
    trackNoteTap_.try_emplace(track.id, signal.midi);

    // What the chain made of the track's MIDI leaves for its hardware MIDI Out (#3048).
    if (sendsMidiOut(track) && signal.midi.valid()) {
        auto midi = signal.midi;
        if (track.midiOutputChannel != 0) {
            const OpKey channelKey{track.id,          INVALID_RACK_ID,        INVALID_CHAIN_ID,
                                   INVALID_DEVICE_ID, OpRole::MidiOutChannel, 0};
            const auto gate = addOp(OpKind::MidiNoteGate, channelKey, {midi}, {SignalKind::Midi});
            plan_.ops[static_cast<std::size_t>(gate)].noteGateChannel =
                static_cast<std::uint8_t>(track.midiOutputChannel);
            midi = PortRef{gate, 0};
        }
        const OpKey key{track.id,          INVALID_RACK_ID,      INVALID_CHAIN_ID,
                        INVALID_DEVICE_ID, OpRole::TrackMidiOut, 0};
        addOp(OpKind::InsertSend, key, alignInputs(key, OpKind::InsertSend, {noInput(), midi}), {});
    }

    // The post-FX stage and the mixer-analysis rail sit on whichever side of the
    // fader the chain says (#2087). Emitted through one lambda called from one
    // of two places rather than duplicated, so the two sides cannot drift into
    // meaning different things.
    // The master is pre-fader whatever the flag says. See #2087.
    const bool stagePostFader = track.chain.postFxPostFader && !isMaster;

    auto emitPostFx = [&](ChainSignal in) {
        const ChainSite postFxSite{track.id, INVALID_RACK_ID, INVALID_CHAIN_ID,
                                   ChainSegment::PostFx};
        for (const auto& element : track.chain.postFxChainElements) {
            if (isMaster && element.device.masterOutputStage)
                continue;  // routeOutput() puts it behind the output select
            in = emitDevice(element.device, postFxSite, in);
            addMidiOutPoint(postFxSite, INVALID_RACK_ID, element.device.id, in.midi);
        }

        const ChainSite analysisSite{track.id, INVALID_RACK_ID, INVALID_CHAIN_ID,
                                     ChainSegment::MixerAnalysis};
        for (const auto& element : track.chain.mixerAnalysisElements) {
            in = emitDevice(element.device, analysisSite, in);
            addMidiOutPoint(analysisSite, INVALID_RACK_ID, element.device.id, in.midi);
        }
        return in;
    };

    if (!stagePostFader)
        signal = emitPostFx(signal);

    // --- fader, sends, meter, mute ---
    //
    // Mute is its own stage rather than part of the fader's resolved gain,
    // because the current engine silences a track after the sidechain send and
    // after the metering tap. Folding mute into the fader would make a muted
    // track's meter read silence and would starve any compressor keyed off it.

    auto emitSends = [&](bool preFader, PortRef source) {
        for (std::size_t slot = 0; slot < track.sends.size(); ++slot) {
            const auto& send = track.sends[slot];
            if (!send.enabled || send.preFader != preFader)
                continue;

            const auto destination = resolveSendDestination(send);
            if (destination == INVALID_TRACK_ID) {
                diagnose("track " + std::to_string(track.id) + " send " + std::to_string(slot) +
                         ": no destination track for aux bus " + std::to_string(send.busIndex));
                continue;
            }
            // A stored destTrackId is taken on trust by resolveSendDestination.
            // If the track is gone, the tap would queue against a track that is
            // never compiled and the end-of-run sweep would report it as a
            // connection lost to a routing cycle, which is not what happened.
            if (findTrack(destination) == nullptr) {
                diagnose("track " + std::to_string(track.id) + " send " + std::to_string(slot) +
                         ": destination track " + std::to_string(destination) +
                         " does not exist, send not connected");
                continue;
            }

            const OpKey key{track.id,          INVALID_RACK_ID, INVALID_CHAIN_ID,
                            INVALID_DEVICE_ID, OpRole::SendTap, static_cast<int>(slot)};
            const auto op = addOp(OpKind::SendTap, key, {source}, {SignalKind::Audio});
            pendingInputs_[destination].push_back(PortRef{op, 0});
        }
    };

    emitSends(true, signal.audio);
    trackPostFxTap_[track.id] = signal.audio;

    const OpKey faderKey{track.id,          INVALID_RACK_ID,    INVALID_CHAIN_ID,
                         INVALID_DEVICE_ID, OpRole::TrackFader, 0};
    PortRef out{addOp(OpKind::Fader, faderKey, {signal.audio, noInput()}, {SignalKind::Audio}), 0};

    // Post-fader, the stage runs between the fader and the post-fader sends, so
    // a send tapped after the fader carries the post-FX processing with it and a
    // meter dropped in here reads what leaves the track. The sidechain tap and
    // the mute stay downstream of it either way, which is what keeps this from
    // changing where a compressor keyed off this track listens.
    if (stagePostFader) {
        signal.audio = out;
        signal = emitPostFx(signal);
        out = signal.audio;
    }

    emitSends(false, out);

    out = PortRef{addOp(OpKind::Meter, trackMeterKey(track.id), {out}, {SignalKind::Audio}), 0};
    trackSidechainTap_[track.id] = out;

    const OpKey muteKey{track.id,          INVALID_RACK_ID,   INVALID_CHAIN_ID,
                        INVALID_DEVICE_ID, OpRole::TrackMute, 0};
    out = PortRef{addOp(OpKind::Gain, muteKey, {out}, {SignalKind::Audio}), 0};
    trackRoutedOutput_[track.id] = out;
    return out;
}

// A pair that is not open falls back to the first open pair: the master never goes silent.
HardwareOutputRoute Compiler::masterHardwareOutput(const TrackInfo& master) {
    if (const auto open = openMasterOutput(master, options_.hardwareOutputs))
        return *open;
    if (const auto name = master.audioOutputDevice.toStdString(); !name.empty() && name != "master")
        diagnose("master: hardware output '" + name +
                 "' is unavailable, playing to the first outputs");
    return {};
}

void Compiler::routeOutput(const TrackInfo& track, PortRef out) {
    const auto isMaster = track.id == master_.id;

    if (isMaster) {
        // The select is where the master is captured, so a stage behind it is never recorded.
        const bool hasOutputStages =
            std::ranges::any_of(track.chain.postFxChainElements, [](const auto& element) {
                return element.device.masterOutputStage;
            });
        if (!options_.auditionTracks.empty() || hasOutputStages)
            out = emitOutputSelect(out);
        if (hasOutputStages)
            out = emitOutputStages(track, out);
        const OpKey outputKey{track.id,          INVALID_RACK_ID,        INVALID_CHAIN_ID,
                              INVALID_DEVICE_ID, OpRole::HardwareOutput, 0};
        const auto output = addOp(OpKind::Output, outputKey, {out}, {});
        plan_.ops[static_cast<std::size_t>(output)].hardwareOutput = masterHardwareOutput(track);
        plan_.outputOps.push_back(output);
        return;
    }

    if (std::ranges::contains(options_.auditionTracks, track.id)) {
        auditionOutputs_[track.id] = out;
        return;
    }

    // A malformed output routing is reported for the same reason a malformed
    // input routing is: the master fallback is a sane default for ordering, but
    // silently applying it here would hide a broken route.
    if (parseTrackRoute(track.audioOutputDevice).kind == RouteKind::Malformed) {
        diagnose("track " + std::to_string(track.id) + ": output routing '" +
                 track.audioOutputDevice.toStdString() +
                 "' does not name a track, summed into the master instead");
        pendingInputs_[master_.id].push_back(out);
        return;
    }

    const auto outputRoute = parseTrackRoute(track.audioOutputDevice);
    if (outputRoute.kind == RouteKind::None)
        return;

    if (outputRoute.kind == RouteKind::External && track.audioOutputDevice.isNotEmpty() &&
        track.audioOutputDevice != "master") {
        const auto name = track.audioOutputDevice.toStdString();
        const auto found = options_.hardwareOutputs.find(name);
        if (found == options_.hardwareOutputs.end()) {
            diagnose("track " + std::to_string(track.id) + ": hardware output '" + name +
                     "' is unavailable, output is silent");
            return;
        }
        if (!found->second.valid()) {
            diagnose("track " + std::to_string(track.id) + ": hardware output '" + name +
                     "' has invalid callback channels, output is silent");
            return;
        }

        const OpKey outputKey{track.id,          INVALID_RACK_ID,        INVALID_CHAIN_ID,
                              INVALID_DEVICE_ID, OpRole::HardwareOutput, 0};
        const auto output = addOp(OpKind::Output, outputKey, {out}, {});
        plan_.ops[static_cast<std::size_t>(output)].hardwareOutput = found->second;
        plan_.outputOps.push_back(output);
        return;
    }

    const auto destination = resolveAudioDestination(track);
    if (destination != master_.id && findTrack(destination) == nullptr) {
        diagnose("track " + std::to_string(track.id) + ": output routes to missing track " +
                 std::to_string(destination) + ", summed into the master instead");
        pendingInputs_[master_.id].push_back(out);
        return;
    }
    pendingInputs_[destination].push_back(out);
}

PortRef Compiler::emitOutputSelect(PortRef master) {
    std::vector<PortRef> inputs{master};
    for (const auto trackId : options_.auditionTracks) {
        if (inputs.size() > kMaxAuditionSources) {
            diagnose("track " + std::to_string(trackId) + ": past the " +
                     std::to_string(kMaxAuditionSources) + " audition sources, not heard");
            continue;
        }
        const auto found = auditionOutputs_.find(trackId);
        if (found == auditionOutputs_.end()) {
            diagnose("audition track " + std::to_string(trackId) + " was not compiled");
            continue;
        }
        inputs.push_back(found->second);
    }

    const OpKey selectKey{master_.id,        INVALID_RACK_ID,      INVALID_CHAIN_ID,
                          INVALID_DEVICE_ID, OpRole::OutputSelect, 0};
    const auto select =
        addOp(OpKind::OutputSelect, selectKey,
              alignInputs(selectKey, OpKind::OutputSelect, std::move(inputs)), {SignalKind::Audio});

    // With nothing to audition, the master's own meter reads the same signal.
    if (options_.auditionTracks.empty())
        return PortRef{select, 0};
    return PortRef{
        addOp(OpKind::Meter, outputMeterKey(), {PortRef{select, 0}}, {SignalKind::Audio}), 0};
}

PortRef Compiler::emitOutputStages(const TrackInfo& master, PortRef out) {
    const ChainSite site{master.id, INVALID_RACK_ID, INVALID_CHAIN_ID, ChainSegment::PostFx};
    ChainSignal signal{.audio = out};
    for (const auto& element : master.chain.postFxChainElements)
        if (element.device.masterOutputStage)
            signal = emitDevice(element.device, site, signal);
    return signal.audio;
}

void Compiler::emitModulationTaps() {
    for (const auto& tap : modulationTaps_) {
        const auto preFx = tap.point == ModTapPoint::PreFx;

        // The tap reads the point it is for: triggers key off pre-FX, followers
        // read post-fader, and a plan reading one point for all would lose the chain or the fader.
        const auto& points = tapsAt(tap.point);

        PortRef audio;
        if (const auto found = points.find(tap.track); found != points.end())
            audio = found->second;

        // The notes the source's instrument plays, a Step Sequencer's included (#3305). On the
        // pre-FX tap alone, because two taps carrying them would fire every listener twice.
        PortRef midi;
        if (preFx && noteSourceTracks_.count(tap.track) != 0)
            if (const auto found = trackNoteTap_.find(tap.track); found != trackNoteTap_.end())
                midi = found->second;

        // Neither, which is a modifier listening to a track this plan does not
        // carry: one that was deleted, or one skipped because nothing it feeds
        // is audible. Reported rather than passed over, because a modulation
        // that silently stops arriving is the hardest kind of silence to find.
        if (!audio.valid() && !midi.valid()) {
            diagnose("track " + std::to_string(tap.track) +
                     " is listened to by a modifier but is not routed, so nothing reaches it");
            continue;
        }

        // The point is part of the identity, because a track read at both is
        // two ops and the differ hash-joins on the key.
        const OpKey key{tap.track,         INVALID_RACK_ID,       INVALID_CHAIN_ID,
                        INVALID_DEVICE_ID, OpRole::ModulationTap, static_cast<int>(tap.point),
                        ChainSegment::Fx};

        // No delay alignment. The two inputs are read for what they are rather
        // than mixed with each other, and a modulation feed is a block late by
        // construction anyway (ModFollower.hpp), so aligning it to a sample
        // would be precision the path does not have.
        addOp(OpKind::ModSource, key, {audio, midi}, {});
    }

    for (const auto* taps : {&chainNoteTaps_, &switchKeyTaps_})
        for (const auto& [key, midi] : *taps)
            addOp(OpKind::ModSource, key, {noInput(), midi}, {});
}

RenderPlan Compiler::run() {
    // A track whose MIDI someone else reads has to produce MIDI even when
    // nothing in its own chain consumes it, so this is collected up front.
    for (const auto& track : tracks_) {
        collectSidechainSources(track, SidechainConfig::Type::MIDI, midiSourceTracks_);
        // Ungated on purpose: reading the monitor here would let one track's
        // switch decide whether another track compiles MIDI ops at all (#2612).
        // A MIDI sidechain and a note-triggered modifier already work this way.
        if (const auto route = midiInputRoute(track); route.namesTrack())
            midiSourceTracks_.insert(route.trackId);
        // A track whose MIDI Out names another sends MIDI whatever its chain holds.
        if (const auto route = midiOutputRoute(track); route.namesTrack()) {
            midiSourceTracks_.insert(track.id);
            midiOutSenders_[route.trackId].push_back(track.id);
        }
    }
    collectSidechainSources(master_, SidechainConfig::Type::MIDI, midiSourceTracks_);

    for (const auto& track : tracks_)
        collectModulationTaps(track, modulationTaps_, noteSourceTracks_);
    collectModulationTaps(master_, modulationTaps_, noteSourceTracks_);

    for (const auto& track : tracks_)
        collectNoteDelayTargets(track);
    collectNoteDelayTargets(master_);
    for (const auto& target : options_.laneTargets)
        if (target.kind == ControlTarget::Kind::RackChainNoteDelay)
            if (const auto key = paramKeyFor(target))
                noteDelayTargets_.insert(*key);

    // A track a modifier listens to for notes has to produce MIDI whether or
    // not its own chain consumes any, on the same terms a MIDI sidechain does:
    // a note-triggered modifier reads the notes reaching its source's chain
    // head, and a source with no MIDI ops compiled has no chain head to read.
    midiSourceTracks_.insert(noteSourceTracks_.begin(), noteSourceTracks_.end());

    // Who reads which multi-out pair, collected before emission because a track
    // is where that is written down and the device that owns the pair is
    // compiled first. It decides where a pair goes, not whether it exists: a
    // device declares a port for every pair it has, so port position stays the
    // pair number whatever any track does, and a pair nobody opened is rendered
    // and dropped the way the current engine drops a pin with no RackInstance
    // reading it.
    for (const auto& track : tracks_) {
        if (!track.multiOutLink)
            continue;
        const auto& link = *track.multiOutLink;
        if (link.outputPairIndex <= 0) {
            // Pair 0 is the instrument's main output, which stays on its own
            // track's chain: a MultiOut track claiming it would read the signal
            // twice.
            diagnose("track " + std::to_string(track.id) + ": multi-out pair " +
                     std::to_string(link.outputPairIndex) + " of device " +
                     std::to_string(link.sourceDeviceId) + " is not a pair this track can read");
            continue;
        }
        // Whether the link names a pair that exists is a question about the
        // model, so it is answered from the model. Asking emission instead
        // would make every reason a device is not compiled look like a broken
        // link: chain power off and bypass both leave an instrument out of the
        // plan, and neither is anything to do with the link.
        const auto* device = findMultiOutSource(link.sourceTrackId, link.sourceDeviceId);
        if (device == nullptr || !device->multiOut.isMultiOut ||
            link.outputPairIndex >= static_cast<int>(device->multiOut.outputPairs.size())) {
            diagnose("track " + std::to_string(track.id) + ": multi-out pair " +
                     std::to_string(link.outputPairIndex) + " of device " +
                     std::to_string(link.sourceDeviceId) + " on track " +
                     std::to_string(link.sourceTrackId) +
                     " is not a pair that device has, the track renders silence");
            continue;
        }

        // The device has the pair and the engine cannot carry it, which is a
        // different thing from the link being wrong and says so separately.
        if (link.outputPairIndex > kMaxMultiOutPairs) {
            diagnose("track " + std::to_string(track.id) + ": multi-out pair " +
                     std::to_string(link.outputPairIndex) + " of device " +
                     std::to_string(link.sourceDeviceId) + " is past the " +
                     std::to_string(kMaxMultiOutPairs) +
                     " pairs one device can carry, the track renders silence");
            continue;
        }

        auto& pairs = multiOutTargets_[{link.sourceTrackId, link.sourceDeviceId}];
        if (const auto [owner, inserted] = pairs.emplace(link.outputPairIndex, track.id); !inserted)
            diagnose("track " + std::to_string(track.id) + ": multi-out pair " +
                     std::to_string(link.outputPairIndex) + " of device " +
                     std::to_string(link.sourceDeviceId) + " is already read by track " +
                     std::to_string(owner->second) + ", this track renders silence");
    }

    for (const auto& track : tracks_)
        if (track.type == TrackType::Pad && track.padLink)
            padChannels_.emplace(std::pair{track.padLink->gridId, track.padLink->padId}, &track);

    for (const auto* track : computeTrackOrder())
        emitTrack(*track);
    emitTrack(master_);

    emitFeedbackSends();
    emitModulationTaps();
    settleCarryLiveness();

    // Anything still queued belongs to a track that was compiled before its
    // source, which only happens when a routing cycle was broken above.
    for (const auto& [trackId, inputs] : pendingInputs_)
        diagnose("track " + std::to_string(trackId) + ": " + std::to_string(inputs.size()) +
                 " incoming connection(s) arrived after it was compiled and are not connected");

    bakeScheduling(plan_);
    return std::move(plan_);
}

}  // namespace

std::optional<HardwareOutputRoute> openMasterOutput(
    const TrackInfo& master, const std::map<std::string, HardwareOutputRoute>& hardwareOutputs) {
    const auto found = hardwareOutputs.find(master.audioOutputDevice.toStdString());
    if (found == hardwareOutputs.end() || !found->second.valid())
        return std::nullopt;
    return found->second;
}

RenderPlan compileRenderPlan(const std::vector<TrackInfo>& tracks, const TrackInfo& master,
                             const CompileOptions& options) {
    return Compiler(tracks, master, options).run();
}

bool sendsMidiOut(const TrackInfo& track) {
    return track.midiOutputDevice.isNotEmpty() && !track.midiOutputDevice.startsWith("track:");
}

bool chainConsumesMidi(const TrackInfo& track) {
    // Chain power gates the insert chain; the flat sections sit outside it.
    RackNesting nesting;
    return (track.chain.enabled && elementsConsumeMidi(track.chain.fxChainElements, nesting)) ||
           sectionConsumesMidi(track.chain.postFxChainElements) ||
           sectionConsumesMidi(track.chain.mixerAnalysisElements);
}

}  // namespace magda::engine
