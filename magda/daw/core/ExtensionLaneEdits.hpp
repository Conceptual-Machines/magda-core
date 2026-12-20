// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ExtensionLaneEdits.hpp
 * @brief Undoable edits to the data an extension keeps in a MIDI clip (#3639).
 *
 * Message thread only. Values are copied deep, so a caller's later change to its own var never
 * reaches the clip or the undo history.
 */
#pragma once

#include <juce_core/juce_core.h>

#include <vector>

#include "core/ClipInfo.hpp"
#include "core/ClipTypes.hpp"

namespace magda::extension_lanes {

/** @brief Replaces one lane's events in a clip. False when the clip is not a MIDI clip. */
bool setEvents(ClipId clipId, const juce::String& laneId, std::vector<ExtensionLaneEvent> events,
               const juce::String& description);

/** @brief Sets a note's data for a lane, or clears it with a void value. False when not found. */
bool setNoteData(ClipId clipId, EventId noteId, const juce::String& laneId, const juce::var& value,
                 const juce::String& description);

}  // namespace magda::extension_lanes
