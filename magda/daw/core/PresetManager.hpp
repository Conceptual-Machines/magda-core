// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <unordered_map>
#include <vector>

#include "DeviceInfo.hpp"
#include "ModInfo.hpp"
#include "RackInfo.hpp"
#include "TrackInfo.hpp"
#include "TypeIds.hpp"

namespace magda {

/**
 * @brief Manages saving and loading of FX chain, rack, and device presets
 *
 * Presets are stored as JSON files in the user's presets directory:
 * - Chains: ~/Documents/MAGDA/Presets/Chains/
 * - Racks: ~/Documents/MAGDA/Presets/Racks/
 * - Devices: ~/Documents/MAGDA/Presets/Devices/
 *
 * The factory presets in paths::factoryPresetsDir() list and load beside them, read-only; a user
 * preset at the same path wins.
 */
class PresetManager {
  public:
    PresetManager(const PresetManager&) = delete;
    PresetManager& operator=(const PresetManager&) = delete;

    static PresetManager& getInstance();

    /** @brief Told when a rack preset is saved, deleted or renamed, on the thread that did it. */
    class Listener {
      public:
        virtual ~Listener() = default;
        virtual void rackPresetsChanged() = 0;
    };
    void addListener(Listener* listener) {
        listeners_.add(listener);
    }
    void removeListener(Listener* listener) {
        listeners_.remove(listener);
    }

    // ========================================================================
    // Preset Directories
    // ========================================================================

    /**
     * @brief Get the root presets directory
     * @return ~/Documents/MAGDA/Presets/
     */
    static juce::File getPresetsDirectory();

    /**
     * @brief Get the chains presets directory
     */
    juce::File getChainsDirectory() const;

    /**
     * @brief Get the racks presets directory
     */
    juce::File getRacksDirectory() const;

    /**
     * @brief Get the devices presets directory
     */
    juce::File getDevicesDirectory() const;

    /**
     * @brief Get the LFO curve presets directory
     */
    juce::File getCurvesDirectory() const;

    // ========================================================================
    // Chain Presets
    // ========================================================================

    /**
     * @brief Save a track's chain (all devices and racks) as a preset
     * @param chainElements The chain elements from a TrackInfo
     * @param presetName Name for the preset file
     * @return true on success, false on error
     */
    bool saveChainPreset(const std::vector<ChainElement>& chainElements,
                         const juce::String& presetName);

    /**
     * @brief Save a complete track-chain preset.
     *
     * In addition to the main FX tree this preserves the post-FX section,
     * track-level modulators/macros, routing, and mixer settings. The legacy
     * chain-only overload remains for callers that only own a fragment.
     */
    bool saveChainPreset(const TrackInfo& track, const juce::String& presetName);

    /**
     * @brief Load a chain preset
     * @param presetName Name of the preset file
     * @param outChainElements Output chain elements
     * @return true on success, false on error
     */
    bool loadChainPreset(const juce::String& presetName,
                         std::vector<ChainElement>& outChainElements);

    /** @brief Load the chain of the track preset at @p source, in the library or not (#3795). */
    bool loadChainPresetFile(const juce::File& source, std::vector<ChainElement>& outChainElements);

    /**
     * @brief Get list of available chain presets
     */
    juce::StringArray getChainPresets() const;

    /** Safe, path-free metadata exposed to remote clients. */
    struct TrackPresetMetadata {
        juce::String id;
        juce::String name;
        juce::String category;
    };

    /** A loaded preset. Legacy chain-only files are promoted to a media track. */
    struct TrackPreset {
        TrackInfo track;
        bool hasTrackSettings = false;
    };

    std::vector<TrackPresetMetadata> getTrackPresetMetadata() const;

    /** Resolve an opaque id returned by getTrackPresetMetadata(). */
    bool loadTrackPresetById(const juce::String& presetId, TrackPreset& outPreset);

    /**
     * @brief Load the track preset at @p source, in the library or not (#3795).
     *
     * A file outside the library leaves chainPresetName empty, as for racks.
     */
    bool loadTrackPresetFile(const juce::File& source, TrackPreset& outPreset);

    /** @brief Delete a chain preset file (and its media DB row). */
    bool deleteChainPreset(const juce::String& presetName);

    /** @brief Rename a chain preset. Fails if the destination already exists. */
    bool renameChainPreset(const juce::String& oldName, const juce::String& newName);

    // ========================================================================
    // Rack Presets
    // ========================================================================

    /**
     * @brief Save a rack configuration as a preset
     * @param rack The rack to save
     * @param presetName Name for the preset file
     * @return true on success, false on error
     */
    bool saveRackPreset(const RackInfo& rack, const juce::String& presetName);

    /**
     * @brief Load a rack preset
     * @param presetName Name of the preset file
     * @param outRack Output rack info
     * @return true on success, false on error
     */
    bool loadRackPreset(const juce::String& presetName, RackInfo& outRack);

    /**
     * @brief Load the rack preset at @p source, in the library or not (#3794).
     *
     * A file outside the library leaves presetName empty: overwriting "the current preset" would
     * otherwise write to a library preset of the same name.
     */
    bool loadRackPresetFile(const juce::File& source, RackInfo& outRack);

    /**
     * @brief Get list of available rack presets
     */
    juce::StringArray getRackPresets() const;

    /** @brief Whether rack preset @p presetName holds a multiband rack, read without loading it. */
    bool isMultibandRackPreset(const juce::String& presetName) const;

    /** @brief Delete a rack preset file (and its media DB row). */
    bool deleteRackPreset(const juce::String& presetName);

    /** @brief Rename a rack preset. Fails if the destination already exists. */
    bool renameRackPreset(const juce::String& oldName, const juce::String& newName);

    // ========================================================================
    // Device Presets
    // ========================================================================

    /**
     * @brief Save a device configuration as a preset.
     *
     * Saved into Devices/<plugin folder>/<presetName>.mps. The plugin folder
     * is derived from device.name. presetName may contain forward slashes to
     * place the preset in a subfolder (e.g. "Bass/Reese 808").
     */
    bool saveDevicePreset(const DeviceInfo& device, const juce::String& presetName);

    /**
     * @brief Load a device preset by plugin folder + relative preset path.
     *
     * @param pluginFolder The plugin's folder name (typically device.name)
     * @param presetRelativePath Relative path within that folder, no extension
     *                           (e.g. "Init Patch" or "Bass/Reese 808")
     */
    bool loadDevicePreset(const juce::String& pluginFolder, const juce::String& presetRelativePath,
                          DeviceInfo& outDevice);

    /**
     * @brief Load the device preset at @p source, in the library or not (#3794).
     *
     * Only a file in @p pluginFolder's own library folder keeps a preset name, as for racks.
     */
    bool loadDevicePresetFile(const juce::String& pluginFolder, const juce::File& source,
                              DeviceInfo& outDevice);

    /**
     * @brief List device presets for a single plugin, returned as forward-slash
     *        relative paths sans extension (e.g. ["Init Patch", "Bass/Reese 808"]).
     *        Sorted: directories first, then files, alphabetical.
     */
    juce::StringArray getDevicePresets(const juce::String& pluginFolder) const;

    /** Safe, path-free metadata for MAGDA device-state presets. */
    struct DevicePresetMetadata {
        juce::String id;
        juce::String name;
        juce::String category;
    };

    std::vector<DevicePresetMetadata> getDevicePresetMetadata(
        const juce::String& pluginFolder) const;

    /** @brief The metadata of the preset at @p presetRelativePath, user or factory, if it exists.
     */
    std::optional<DevicePresetMetadata> findDevicePresetMetadata(
        const juce::String& pluginFolder, const juce::String& presetRelativePath) const;

    /** Resolve an opaque id returned by getDevicePresetMetadata(). */
    bool loadDevicePresetById(const juce::String& pluginFolder, const juce::String& presetId,
                              DeviceInfo& outDevice);

    /** @brief The Devices/<pluginFolder>/ directory. Created lazily on save. */
    juce::File getDevicePluginDirectory(const juce::String& pluginFolder) const;

    /** @brief Write @p device as an .mps at @p target, outside the library and the media DB. */
    bool writeDevicePresetFile(const DeviceInfo& device, const juce::File& target);

    /** @brief Read the .mps at @p source; getLastError() says why when it fails. */
    bool readDevicePresetFile(const juce::File& source, DeviceInfo& outDevice);

    /** @brief The factory presets' Devices/<pluginFolder>/ directory. */
    juce::File getFactoryDevicePluginDirectory(const juce::String& pluginFolder) const;

    /** @brief Delete a device preset file (and its media DB row). */
    bool deleteDevicePreset(const juce::String& pluginFolder,
                            const juce::String& presetRelativePath);

    /** @brief Rename a device preset. Fails if the destination already exists. */
    bool renameDevicePreset(const juce::String& pluginFolder, const juce::String& oldRelativePath,
                            const juce::String& newRelativePath);

    // ========================================================================
    // Default Device Presets (#3311)
    // ========================================================================

    /**
     * @brief The patch a new copy of a device opens with.
     *
     * Stored as Defaults/<plugin folder>.mps, outside Devices/, so it never
     * lists among the named presets or in the browser.
     */
    juce::File getDefaultDevicePresetFile(const juce::String& pluginFolder) const;

    bool hasDefaultDevicePreset(const juce::String& pluginFolder) const;

    /** @brief Save @p device as its plugin's default, replacing any earlier one. */
    bool saveDefaultDevicePreset(const DeviceInfo& device);

    /** @brief Load the default for @p pluginFolder. The result carries no preset name. */
    bool loadDefaultDevicePreset(const juce::String& pluginFolder, DeviceInfo& outDevice);

    // ========================================================================
    // Curve Presets
    // ========================================================================

    bool saveCurvePreset(const std::vector<CurvePointData>& points, const juce::String& presetName);
    bool loadCurvePreset(const juce::String& presetName, std::vector<CurvePointData>& outPoints);
    juce::StringArray getCurvePresets() const;

    // ========================================================================
    // Preset Classification
    // ========================================================================

    /**
     * @brief A .mps preset file resolved into the components the load APIs need.
     *
     * For Chain/Rack, `name` is the relative preset name (forward-slash,
     * no extension) accepted by loadChainPreset / loadRackPreset. For Device,
     * `pluginFolder` is the first segment under Devices/ and `name` is the
     * remaining relative path accepted by loadDevicePreset.
     *
     * A preset outside the library has its path in `file`; `name` is then only a label.
     */
    struct PresetRef {
        enum class Kind { Chain, Rack, Device, Curve };
        Kind kind{};
        juce::String name;
        juce::String pluginFolder;  // device only; empty for chain/rack
        juce::File file{};          // only for a preset outside the library

        bool inLibrary() const {
            return file == juce::File();
        }
    };

    /**
     * @brief Classify a .mps file living under the presets tree.
     *
     * Returns nullopt when the file is not a .mps, sits outside
     * Chains/Racks/Devices, or is a device preset not nested under a plugin
     * folder (and so cannot be addressed by loadDevicePreset).
     */
    std::optional<PresetRef> classifyPresetFile(const juce::File& file) const;

    /** @brief What a preset file says it holds. */
    struct PresetFileContent {
        PresetRef::Kind kind{};
        juce::String pluginId;  // device only
    };

    /** @brief Reads what the .mps at @p file holds, wherever it is; nullopt for any other file. */
    static std::optional<PresetFileContent> readPresetFileContent(const juce::File& file);

    // ========================================================================
    // Suggested Preset Names
    // ========================================================================
    //
    // External producers (the AI sound-design agent, future preset-import
    // flows) can stash a default name keyed by DeviceId so the next save
    // dialog on that device pre-fills it. Transient session state only,
    // never serialized.

    void setSuggestedPresetName(DeviceId deviceId, const juce::String& name);
    juce::String getSuggestedPresetName(DeviceId deviceId) const;
    void clearSuggestedPresetName(DeviceId deviceId);

    // ========================================================================
    // Error Handling
    // ========================================================================

    /**
     * @brief Get last error message
     */
    const juce::String& getLastError() const {
        return lastError_;
    }

  private:
    PresetManager();
    ~PresetManager() = default;

    /**
     * @brief Ensure a directory exists, creating it if necessary
     */
    bool ensureDirectoryExists(const juce::File& directory);

    /**
     * @brief Get list of preset files in a directory
     */
    static juce::StringArray getPresetList(const juce::File& directory);

    void notifyRackPresetsChanged();

    juce::String lastError_;
    juce::ListenerList<Listener> listeners_;
    std::unordered_map<DeviceId, juce::String> suggestedNames_;
};

}  // namespace magda
