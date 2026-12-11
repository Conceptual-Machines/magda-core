// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <string>
#include <vector>

#include "PluginPresetScanner.hpp"

namespace magda {

/** @brief A preset a device's header loads: a MAGDA preset or a plug-in preset file (#3598). */
struct DevicePresetChoice {
    juce::String name;
    /// "Bass/Reese", by the media library's category rule; empty when nothing names one.
    std::string category;
    /// A MAGDA preset's path under the device's folder, without extension; empty for a file.
    juce::String magdaPath;
    juce::File pluginFile;
    /// A plug-in preset's path in its preset folders, as "Leads/Init"; DeviceInfo::presetName.
    juce::String pluginPath;
};

/**
 * @brief The .mps presets under @p magdaDirs and the plug-in's @p pluginFiles, by category and then
 * name, MAGDA's first where both name one. An earlier folder wins a path both hold.
 */
std::vector<DevicePresetChoice> devicePresetEntries(
    const std::vector<juce::File>& magdaDirs,
    const std::vector<PluginPresetScanner::Entry>& pluginFiles);

/** @brief The entry DeviceInfo::presetName @p presetName names; a MAGDA preset wins a tie. */
std::optional<size_t> findDevicePreset(const std::vector<DevicePresetChoice>& entries,
                                       const juce::String& presetName);

/** @brief The entry @p step away from @p current in its category, wrapping; the first or last
 * entry when nothing is current. */
std::optional<size_t> steppedDevicePreset(const std::vector<DevicePresetChoice>& entries,
                                          std::optional<size_t> current, int step);

}  // namespace magda
