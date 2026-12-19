// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "ChainNodePath.hpp"
#include "DeviceInfo.hpp"

namespace magda::pad_settings {

/// Whether @p paramIndex of a @p pluginId device places its sample, as a slice does.
bool isRegionParameter(const juce::String& pluginId, int paramIndex);

/** @brief What a pad tool changed on the grid. */
struct Changed {
    bool pads = false;
    bool gridModulation = false;  ///< The grid's own macros or modulators.
};

/// Pad @p fromPad's first device's settings, except the sample region, onto every other pad's
/// first device of its kind (#3656): parameters, its own macros and modulators, and the grid's
/// links into it, each pointed at the sibling.
Changed copySettings(DeviceInfo& grid, const ChainNodePath& gridPath, int fromPad);

/// Pad @p pad's voice back to its default parameters, except the sample region, with no
/// macros or modulators of its own and no links from the grid's.
Changed resetSettings(DeviceInfo& grid, const ChainNodePath& gridPath, int pad);

/// copySettings() on the grid at @p gridPath, as one undo step.
void copySettingsToSiblings(const ChainNodePath& gridPath, int fromPad);
/// resetSettings() on the grid at @p gridPath, as one undo step.
void resetPadSettings(const ChainNodePath& gridPath, int pad);

/// The devices after pad @p fromPad's first one replace those after each other pad's first one,
/// as one undo step. False when the pad has none, or there is no other pad with a device.
bool copyEffectsToSiblings(const ChainNodePath& gridPath, int fromPad);

}  // namespace magda::pad_settings
