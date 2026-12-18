// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ExtensionLaneEdits.hpp"

#include <algorithm>

#include "ClipManager.hpp"
#include "MidiNoteCommands.hpp"
#include "UndoManager.hpp"

namespace magda::extension_lanes {

namespace {

bool commit(ClipId clipId, MidiEventState before, MidiEventState after,
            const juce::String& description) {
    if (before == after)
        return true;
    return UndoManager::getInstance().executeCommand(std::make_unique<SetMidiEventStateCommand>(
        clipId, std::move(before), std::move(after), description));
}

}  // namespace

bool setEvents(ClipId clipId, const juce::String& laneId, std::vector<ExtensionLaneEvent> events,
               const juce::String& description) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isMidi())
        return false;

    for (auto& event : events)
        event.value = event.value.clone();
    std::ranges::stable_sort(events, {}, &ExtensionLaneEvent::beatPosition);

    auto before = clip->midiEventState();
    auto after = before;
    if (events.empty())
        after.extensionLanes.erase(laneId);
    else
        after.extensionLanes[laneId] = std::move(events);
    return commit(clipId, std::move(before), std::move(after), description);
}

bool setNoteData(ClipId clipId, EventId noteId, const juce::String& laneId, const juce::var& value,
                 const juce::String& description) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isMidi())
        return false;

    auto before = clip->midiEventState();
    auto after = before;
    const auto note = std::ranges::find(after.notes, noteId, &MidiNote::id);
    if (note == after.notes.end())
        return false;

    if (value.isVoid())
        note->extensionData.erase(laneId);
    else
        note->extensionData[laneId] = value.clone();
    return commit(clipId, std::move(before), std::move(after), description);
}

}  // namespace magda::extension_lanes
