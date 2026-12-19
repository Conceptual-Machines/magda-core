// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file PluginBrowserIcons.hpp
 * @brief The type icon a browser entry or category folder shows, here and in the add menu.
 */

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

#include "PluginBrowserOrder.hpp"
#include "core/RackDevices.hpp"

namespace magda::daw::ui {

enum class BrowserIcon { Instrument, AudioFx, Midi, Rack, MultibandRack };
inline constexpr std::size_t kBrowserIconCount = 5;

inline bool isRackBrowserEntry(const PluginBrowserInfo& plugin) {
    return plugin.category == kRackBrowserCategory;
}

inline bool isMultibandRackBrowserEntry(const PluginBrowserInfo& plugin) {
    return plugin.uniqueId == magda::kMultibandRackDeviceId ||
           plugin.parentId == magda::kMultibandRackDeviceId;
}

inline BrowserIcon browserIconFor(const PluginBrowserInfo& plugin) {
    if (isRackBrowserEntry(plugin))
        return isMultibandRackBrowserEntry(plugin) ? BrowserIcon::MultibandRack : BrowserIcon::Rack;
    if (effectiveSubcategoryForPlugin(plugin) == "MIDI")
        return BrowserIcon::Midi;
    return effectiveIsInstrument(plugin) ? BrowserIcon::Instrument : BrowserIcon::AudioFx;
}

/** @brief @p icon tinted in the active theme's secondary text colour. */
std::unique_ptr<juce::Drawable> loadBrowserIcon(BrowserIcon icon);

}  // namespace magda::daw::ui
