// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipArticulations.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#include "ChainWalk.hpp"
#include "ClipManager.hpp"
#include "ClipOperations.hpp"
#include "ExtensionLaneEdits.hpp"
#include "MidiNoteCommands.hpp"
#include "NamedDeviceStates.hpp"
#include "StateSelectMessage.hpp"
#include "TrackManager.hpp"
#include "TrackPropertyCommands.hpp"
#include "UndoManager.hpp"

namespace magda::articulations {

namespace {

/// Beats this close are one instant: a lane change here applies to the note.
constexpr double kSameBeat = 1.0e-6;

/// The message that selects @p name on @p track, at beat zero.
std::optional<GeneratedMidiEvent> messageFor(const TrackInfo& track, const juce::String& name) {
    GeneratedMidiEvent event;
    if (const auto device = sourceDevice(track); device != INVALID_DEVICE_ID) {
        std::optional<int> number;
        chain_walk::forEachDevice(
            track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
            chain_walk::Pads::Enter, [&](const DeviceInfo& candidate, const ChainNodePath&) {
                if (candidate.id != device)
                    return true;
                const auto states = NamedDeviceStates::getInstance().statesOf(candidate);
                const auto it = std::ranges::find(states, name, &NamedDeviceState::name);
                if (it != states.end())
                    number = it->number;
                return false;
            });
        if (!number || !StateSelectMessage::canAddress(device, *number))
            return std::nullopt;
        event.status = GeneratedMidiEvent::kStateSelect;
        event.data1 = static_cast<std::uint8_t>(*number);
        event.stateDevice = device;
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
    SetTrackArticulationsCommand(const TrackInfo& track, ArticulationSet set, DeviceId device,
                                 juce::String description)
        : trackId_(track.id),
          oldSet_(track.articulationSet),
          newSet_(std::move(set)),
          oldDevice_(track.articulationDevice),
          newDevice_(device),
          description_(std::move(description)) {}

    void execute() override {
        TrackManager::getInstance().setTrackArticulations(trackId_, newSet_, newDevice_);
    }
    void undo() override {
        TrackManager::getInstance().setTrackArticulations(trackId_, oldSet_, oldDevice_);
    }
    juce::String getDescription() const override {
        return description_;
    }

  private:
    TrackId trackId_;
    ArticulationSet oldSet_;
    ArticulationSet newSet_;
    DeviceId oldDevice_;
    DeviceId newDevice_;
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

}  // namespace

std::vector<StateDevice> stateDevices(const TrackInfo& track) {
    std::vector<StateDevice> devices;
    chain_walk::forEachDevice(track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
                              chain_walk::Pads::Enter,
                              [&](const DeviceInfo& device, const ChainNodePath&) {
                                  if (!NamedDeviceStates::getInstance().statesOf(device).empty())
                                      devices.push_back({device.id, device.name});
                              });
    return devices;
}

DeviceId sourceDevice(const TrackInfo& track) {
    if (track.articulationDevice == INVALID_DEVICE_ID)
        return INVALID_DEVICE_ID;
    const auto devices = stateDevices(track);
    const bool there = std::ranges::contains(devices, track.articulationDevice, &StateDevice::id);
    return there ? track.articulationDevice : INVALID_DEVICE_ID;
}

std::vector<Choice> choicesFor(const TrackInfo& track) {
    std::vector<Choice> choices;
    if (const auto device = sourceDevice(track); device != INVALID_DEVICE_ID) {
        chain_walk::forEachDevice(
            track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
            chain_walk::Pads::Enter, [&](const DeviceInfo& candidate, const ChainNodePath&) {
                if (candidate.id == device)
                    for (const auto& state : NamedDeviceStates::getInstance().statesOf(candidate))
                        choices.push_back({state.name, {}});
            });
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
        *track, set, track->articulationDevice, "Edit Articulations"));
    if (renames.empty())
        return true;
    auto& clips = ClipManager::getInstance();
    for (const auto clipId : clips.getClipsOnTrack(trackId)) {
        const auto* clip = clips.getClip(clipId);
        if (clip == nullptr || !clip->isMidi())
            continue;
        auto before = clip->midiEventState();
        auto after = before;
        if (renameIn(after, renames))
            undo.executeCommand(std::make_unique<SetMidiEventStateCommand>(
                clipId, std::move(before), std::move(after), "Rename Articulation"));
    }
    return true;
}

bool setTrackSource(TrackId trackId, DeviceId device) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (track == nullptr)
        return false;
    return UndoManager::getInstance().executeCommand(std::make_unique<SetTrackArticulationsCommand>(
        *track, track->articulationSet, device, "Set Articulation Source"));
}

}  // namespace magda::articulations
