// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ClipArticulations.hpp
 * @brief The articulations a MIDI clip chooses by name, and what playback sends for them (#3885).
 *
 * Message thread only. A clip stores names: on its articulation lane, each held until the next
 * event, where an empty name holds nothing, and on a note that has one of its own. The track says
 * what a name means: its articulation set, or the named states of one device on it. A name the
 * track does not know sends nothing.
 */
#pragma once

#include <juce_core/juce_core.h>

#include <map>
#include <optional>
#include <vector>

#include "ArticulationSet.hpp"
#include "ClipInfo.hpp"
#include "GeneratedMidiEvent.hpp"
#include "TrackInfo.hpp"
#include "TypeIds.hpp"

namespace magda::articulations {

/// The lane's id in ClipInfo::extensionLanes and MidiNote::extensionData.
inline constexpr const char* kLaneId = "magda.articulation";

/** @brief One name the lane offers. */
struct Choice {
    juce::String name;
    /// What selects it, as "C#0"; empty for a device's state.
    juce::String detail;
};

/** @brief A device on the track whose named states the lane can use. */
struct StateDevice {
    DeviceId id = INVALID_DEVICE_ID;
    juce::String name;
};

/** @brief The devices in @p track's FX chain that publish named states. */
std::vector<StateDevice> stateDevices(const TrackInfo& track);

/** @brief The device whose states @p track's lane uses, or INVALID_DEVICE_ID for its set. */
DeviceId sourceDevice(const TrackInfo& track);

/** @brief What the lane offers on @p track, in the order the set or the device lists it. */
std::vector<Choice> choicesFor(const TrackInfo& track);

/** @brief The note's own articulation, or empty when it follows the lane. */
juce::String ofNote(const MidiNote& note);

/** @brief What playback adds to @p clip: a message at each beat its articulation changes. */
std::vector<GeneratedMidiEvent> playbackEvents(const ClipInfo& clip);
std::vector<GeneratedMidiEvent> playbackEvents(const ClipInfo& clip, const TrackInfo& track);

/**
 * @brief @p events with @p name held over [from, to).
 *
 * What was held at @p to goes on there, unless the clip's content ends by then at @p end.
 */
std::vector<ExtensionLaneEvent> painted(std::vector<ExtensionLaneEvent> events, double from,
                                        double to, const juce::String& name, double end);

/**
 * @brief @p events with the articulation that starts at @p start held until @p to.
 *
 * @p to is at most where the next one starts. At @p end, the clip's content end, it is held on.
 */
std::vector<ExtensionLaneEvent> ended(std::vector<ExtensionLaneEvent> events, double start,
                                      double to, double end);

// Undoable edits, one step each.

/** @brief Paints @p name over content beats [from, to) of the clip's lane. */
bool paint(ClipId clipId, double from, double to, const juce::String& name);

/** @brief Moves the lane event at content beat @p from to @p to, or deletes it without one. */
bool moveEvent(ClipId clipId, double from, std::optional<double> to);

/** @brief Has the articulation that starts at content beat @p start end at @p to; see ended(). */
bool moveEnd(ClipId clipId, double start, double to);

/** @brief Gives the notes their own articulation, or has them follow the lane when empty. */
bool setNotes(ClipId clipId, const std::vector<EventId>& noteIds, const juce::String& name);

/**
 * @brief Replaces the track's set.
 *
 * @p renames maps an old articulation name to its new one; the track's clips follow it.
 */
bool setTrackSet(TrackId trackId, const ArticulationSet& set,
                 const std::map<juce::String, juce::String>& renames = {});

/** @brief Has the lane use @p device's named states, or the set for INVALID_DEVICE_ID. */
bool setTrackSource(TrackId trackId, DeviceId device);

}  // namespace magda::articulations
