// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipArticulations.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#include "ArticulationModulatorStates.hpp"
#include "ChainWalk.hpp"
#include "ClipManager.hpp"
#include "ClipOperations.hpp"
#include "ExtensionLaneEdits.hpp"
#include "MidiNoteCommands.hpp"
#include "NamedDeviceStates.hpp"
#include "RackVariations.hpp"
#include "StateSelectMessage.hpp"
#include "TrackManager.hpp"
#include "TrackPropertyCommands.hpp"
#include "UndoManager.hpp"

namespace magda::articulations {

namespace {

/// Beats this close are one instant: a lane change here applies to the note.
constexpr double kSameBeat = 1.0e-6;

/// What @p track's lane is set to use, there or not.
StateSource chosenSource(const TrackInfo& track) {
    return {.device = track.articulationDevice,
            .rack = track.articulationRack,
            .modulators = track.articulationModulators};
}

/// What @p source can be told to go to.
std::vector<NamedDeviceState> statesOf(const TrackInfo& track, const StateSource& source) {
    if (source.modulators && source.rack == INVALID_RACK_ID)
        return articulation_modulator::namedStatesOf(track.mods);
    std::vector<NamedDeviceState> states;
    chain_walk::forEachNode(
        track.chain.fxChainElements, ChainNodePath::trackLevel(track.id), chain_walk::Pads::Enter,
        [&](const DeviceInfo& device, const ChainNodePath&) {
            if (device.id == source.device)
                states = NamedDeviceStates::getInstance().statesOf(device);
        },
        [&](const RackInfo& rack, const ChainNodePath&) {
            if (rack.id == source.rack && source.modulators)
                states = articulation_modulator::namedStatesOf(rack.mods);
            else if (rack.id == source.rack)
                for (const auto& [variation, name] : namedVariationsOf(rack))
                    states.push_back({name, variation - 1});
            return chain_walk::Descend::Into;
        });
    return states;
}

/// What StateSelectMessage::device holds for @p source, whose states are on @p track.
DeviceId addressOf(const TrackInfo& track, const StateSource& source) {
    if (source.rack == INVALID_RACK_ID)
        return source.modulators ? StateSelectMessage::trackModulators(track.id) : source.device;
    return source.modulators ? StateSelectMessage::rackModulators(source.rack)
                             : StateSelectMessage::rackTarget(source.rack);
}

/// The message that selects @p name on @p track, at beat zero.
std::optional<GeneratedMidiEvent> messageFor(const TrackInfo& track, const juce::String& name) {
    GeneratedMidiEvent event;
    if (const auto source = sourceOf(track)) {
        const auto states = statesOf(track, *source);
        const auto state = std::ranges::find(states, name, &NamedDeviceState::name);
        const int id = source->rack != INVALID_RACK_ID ? source->rack
                       : source->modulators            ? track.id
                                                       : source->device;
        if (state == states.end() || !StateSelectMessage::canAddress(id, state->number))
            return std::nullopt;
        event.status = GeneratedMidiEvent::kStateSelect;
        event.data1 = static_cast<std::uint8_t>(state->number);
        event.stateDevice = addressOf(track, *source);
        return event;
    }

    const auto* articulation = track.articulationSet.find(name);
    if (articulation == nullptr)
        return std::nullopt;
    const auto byte = [](int value, int low) {
        return static_cast<std::uint8_t>(std::clamp(value, low, 127));
    };
    event.data1 = byte(articulation->number, 0);
    switch (articulation->kind) {
        case ArticulationSwitch::KeySwitch:
            event.status = 0x90;
            event.data2 = byte(articulation->value, 1);
            break;
        case ArticulationSwitch::Controller:
            event.status = 0xb0;
            event.data2 = byte(articulation->value, 0);
            break;
        case ArticulationSwitch::Program:
            event.status = 0xc0;
            break;
    }
    return event;
}

const std::vector<ExtensionLaneEvent>* laneOf(const ClipInfo& clip) {
    const auto lane = clip.extensionLanes.find(kLaneId);
    return lane != clip.extensionLanes.end() && !lane->second.empty() ? &lane->second : nullptr;
}

/// A beat where the articulation may change, and what a note starting there asks for.
struct Instant {
    double beat = 0.0;
    bool lane = false;
    juce::String laneName = {};
    bool note = false;
    juce::String ownName = {};
    /// Where the last note with ownName that starts here ends.
    double ownEnd = 0.0;
    /// Playback jumps here, so what is held has to be sent again.
    bool entry = false;
};

/// The content beats playback starts from: where the clip begins, and where its loop does.
std::vector<double> entriesOf(const ClipInfo& clip) {
    const auto fold = clip.midiFold();
    if (!fold.loops())
        return {fold.anchorBeats};
    return {fold.anchorBeats, fold.loopStartBeats};
}

/// The clip's lane events, note starts and entries in beat order, those on one beat together.
std::vector<Instant> instantsOf(const ClipInfo& clip) {
    std::vector<Instant> all;
    if (const auto* lane = laneOf(clip))
        for (const auto& event : *lane)
            all.push_back(
                {.beat = event.beatPosition, .lane = true, .laneName = event.value.toString()});
    for (const auto& note : clip.midiNotes)
        if (!note.muted && note.lengthBeats > 0.0)
            all.push_back({.beat = note.startBeat,
                           .note = true,
                           .ownName = ofNote(note),
                           .ownEnd = note.startBeat + note.lengthBeats});
    for (const double beat : entriesOf(clip))
        all.push_back({.beat = beat, .entry = true});
    std::ranges::stable_sort(all, {}, &Instant::beat);

    std::vector<Instant> merged;
    for (auto& next : all) {
        if (merged.empty() || next.beat - merged.back().beat > kSameBeat) {
            merged.push_back(std::move(next));
            continue;
        }
        auto& at = merged.back();
        if (next.lane) {
            at.lane = true;
            at.laneName = next.laneName;
        }
        at.note = at.note || next.note;
        at.entry = at.entry || next.entry;
        // A chord sends one switch, so its first note with an articulation speaks for it.
        if (at.ownName.isEmpty()) {
            at.ownName = next.ownName;
            at.ownEnd = next.ownEnd;
        } else if (at.ownName == next.ownName) {
            at.ownEnd = std::max(at.ownEnd, next.ownEnd);
        }
    }
    return merged;
}

/// An event that holds nothing: the articulation before it ends there.
bool isEnd(const ExtensionLaneEvent& event) {
    return event.value.toString().isEmpty();
}

/** @brief In beat order, one event per beat, without those that change nothing. */
std::vector<ExtensionLaneEvent> tidied(std::vector<ExtensionLaneEvent> events) {
    std::ranges::stable_sort(events, {}, &ExtensionLaneEvent::beatPosition);
    std::vector<ExtensionLaneEvent> kept;
    for (auto& event : events) {
        if (!kept.empty() && event.beatPosition - kept.back().beatPosition <= kSameBeat)
            kept.pop_back();
        kept.push_back(std::move(event));
    }
    events = std::move(kept);
    events.erase(events.begin(), std::ranges::find_if_not(events, isEnd));
    const auto [first, last] = std::ranges::unique(events, {}, &ExtensionLaneEvent::value);
    events.erase(first, last);
    return events;
}

/** @brief Sets a track's articulation set and the device its lane uses instead. */
class SetTrackArticulationsCommand : public UndoableCommand {
  public:
    SetTrackArticulationsCommand(const TrackInfo& track, ArticulationSet set, StateSource source,
                                 juce::String description)
        : trackId_(track.id),
          oldSet_(track.articulationSet),
          newSet_(std::move(set)),
          oldSource_(chosenSource(track)),
          newSource_(std::move(source)),
          description_(std::move(description)) {}

    void execute() override {
        TrackManager::getInstance().setTrackArticulations(trackId_, newSet_, newSource_.device,
                                                          newSource_.rack, newSource_.modulators);
    }
    void undo() override {
        TrackManager::getInstance().setTrackArticulations(trackId_, oldSet_, oldSource_.device,
                                                          oldSource_.rack, oldSource_.modulators);
    }
    juce::String getDescription() const override {
        return description_;
    }

  private:
    TrackId trackId_;
    ArticulationSet oldSet_;
    ArticulationSet newSet_;
    StateSource oldSource_;
    StateSource newSource_;
    juce::String description_;
};

/// Renames the articulations @p clip refers to; false when it uses none of @p renames.
bool renameIn(MidiEventState& state, const std::map<juce::String, juce::String>& renames) {
    bool changed = false;
    const auto rename = [&](juce::var& value) {
        if (const auto it = renames.find(value.toString()); it != renames.end()) {
            value = it->second;
            changed = true;
        }
    };
    if (const auto lane = state.extensionLanes.find(kLaneId); lane != state.extensionLanes.end())
        for (auto& event : lane->second)
            rename(event.value);
    for (auto& note : state.notes)
        if (const auto own = note.extensionData.find(kLaneId); own != note.extensionData.end())
            rename(own->second);
    return changed;
}

/** @brief Tells the lane and playback when the variations a track's racks offer change. */
class RackFollower : private TrackManagerListener {
  public:
    RackFollower() {
        TrackManager::getInstance().addListener(this);
    }
    ~RackFollower() override {
        TrackManager::getInstance().removeListener(this);
    }

  private:
    using Offered = std::map<RackId, std::vector<NamedVariation>>;

    void check(TrackId trackId) {
        const auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track == nullptr)
            return;
        Offered offered;
        chain_walk::forEachRack(track->chain.fxChainElements, ChainNodePath::trackLevel(trackId),
                                chain_walk::Pads::Enter,
                                [&](const RackInfo& rack, const ChainNodePath&) {
                                    if (rack.playsVariations())
                                        offered[rack.id] = namedVariationsOf(rack);
                                });
        auto& told = told_[trackId];
        if (told == offered)
            return;
        told = std::move(offered);
        NamedDeviceStates::getInstance().changed();
    }

    void tracksChanged() override {}
    void trackDevicesChanged(TrackId trackId) override {
        check(trackId);
    }
    void trackPropertyChanged(int trackId) override {
        check(trackId);
    }

    std::map<TrackId, Offered> told_;
};

}  // namespace

std::vector<StateSource> stateSources(const TrackInfo& track) {
    std::vector<StateSource> sources;
    if (const auto* mod = articulation_modulator::firstIn(track.mods))
        sources.push_back({.modulators = true, .name = mod->name});
    chain_walk::forEachNode(
        track.chain.fxChainElements, ChainNodePath::trackLevel(track.id), chain_walk::Pads::Enter,
        [&](const DeviceInfo& device, const ChainNodePath&) {
            if (!NamedDeviceStates::getInstance().statesOf(device).empty())
                sources.push_back({.device = device.id, .name = device.name});
        },
        [&](const RackInfo& rack, const ChainNodePath&) {
            if (rack.playsVariations())
                sources.push_back({.rack = rack.id, .name = rack.name});
            if (const auto* mod = articulation_modulator::firstIn(rack.mods))
                sources.push_back(
                    {.rack = rack.id, .modulators = true, .name = rack.name + ": " + mod->name});
            return chain_walk::Descend::Into;
        });
    return sources;
}

std::optional<StateSource> sourceOf(const TrackInfo& track) {
    const auto wanted = chosenSource(track);
    if (wanted.sameAs({}))
        return std::nullopt;
    for (const auto& source : stateSources(track))
        if (source.sameAs(wanted))
            return source;
    return std::nullopt;
}

std::vector<Choice> choicesFor(const TrackInfo& track) {
    std::vector<Choice> choices;
    if (const auto source = sourceOf(track)) {
        for (const auto& state : statesOf(track, *source))
            choices.push_back({state.name, {}});
        return choices;
    }
    for (const auto& articulation : track.articulationSet.articulations)
        choices.push_back({articulation.name, articulationSwitchLabel(articulation)});
    return choices;
}

juce::String ofNote(const MidiNote& note) {
    const auto own = note.extensionData.find(kLaneId);
    return own != note.extensionData.end() ? own->second.toString() : juce::String();
}

std::vector<GeneratedMidiEvent> playbackEvents(const ClipInfo& clip) {
    const bool used =
        laneOf(clip) != nullptr || std::ranges::any_of(clip.midiNotes, [](const MidiNote& note) {
            return note.extensionData.contains(kLaneId);
        });
    if (!used)
        return {};
    const auto* track = TrackManager::getInstance().getTrack(clip.trackId);
    return track != nullptr ? playbackEvents(clip, *track) : std::vector<GeneratedMidiEvent>{};
}

std::vector<GeneratedMidiEvent> playbackEvents(const ClipInfo& clip, const TrackInfo& track) {
    std::map<juce::String, std::optional<GeneratedMidiEvent>> messages;
    const auto known = [&](const juce::String& name) -> const GeneratedMidiEvent* {
        if (name.isEmpty())
            return nullptr;
        const auto [it, added] = messages.try_emplace(name);
        if (added)
            it->second = messageFor(track, name);
        return it->second ? &*it->second : nullptr;
    };

    std::vector<GeneratedMidiEvent> events;
    std::vector<double> laneEnds;
    /// By event, where the last note that asks for it itself ends.
    std::vector<double> ownEnds;
    juce::String laneName;
    juce::String current;
    for (const auto& at : instantsOf(clip)) {
        if (at.lane && at.laneName.isEmpty()) {
            laneEnds.push_back(at.beat);
            laneName.clear();
            current.clear();
        } else if (at.lane && known(at.laneName) != nullptr) {
            laneName = at.laneName;
        }
        if (at.entry)
            current.clear();
        const bool own = at.note && known(at.ownName) != nullptr;
        const auto& wanted = own ? at.ownName : laneName;
        if (wanted == current) {
            if (own)
                ownEnds.back() = std::max(ownEnds.back(), at.ownEnd);
            continue;
        }
        const auto* message = known(wanted);
        if (message == nullptr)
            continue;
        current = wanted;
        events.push_back(*message);
        events.back().beat = at.beat;
        ownEnds.push_back(own ? at.ownEnd : at.beat);
    }

    // A key is held until the next switch or the lane's end: a locate then strikes it again, and an
    // instrument whose keys only work while held stays on the articulation.
    const double contentEnd = ClipOperations::getMidiVisibleRange(clip).endBeat();
    for (std::size_t i = 0; i < events.size(); ++i) {
        auto& event = events[i];
        if ((event.status & 0xf0) != 0x90)
            continue;
        double release =
            i + 1 < events.size() ? events[i + 1].beat : std::max(contentEnd, event.beat);
        if (const auto laneEnd = std::ranges::upper_bound(laneEnds, event.beat + kSameBeat);
            laneEnd != laneEnds.end())
            release = std::min(release, std::max(*laneEnd, ownEnds[i]));
        event.lengthBeats = release - event.beat;
    }
    const double first = std::ranges::min(entriesOf(clip));
    std::erase_if(events, [&](const auto& event) { return event.beat < first - kSameBeat; });
    return events;
}

std::vector<ExtensionLaneEvent> painted(std::vector<ExtensionLaneEvent> events, double from,
                                        double to, const juce::String& name, double end) {
    const bool goesOn = to < end - kSameBeat;
    std::ranges::stable_sort(events, {}, &ExtensionLaneEvent::beatPosition);
    std::optional<juce::String> after;
    for (const auto& event : events)
        if (event.beatPosition <= to + kSameBeat)
            after = event.value.toString();

    std::erase_if(events, [&](const ExtensionLaneEvent& event) {
        return event.beatPosition >= from - kSameBeat &&
               event.beatPosition <= (goesOn ? to + kSameBeat : to - kSameBeat);
    });
    events.push_back({from, juce::var(name)});
    if (goesOn && after)
        events.push_back({to, juce::var(*after)});
    return tidied(std::move(events));
}

std::vector<ExtensionLaneEvent> ended(std::vector<ExtensionLaneEvent> events, double start,
                                      double to, double end) {
    std::ranges::stable_sort(events, {}, &ExtensionLaneEvent::beatPosition);
    auto next = std::ranges::find_if(events, [&](const ExtensionLaneEvent& event) {
        return event.beatPosition > start + kSameBeat;
    });
    if (next != events.end() && isEnd(*next) && next->beatPosition < end - kSameBeat)
        next = events.erase(next);
    // Ahead of the next one, which wins when the two meet.
    if (to < end - kSameBeat)
        events.insert(next, {to, juce::var(juce::String())});
    return tidied(std::move(events));
}

bool paint(ClipId clipId, double from, double to, const juce::String& name) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isMidi() || to <= from || name.isEmpty())
        return false;
    const auto* lane = laneOf(*clip);
    return extension_lanes::setEvents(
        clipId, kLaneId,
        painted(lane != nullptr ? *lane : std::vector<ExtensionLaneEvent>{}, from, to, name,
                ClipOperations::getMidiVisibleRange(*clip).endBeat()),
        "Paint Articulation");
}

bool moveEvent(ClipId clipId, double from, std::optional<double> to) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    const auto* lane = clip != nullptr ? laneOf(*clip) : nullptr;
    if (lane == nullptr)
        return false;
    auto events = *lane;
    const auto moved = std::ranges::find_if(events, [&](const ExtensionLaneEvent& event) {
        return std::abs(event.beatPosition - from) <= kSameBeat;
    });
    if (moved == events.end())
        return false;
    if (to)
        moved->beatPosition = *to;
    else
        events.erase(moved);
    return extension_lanes::setEvents(clipId, kLaneId, tidied(std::move(events)),
                                      to ? "Move Articulation" : "Remove Articulation");
}

bool moveEnd(ClipId clipId, double start, double to) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    const auto* lane = clip != nullptr ? laneOf(*clip) : nullptr;
    if (lane == nullptr || to <= start + kSameBeat)
        return false;
    const bool there = std::ranges::any_of(*lane, [&](const ExtensionLaneEvent& event) {
        return !isEnd(event) && std::abs(event.beatPosition - start) <= kSameBeat;
    });
    return there &&
           extension_lanes::setEvents(
               clipId, kLaneId,
               ended(*lane, start, to, ClipOperations::getMidiVisibleRange(*clip).endBeat()),
               "Resize Articulation");
}

bool setNotes(ClipId clipId, const std::vector<EventId>& noteIds, const juce::String& name) {
    if (noteIds.empty())
        return false;
    CompoundOperationScope scope("Set Note Articulation");
    bool set = true;
    for (const auto id : noteIds)
        set = extension_lanes::setNoteData(clipId, id, kLaneId,
                                           name.isEmpty() ? juce::var() : juce::var(name),
                                           "Set Note Articulation") &&
              set;
    return set;
}

bool setTrackSet(TrackId trackId, const ArticulationSet& set,
                 const std::map<juce::String, juce::String>& renames) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (track == nullptr)
        return false;

    CompoundOperationScope scope("Edit Articulations");
    auto& undo = UndoManager::getInstance();
    undo.executeCommand(std::make_unique<SetTrackArticulationsCommand>(
        *track, set, chosenSource(*track), "Edit Articulations"));
    for (auto& rename : clipRenames(trackId, renames))
        undo.executeCommand(std::move(rename));
    return true;
}

std::vector<std::unique_ptr<UndoableCommand>> clipRenames(
    TrackId trackId, const std::map<juce::String, juce::String>& renames) {
    std::vector<std::unique_ptr<UndoableCommand>> commands;
    if (renames.empty())
        return commands;
    auto& clips = ClipManager::getInstance();
    for (const auto clipId : clips.getClipsOnTrack(trackId)) {
        const auto* clip = clips.getClip(clipId);
        if (clip == nullptr || !clip->isMidi())
            continue;
        auto before = clip->midiEventState();
        auto after = before;
        if (renameIn(after, renames))
            commands.push_back(std::make_unique<SetMidiEventStateCommand>(
                clipId, std::move(before), std::move(after), "Rename Articulation"));
    }
    return commands;
}

bool setTrackSource(TrackId trackId, const StateSource& source) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (track == nullptr)
        return false;
    return UndoManager::getInstance().executeCommand(std::make_unique<SetTrackArticulationsCommand>(
        *track, track->articulationSet, source, "Set Articulation Source"));
}

void followRacks() {
    static RackFollower follower;
}

}  // namespace magda::articulations
