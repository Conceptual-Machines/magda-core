// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <memory>
#include <unordered_map>
#include <vector>

#include "DeviceInfo.hpp"

namespace magda {

/**
 * @brief Scans disk-based plugin presets (.vstpreset, .aupreset) per plugin.
 *
 * Modern VST3 / AU plugins store their factory and user presets as files on
 * disk rather than exposing them through the legacy Programs API. This class
 * walks the OS-defined preset locations for a given plugin and returns a tree
 * suitable for building a PopupMenu.
 *
 * Results are cached per (format, vendor, plugin) and stay valid until
 * `rescan()` is called. The user-writable directory (returned from
 * `getUserPresetDirectory()`) is where new presets saved from MAGDA land.
 */
class PluginPresetScanner {
  public:
    static PluginPresetScanner& getInstance();

    /** Single preset entry (directory or file). */
    struct Entry {
        juce::String name;  // Display name (file basename or folder name)
        juce::File file;    // Empty for folders
        bool isFolder = false;
        std::vector<Entry> children;  // Populated when isFolder
    };

    /** Tree of presets. Top-level entries are direct children of all scan roots
     *  merged together — folders coming from any root with the same name are
     *  collapsed into one entry. */
    struct PresetTree {
        std::vector<Entry> roots;
        bool empty() const {
            return roots.empty();
        }
    };

    /**
     * @brief Returns a cached scan result for the given device.
     *
     * @param device A loaded external plugin device. Internal devices return
     *        an empty tree.
     * @return Tree of presets discovered on disk. Empty if no presets exist.
     */
    const PresetTree& getPresets(const DeviceInfo& device);

    /**
     * @brief Force a rescan for the given plugin identity. Cheap (a few
     *        directory listings); safe to call from the message thread.
     */
    void rescan(const DeviceInfo& device);

    /**
     * @brief The user-writable directory where MAGDA writes new presets for
     *        this plugin. Created on demand (only when actually written to).
     */
    static juce::File getUserPresetDirectory(const DeviceInfo& device);

    /**
     * @brief Filesystem extension expected for the device's plugin format
     *        (".vstpreset", ".aupreset", or empty for unsupported formats).
     */
    static juce::String getPresetExtension(const DeviceInfo& device);

    /**
     * @brief Whether @p file is a preset @p device's plugin can load (#1329).
     *
     * Its format's file, and, where the file names the plugin it was saved from, this one.
     */
    static bool presetFitsDevice(const juce::File& file, const DeviceInfo& device);

    /** @brief The plug-in @p file names, for an error: a VST3 class id or AU codes, else empty. */
    static juce::String describePresetOwner(const juce::File& file);

    /**
     * @brief All directories (user + system) scanned for the device. Useful
     *        for exposing a "Reveal in Finder" action for the user dir.
     */
    static std::vector<juce::File> getScanRoots(const DeviceInfo& device);

    /** @brief The merged tree of @p directories' presets; a name an earlier directory holds wins.
     */
    static PresetTree scanDirectories(const std::vector<juce::File>& directories,
                                      const juce::String& extension);

  private:
    PluginPresetScanner() = default;

    static juce::String makeCacheKey(const DeviceInfo& device);
    PresetTree scanPlugin(const DeviceInfo& device) const;

    std::unordered_map<std::string, PresetTree> cache_;
};

}  // namespace magda
