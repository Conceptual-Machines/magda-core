// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <vector>

namespace magda::inspector_sections {

enum class Inspector { Track, Master, Clip, Device };

/// Every section the user can hide, in the order its inspector shows it.
enum class Section {
    TrackRouting,
    TrackFx,
    TrackSends,
    TrackMods,
    TrackMacros,
    TrackClips,
    TrackArticulations,
    MasterOutput,
    MasterRouting,
    MasterFx,
    MasterLatency,
    MasterMods,
    MasterMacros,
    ClipPosition,
    ClipMix,
    ClipWarp,
    ClipPitch,
    ClipFades,
    ClipTimeBend,
    ClipLabels,
    ClipLaunch,
    DeviceMods,
    DeviceMacros,
    DeviceAbout,
};

/** @brief The sections of @p inspector, in the order it shows them. */
std::vector<Section> sectionsOf(Inspector inspector);

/// The section's title, translated.
juce::String title(Section section);

/// The id the preferences store, such as "track.sends".
juce::String storedId(Section section);

/**
 * @brief Whether the user lets @p section show, for every item its inspector shows (#3890).
 *
 * A section that does not apply to the selected item stays hidden either way.
 */
bool isShown(Section section);

/// Show or hide a section, and save the choice in the preferences.
void setShown(Section section, bool shown);

/// Bring back every hidden section of @p inspector, and save the choice.
void showAll(Inspector inspector);

/// The hidden sections of @p inspector, in order.
std::vector<Section> hiddenIn(Inspector inspector);

}  // namespace magda::inspector_sections
