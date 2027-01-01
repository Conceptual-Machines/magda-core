// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "exec/RuntimeStateStore.hpp"

#include <algorithm>
#include <set>

#include "core/ChainWalk.hpp"
#include "core/RackInfo.hpp"
#include "core/TrackInfo.hpp"
#include "param/ParamTable.hpp"

namespace magda::engine {
namespace {

/// Fetches the entry for @p id, asking the factory once if there is none.
/// A factory that declines is asked again next time rather than remembered as
/// a null: the reason is usually a plugin that has not finished loading.
///
/// Only what the factory hands back is prepared. Anything the map already held
/// is reachable from the audio thread and is left exactly as it is.
template <typename Map, typename Create>
auto* realiseOne(Map& map, typename Map::key_type id, const RenderContext& context,
                 Create&& create) {
    if (const auto found = map.find(id); found != map.end())
        return found->second.get();

    auto created = create(id);
    if (created == nullptr)
        return decltype(created.get()){nullptr};

    created->prepare(context);
    return map.emplace(id, std::move(created)).first->second.get();
}

/// Everything in @p map, for a context change: not a live operation, and the
/// only path that touches an object the store already holds.
template <typename Map> void prepareAll(Map& map, const RenderContext& context) {
    for (auto& [id, object] : map)
        object->prepare(context);
}

void collectDeviceIds(const std::vector<PostFxChainElement>& elements, ChainSegment segment,
                      std::set<DeviceKey>& out) {
    for (const auto& element : elements)
        out.emplace(segment, element.device.id);
}

void collectDeviceIds(const std::vector<ChainElement>& elements, TrackId trackId,
                      ChainSegment segment, std::set<DeviceKey>& out) {
    // Pads entered: a pad rack's devices are the user's the same way a nested
    // rack's are. Bypass and chain power take their ops out of the plan, and a
    // device named by neither the plan nor this set has its runtime released:
    // re-enabling would rebuild the plugins and lose their tails and state.
    chain_walk::forEachDevice(elements, ChainNodePath::trackLevel(trackId), chain_walk::Pads::Enter,
                              [segment, &out](const DeviceInfo& device, const ChainNodePath&) {
                                  out.emplace(segment, device.id);
                              });
}

/// Whether a Meter op's key still names something the model holds. A meter at a
/// device slot lives and dies with the device; one at a track, with the track.
/// The key says which, because the compiler only ever emits a meter at one of
/// those two places.
bool isNamed(const OpKey& key, const RuntimeStateIds& ids) {
    if (key.deviceId != INVALID_DEVICE_ID)
        return ids.devices.contains(key.deviceKey());
    return ids.tracks.contains(key.trackId);
}

/// Whether a value tap's key still names something the model holds. A device
/// parameter, and a macro or a modifier at device scope, live and die with the
/// device; everything at track scope, with the track.
///
/// A rack scope is retained by its track, which is coarser than the rest and
/// deliberately so: RuntimeStateIds names devices and tracks, a rack is neither,
/// and what the coarser rule costs is two atomics per deleted rack held until
/// the track goes. A third ID set that only this would read costs more.
bool isNamed(const ParamKey& key, const RuntimeStateIds& ids) {
    if (key.scope == ParamKey::Scope::Device)
        return ids.devices.contains(key.device);
    return ids.tracks.contains(key.trackId);
}

/// Whether @p table carries the value @p key names, which is what decides
/// whether the audio thread can reach the tap bound to it. Parameters answer
/// from the index the table is built around; a modifier taken as a source has
/// no parameter index and is looked for among the modifiers, which are tens
/// where the parameters are thousands.
bool carries(const ParamTable& table, const ParamKey& key) {
    if (table.find(key) != INVALID_PARAM_ID)
        return true;

    if (key.kind != ParamKey::Kind::ModParam || key.index >= 0)
        return false;

    const auto source = modifierOf(key);
    for (const auto& modifier : table.modifiers)
        if (modifier.key == source)
            return true;

    return false;
}

/// Entries whose key nothing in `named` holds any more.
template <typename Map, typename Ids> std::size_t eraseUnnamed(Map& map, const Ids& named) {
    return std::erase_if(map, [&](const auto& entry) { return !named.contains(entry.first); });
}

}  // namespace

PlanBindings RuntimeStateStore::realise(const RenderPlan& plan, const RenderContext& context) {
    // Out before anything is realised, so realiseOne() asks the factory again;
    // kept, because the plan still rendering names them (#2572).
    for (const auto& key : factory_.devicesToRebuild()) {
        if (const auto found = devices_.find(key); found != devices_.end()) {
            retired_.push_back(std::move(found->second));
            devices_.erase(found);
        }
        if (const auto found = inserts_.find(key); found != inserts_.end()) {
            retiredInserts_.push_back(std::move(found->second));
            inserts_.erase(found);
        }
    }
    for (const auto trackId : factory_.trackMidiOutsToRebuild()) {
        if (const auto found = trackMidiOuts_.find(trackId); found != trackMidiOuts_.end()) {
            retiredInserts_.push_back(std::move(found->second));
            trackMidiOuts_.erase(found);
        }
    }

    // A context that has changed is the one case where something already
    // playing is touched, and it is only reachable with the audio device
    // stopped: nothing renders at a sample rate it was not prepared for.
    if (hasContext_ && !(context_ == context)) {
        prepareAll(devices_, context);
        prepareAll(clipAudio_, context);
        prepareAll(clipMidi_, context);
        prepareAll(sessionAudio_, context);
        prepareAll(sessionMidi_, context);
        prepareAll(audioInputs_, context);
        prepareAll(midiInputs_, context);
        prepareAll(inserts_, context);
        prepareAll(trackMidiOuts_, context);
    }
    context_ = context;
    hasContext_ = true;

    PlanBindings bindings;

    for (const auto& op : plan.ops) {
        const auto trackId = op.key.trackId;

        switch (op.kind) {
            case OpKind::Device:
                if (auto* device =
                        realiseOne(devices_, op.key.deviceKey(), context,
                                   [this](DeviceKey key) { return factory_.createDevice(key); })) {
                    bindings.devices[op.key.deviceKey()] = device;

                    auto& owed = devicePanic_[op.key.deviceKey()];
                    if (owed == nullptr)
                        owed = std::make_unique<std::atomic<std::uint64_t>>(0);
                    bindings.deviceMidiPanicEpoch[op.key.deviceKey()] = owed.get();
                }
                break;

            case OpKind::ClipAudio:
                if (auto* source = realiseOne(clipAudio_, trackId, context, [this](TrackId id) {
                        return factory_.createClipAudioSource(id);
                    }))
                    bindings.clipAudio[trackId] = source;
                if (auto* source = realiseOne(sessionAudio_, trackId, context, [this](TrackId id) {
                        return factory_.createSessionAudioSource(id);
                    }))
                    bindings.sessionAudio[trackId] = source;
                break;

            case OpKind::ClipMidi:
                if (auto* source = realiseOne(clipMidi_, trackId, context, [this](TrackId id) {
                        return factory_.createClipMidiSource(id);
                    }))
                    bindings.clipMidi[trackId] = source;
                break;

            case OpKind::SessionMidi:
                if (auto* source = realiseOne(sessionMidi_, trackId, context, [this](TrackId id) {
                        return factory_.createSessionMidiSource(id);
                    }))
                    bindings.sessionMidi[trackId] = source;
                break;

            case OpKind::AudioInput:
                if (auto* source = realiseOne(audioInputs_, trackId, context, [this](TrackId id) {
                        return factory_.createAudioInput(id);
                    }))
                    bindings.audioInputs[trackId] = source;
                break;

            case OpKind::MidiInput:
                if (auto* source = realiseOne(midiInputs_, trackId, context, [this](TrackId id) {
                        return factory_.createMidiInput(id);
                    }))
                    bindings.midiInputs[trackId] = source;
                break;

            case OpKind::InsertSend:
            case OpKind::InsertReturn:
                if (op.key.role == OpRole::TrackMidiOut) {
                    if (auto* out =
                            realiseOne(trackMidiOuts_, trackId, context, [this](TrackId id) {
                                return factory_.createTrackMidiOut(id);
                            }))
                        bindings.trackMidiOuts[trackId] = out;
                    break;
                }
                if (auto* insert =
                        realiseOne(inserts_, op.key.deviceKey(), context,
                                   [this](DeviceKey key) { return factory_.createInsert(key); }))
                    bindings.inserts[op.key.deviceKey()] = insert;
                break;

            case OpKind::Meter:
                // Its own path rather than realiseOne's, because a tap has
                // nothing to prepare: it holds two atomics, and what they mean
                // does not depend on a sample rate or a block size. That is
                // also why a context change leaves the taps alone above, where
                // it prepares everything else again: a meter reads on through
                // a device switch instead of dropping to silence.
                if (auto* tap = realiseMeter(op.key))
                    bindings.meters[op.key] = tap;
                if (op.key.role == OpRole::TrackMeter) {
                    auto& measure = measureTaps_[op.key];
                    if (measure == nullptr)
                        measure = std::make_unique<MeasureTap>();
                    bindings.measureTaps[op.key] = measure.get();
                }
                // Only an input that is another track: a device input is the feed's (#3632).
                if (op.key.role == OpRole::LiveInputMeter && op.inputs[0].valid() &&
                    plan.ops[static_cast<std::size_t>(op.inputs[0].op)].kind !=
                        OpKind::AudioInput) {
                    auto& input = trackInputTaps_[op.key];
                    if (input == nullptr)
                        input = std::make_unique<TrackInputTap>();
                    input->prepare(context.numChannels, context.sampleRate);
                    bindings.trackInputTaps[op.key] = input.get();
                }
                break;

            case OpKind::MergeMidi:
            case OpKind::MidiNoteGate:
            case OpKind::MidiZoneSplit:
            case OpKind::ModSource:
                if (op.key == midiInputRouteKey(op.key.trackId) ||
                    op.key == midiOutRouteKey(op.key.trackId)) {
                    auto& routed = trackMidiTaps_[op.key];
                    if (routed == nullptr)
                        routed = std::make_unique<TrackMidiTap>();
                    bindings.trackMidiTaps[op.key] = routed.get();
                }
                if (auto* tap = realiseNoteOnTap(op.key))
                    bindings.midiTaps[op.key] = tap;
                break;

            default:
                break;
        }
    }

    if (factory_.watchesMidiOut())
        for (const auto& point : plan.midiOutPoints) {
            auto& tap = midiOutTaps_[point.key];
            if (tap == nullptr)
                tap = std::make_unique<MidiActivityTap>();
            bindings.midiTaps[point.key] = tap.get();
        }

    // The values the host wants read back (#2122). Off the host's list rather
    // than off the table, because the list is the few dozen a window is drawing
    // and the table is every parameter in the project.
    //
    // Bound whether or not the current table carries the key: a host may ask
    // for a parameter that has since been deleted, and what happens then is
    // that nothing ever writes to the tap, which is what PlanBindings says an
    // unbound value does anyway. Deciding it here would be a second answer to a
    // question the executor already has to ask against the table it prepared.
    for (const auto& key : factory_.valuesToTap()) {
        auto& tap = valueTaps_[key];
        if (tap == nullptr)
            tap = std::make_unique<ValueTap>();
        bindings.valueTaps[key] = tap.get();
    }

    return bindings;
}

LevelTap* RuntimeStateStore::realiseMeter(const OpKey& key) {
    if (const auto found = meters_.find(key); found != meters_.end())
        return found->second.get();

    auto created = factory_.createMeter(key);
    if (created == nullptr)
        return nullptr;

    return meters_.emplace(key, std::move(created)).first->second.get();
}

NoteOnTap* RuntimeStateStore::realiseNoteOnTap(const OpKey& key) {
    if (const auto found = noteOnTaps_.find(key); found != noteOnTaps_.end())
        return found->second.get();

    auto created = factory_.createNoteOnTap(key);
    if (created == nullptr)
        return nullptr;

    return noteOnTaps_.emplace(key, std::move(created)).first->second.get();
}

std::size_t RuntimeStateStore::releaseDeleted(const RenderPlan& livePlan,
                                              const RuntimeStateIds& modelIds,
                                              const ParamTable* liveTable) {
    // The plan's own IDs go in first and unconditionally. Everything it names
    // is reachable from the audio thread this instant, whatever the caller
    // believes the model still holds.
    auto keep = modelIds;
    for (const auto& op : livePlan.ops) {
        switch (op.kind) {
            case OpKind::Device:
            case OpKind::InsertSend:
            case OpKind::InsertReturn:
                keep.devices.insert(op.key.deviceKey());
                break;
            case OpKind::ClipAudio:
            case OpKind::ClipMidi:
            case OpKind::AudioInput:
            case OpKind::MidiInput:
            case OpKind::SessionMidi:
                keep.tracks.insert(op.key.trackId);
                break;
            case OpKind::Meter:
                // Same unconditional reading as everything else the live plan
                // names: the executor holds a pointer to this tap and the audio
                // thread is writing through it right now.
                if (op.key.deviceId != INVALID_DEVICE_ID)
                    keep.devices.insert(op.key.deviceKey());
                else
                    keep.tracks.insert(op.key.trackId);
                break;
            default:
                break;
        }
    }

    std::size_t removed =
        eraseUnnamed(devices_, keep.devices) + eraseUnnamed(clipAudio_, keep.tracks) +
        eraseUnnamed(clipMidi_, keep.tracks) + eraseUnnamed(sessionAudio_, keep.tracks) +
        eraseUnnamed(sessionMidi_, keep.tracks) + eraseUnnamed(audioInputs_, keep.tracks) +
        eraseUnnamed(midiInputs_, keep.tracks) + eraseUnnamed(inserts_, keep.devices);

    // A meter is retained by the live plan naming its op, not by the track or
    // device the op reads: the key carries where the meter stands, so a rack or
    // a device that moved leaves a tap at the location it came from, which
    // nothing writes and a host reading by rack or device id would take for the
    // live one (#2649). Everything the plan still emits keeps the tap it had,
    // which is the promise a plan swap makes.
    std::set<OpKey> liveMeters;
    std::set<OpKey> liveMidiOps;
    for (const auto& op : livePlan.ops) {
        if (op.kind == OpKind::Meter)
            liveMeters.insert(op.key);
        else if (op.kind == OpKind::MergeMidi || op.kind == OpKind::MidiNoteGate ||
                 op.kind == OpKind::MidiZoneSplit || op.kind == OpKind::ModSource)
            liveMidiOps.insert(op.key);
    }

    // Like a meter, kept by the op: a track whose MIDI Out was cleared lets its
    // port go, and the insert ends the notes it was holding.
    std::set<TrackId> liveMidiOuts;
    for (const auto& op : livePlan.ops)
        if (op.key.role == OpRole::TrackMidiOut)
            liveMidiOuts.insert(op.key.trackId);
    removed += std::erase_if(trackMidiOuts_, [&liveMidiOuts](const auto& entry) {
        return !liveMidiOuts.contains(entry.first);
    });

    removed += std::erase_if(
        meters_, [&liveMeters](const auto& entry) { return !liveMeters.contains(entry.first); });
    removed += std::erase_if(measureTaps_, [&liveMeters](const auto& entry) {
        return !liveMeters.contains(entry.first);
    });
    // A take still reading one keeps it until the take goes (#3632).
    removed += std::erase_if(trackInputTaps_, [&liveMeters](const auto& entry) {
        return !liveMeters.contains(entry.first) && !entry.second->held();
    });
    removed += std::erase_if(trackMidiTaps_, [&liveMidiOps](const auto& entry) {
        return !liveMidiOps.contains(entry.first) && !entry.second->held();
    });
    removed += std::erase_if(noteOnTaps_, [&liveMidiOps](const auto& entry) {
        return !liveMidiOps.contains(entry.first);
    });
    std::set<OpKey> liveMidiOutPoints;
    for (const auto& point : livePlan.midiOutPoints)
        liveMidiOutPoints.insert(point.key);
    removed += std::erase_if(midiOutTaps_, [&liveMidiOutPoints](const auto& entry) {
        return !liveMidiOutPoints.contains(entry.first);
    });

    // The live table first and unconditionally, on the same reading the plan
    // gets above. A tap the table carries may be one the executor holds a
    // pointer to and the audio thread writes through every block, whatever the
    // caller believes the model still holds; it is only "may be" because the
    // executor binds the keys the host last asked for rather than every key the
    // table has, and this is the side to be wrong on.
    //
    // The model rule behind it keeps a tap the host has stopped asking about
    // until the device or track it names goes, so a session accumulates a map
    // node and one word per parameter ever displayed. Bounded by the project's
    // own parameter count, and what it buys is that a window closed and
    // reopened is reading the same tap rather than one starting from zero.
    removed += std::erase_if(valueTaps_, [&](const auto& entry) {
        return !((liveTable != nullptr && carries(*liveTable, entry.first)) ||
                 isNamed(entry.first, keep));
    });

    // Taps whose track is gone and whose take never started.
    //
    // A tap a take is still holding is kept whatever the model says, on the
    // same reading the live plan gets above: the callback can reach that take
    // until the caller publishes a set without it, and closing it writes to
    // the tap. So the rule is the store's rather than an order the caller has
    // to call in.
    //
    // No take is erased here either, for the same reason.
    removed += std::erase_if(takeTaps_, [&](const auto& entry) {
        return !keep.tracks.contains(entry.first.trackId) && !takes_.contains(entry.first);
    });

    // Not earlier: until the swap they were what the live plan named.
    removed += retired_.size() + retiredInserts_.size();
    retired_.clear();
    retiredInserts_.clear();

    return removed;
}

RuntimeStateIds collectRuntimeStateIds(const std::vector<TrackInfo>& tracks,
                                       const TrackInfo& master) {
    RuntimeStateIds ids;

    // A track another's MIDI Out names has MIDI to record without an input of its own (#3797).
    const auto isSentMidi = [&tracks](TrackId trackId) {
        const auto destination = "track:" + juce::String(trackId);
        return std::ranges::any_of(
            tracks, [&](const auto& sender) { return sender.midiOutputDevice == destination; });
    };

    const auto collectTrack = [&](const TrackInfo& track) {
        ids.tracks.insert(track.id);

        // A take may run while the track is armed and has an input of that
        // material. Arm, not monitorsInput(): a track that is only listening
        // compiles the same input op, so the plan cannot say when a take ends
        // (#2465).
        if (track.takesExternalInput() && track.recordArmed) {
            if (!track.audioInputDevice.isEmpty())
                ids.takes.insert(TakeKey{track.id, RecordMaterial::audio});
            if (!track.midiInputDevice.isEmpty() || isSentMidi(track.id))
                ids.takes.insert(TakeKey{track.id, RecordMaterial::midi});
        }

        // Every section, and bypass is not consulted anywhere here: a bypassed
        // device is still a device the user owns.
        collectDeviceIds(track.chain.fxChainElements, track.id, ChainSegment::Fx, ids.devices);
        collectDeviceIds(track.chain.postFxChainElements, ChainSegment::PostFx, ids.devices);
        collectDeviceIds(track.chain.mixerAnalysisElements, ChainSegment::MixerAnalysis,
                         ids.devices);
    };

    for (const auto& track : tracks)
        collectTrack(track);
    collectTrack(master);

    return ids;
}

std::shared_ptr<const LaunchHandleTable> RuntimeStateStore::publishHandles(
    const ClipSnapshot& clips, LaunchHandleFeed& feed, LaunchRequestQueue& requests,
    std::vector<SlotRunEvent>* retired) {
    auto table = std::make_shared<LaunchHandleTable>();

    for (const auto& track : clips.tracks)
        for (const auto& slot : track.session) {
            const SlotKey key{track.trackId, slot.sceneIndex};

            auto& made = handles_[key];
            if (made.handle == nullptr) {
                // Counted up rather than reused, so a request stamped against
                // the handle that was here can never match its replacement.
                made.handle = std::make_unique<LaunchHandle>();
                made.incarnation = ++nextIncarnation_;
                made.tap = std::make_unique<LaunchTap>();
            }

            table->entries.push_back(LaunchHandleTable::Entry{.key = key,
                                                              .handle = made.handle.get(),
                                                              .incarnation = made.incarnation,
                                                              .tap = made.tap.get(),
                                                              .runSource = &made.runSource,
                                                              .follow = slot.follow});
        }

    // Sorted on arrival, since a snapshot holds tracks by id and slots by
    // scene. Sorted here anyway: the audio thread's binary search depends on it.
    std::sort(table->entries.begin(), table->entries.end(),
              [](const auto& a, const auto& b) { return a.key < b.key; });

    // A clip edit that did not touch the session. Swapping would cost the
    // callback a wait and change nothing, and nothing was dropped to retire.
    if (publishedHandles_ != nullptr && publishedHandles_->entries == table->entries)
        return publishedHandles_;

    publishedHandles_ = table;

    // Before the swap, so a request made from here on carries the incarnation
    // the table about to go live names, and one made before it is dropped when
    // it arrives.
    std::map<SlotKey, std::uint64_t> incarnations;
    for (const auto& entry : table->entries)
        incarnations[entry.key] = entry.incarnation;

    requests.setIncarnations(std::move(incarnations));

    // The swap waits for the block the callback is in, so afterwards a handle
    // this table does not name is unreachable from the audio thread.
    feed.publish(table);

    // The runs those dropped handles were sounding. Their end is here, on this
    // thread, because the handle goes before any block could report one; where
    // it had been advanced to is the end it actually had (#2464).
    if (retired != nullptr)
        for (const auto& [key, made] : handles_) {
            if (table->find(key) != nullptr || made.handle == nullptr)
                continue;

            const auto played = made.handle->playedMonotonicRange();
            if (!played)
                continue;

            retired->push_back(SlotRunEvent{.key = key,
                                            .kind = SlotRunEvent::Kind::ended,
                                            .incarnation = made.incarnation,
                                            .at = made.handle->playedSampleRange()->end,
                                            .timelineBeat = made.handle->playedRange()->end,
                                            .monotonicBeat = played->end});
        }

    // So it can go, here, on this thread. The only thing that knows a slot was
    // emptied is the snapshot that stopped naming it; a plan publish would not
    // do, because a clip edit does not compile a plan.
    std::erase_if(handles_,
                  [&table](const auto& entry) { return table->find(entry.first) == nullptr; });

    return table;
}

std::optional<std::uint64_t> RuntimeStateStore::launchIncarnation(const SlotKey& key) const {
    const auto found = handles_.find(key);
    if (found == handles_.end() || found->second.handle == nullptr)
        return std::nullopt;
    return found->second.incarnation;
}

LaunchHandle* RuntimeStateStore::findHandle(const SlotKey& key) const {
    const auto it = handles_.find(key);
    return it == handles_.end() ? nullptr : it->second.handle.get();
}

const LaunchTap* RuntimeStateStore::launchTap(const SlotKey& key) const {
    const auto it = handles_.find(key);
    return it == handles_.end() ? nullptr : it->second.tap.get();
}

RecordTap& RuntimeStateStore::realiseTakeTap(const TakeKey& key,
                                             const RecordTapSettings& settings) {
    auto& tap = takeTaps_[key];
    if (tap == nullptr)
        tap = std::make_unique<RecordTap>(key.material, settings);
    return *tap;
}

const RecordTap* RuntimeStateStore::takeTap(const TakeKey& key) const {
    const auto found = takeTaps_.find(key);
    return found == takeTaps_.end() ? nullptr : found->second.get();
}

void RuntimeStateStore::holdTake(const TakeKey& key, std::unique_ptr<TakeCapture> take) {
    jassert(!takes_.contains(key));
    takes_[key] = std::move(take);
}

RecordingTakes RuntimeStateStore::liveTakes() const {
    RecordingTakes live;
    live.reserve(takes_.size());
    for (const auto& [key, take] : takes_)
        live.push_back(RecordingTake{key, take.get()});
    return live;
}

TakeCapture* RuntimeStateStore::take(const TakeKey& key) const {
    const auto found = takes_.find(key);
    return found == takes_.end() ? nullptr : found->second.get();
}

std::vector<TakeKey> RuntimeStateStore::unnamedTakes(const RuntimeStateIds& modelIds) const {
    std::vector<TakeKey> unnamed;
    for (const auto& [key, take] : takes_)
        if (!modelIds.takes.contains(key))
            unnamed.push_back(key);
    return unnamed;
}

RuntimeStateStore::ReleasedTake RuntimeStateStore::releaseTake(const TakeKey& key) {
    const auto found = takes_.find(key);
    if (found == takes_.end())
        return {};

    ReleasedTake released;
    released.take = std::move(found->second);
    takes_.erase(found);

    if (const auto tap = takeTaps_.find(key); tap != takeTaps_.end()) {
        released.tap = std::move(tap->second);
        takeTaps_.erase(tap);
    }

    return released;
}

ValueTap* RuntimeStateStore::valueTap(const ParamKey& key) const {
    const auto found = valueTaps_.find(key);
    return found == valueTaps_.end() ? nullptr : found->second.get();
}

MeasureTap* RuntimeStateStore::measureTap(const OpKey& key) const {
    const auto found = measureTaps_.find(key);
    return found == measureTaps_.end() ? nullptr : found->second.get();
}

TrackInputTap* RuntimeStateStore::trackInputTap(const OpKey& key) const {
    const auto found = trackInputTaps_.find(key);
    return found == trackInputTaps_.end() ? nullptr : found->second.get();
}

TrackMidiTap* RuntimeStateStore::trackMidiTap(const OpKey& key) const {
    const auto found = trackMidiTaps_.find(key);
    return found == trackMidiTaps_.end() ? nullptr : found->second.get();
}

LevelTap* RuntimeStateStore::meterTap(const OpKey& key) const {
    const auto found = meters_.find(key);
    return found == meters_.end() ? nullptr : found->second.get();
}

std::shared_ptr<EngineDevice> RuntimeStateStore::device(DeviceKey key) const {
    const auto found = devices_.find(key);
    return found == devices_.end() ? nullptr : found->second;
}

std::size_t RuntimeStateStore::size() const {
    return devices_.size() + retired_.size() + clipAudio_.size() + clipMidi_.size() +
           sessionAudio_.size() + sessionMidi_.size() + handles_.size() + audioInputs_.size() +
           midiInputs_.size() + meters_.size() + noteOnTaps_.size() + midiOutTaps_.size() +
           valueTaps_.size() + takes_.size() + takeTaps_.size() + inserts_.size() +
           retiredInserts_.size() + trackMidiOuts_.size();
}

}  // namespace magda::engine
