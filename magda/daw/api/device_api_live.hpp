// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "device_api.hpp"

namespace magda {

/// Builds the catalogue from the internal, compiled, and scanned-plugin
/// registries, and resolves live devices through TrackManager::getInstance().
class DeviceApiLive : public DeviceApi {
  public:
    using DeviceApi::getCatalog;
    std::vector<DeviceCatalogEntry> getCatalog(CatalogFormats formats) const override;
    std::optional<DeviceCatalogEntry> findCatalogEntry(
        const juce::String& catalogId) const override;
    const DeviceInfo* getDevice(const ChainNodePath& devicePath) const override;
    std::vector<DeviceParameter> getDeviceParameters(
        const ChainNodePath& devicePath) const override;
    std::vector<DevicePresetEntry> getDevicePresets(const ChainNodePath& devicePath) const override;
    ApplyDevicePresetResult applyPreset(const ChainNodePath& devicePath,
                                        const juce::String& presetId) override;
    SaveDevicePresetResult savePreset(const ChainNodePath& devicePath, const juce::String& name,
                                      const juce::String& category, bool overwrite) override;
    SaveDevicePresetResult saveStateToFile(const ChainNodePath& devicePath,
                                           const juce::File& file) override;
    ApplyDevicePresetResult loadStateFromFile(const ChainNodePath& devicePath,
                                              const juce::File& file) override;
    ReplaceDeviceResult replaceDevice(
        const ChainNodePath& devicePath, const juce::String& catalogId,
        const std::optional<juce::String>& presetId = std::nullopt) override;

    DeviceId addDevice(const ChainNodePath& parentPath, const juce::String& catalogId,
                       int index) override;
    bool removeDevice(const ChainNodePath& devicePath) override;
    bool moveDevice(const ChainNodePath& devicePath, int toIndex) override;
    ChainId createPad(const ChainNodePath& gridPath, int padIndex) override;
    DeviceId setPadVoice(const ChainNodePath& gridPath, int padIndex,
                         const juce::String& catalogId) override;
    DeviceId setPadSample(const ChainNodePath& gridPath, int padIndex,
                          const juce::String& samplePath) override;
    bool clearPad(const ChainNodePath& gridPath, int padIndex) override;
    bool swapPads(const ChainNodePath& gridPath, int padA, int padB) override;
    bool updatePad(const ChainNodePath& gridPath, int padIndex, const PadUpdate& update) override;
    bool setDeviceBypassed(const ChainNodePath& devicePath, bool bypassed) override;
    bool updateInsert(const ChainNodePath& devicePath, const InsertUpdate& update) override;
    std::vector<SidechainView> getSidechains(
        std::optional<TrackId> trackId = std::nullopt) const override;
    std::optional<SidechainView> getSidechain(const ChainNodePath& ownerPath) const override;
    SetSidechainResult setSidechain(const ChainNodePath& ownerPath,
                                    const SidechainPatch& patch) override;
    std::optional<float> parameterValueForText(const ChainNodePath& devicePath, int paramIndex,
                                               const juce::String& text) const override;
    bool setDeviceParameter(const ChainNodePath& devicePath, int paramIndex, float value,
                            ParameterAccess access = ParameterAccess::SelectedForAgents) override;
    bool setDeviceParameterConfig(const ChainNodePath& devicePath,
                                  const DeviceParameterConfigUpdate& update) override;
    bool openDeviceEditor(const ChainNodePath& devicePath) override;
    bool closeDeviceEditor(const ChainNodePath& devicePath) override;
    bool isDeviceEditorOpen(const ChainNodePath& devicePath) const override;
    std::optional<std::vector<DeviceReading>> readDeviceTelemetry(
        const ChainNodePath& devicePath) const override;
    std::vector<ModInfo> getDeviceMods(const ChainNodePath& devicePath) const override;
    std::vector<MacroInfo> getDeviceMacros(const ChainNodePath& devicePath) const override;
    ModId createDeviceMod(const ChainNodePath& devicePath, ModType type, LFOWaveform waveform,
                          const juce::String& extensionType) override;
    bool updateDeviceMod(const ChainNodePath& devicePath, ModId modId,
                         const DeviceModUpdate& update) override;
    bool removeDeviceMod(const ChainNodePath& devicePath, ModId modId) override;
    bool linkDeviceMod(const ChainNodePath& devicePath, ModId modId, int parameterIndex,
                       float amount, bool bipolar,
                       ParameterAccess access = ParameterAccess::SelectedForAgents) override;
    bool unlinkDeviceMod(const ChainNodePath& devicePath, ModId modId, int parameterIndex) override;
    bool setDeviceMacroValue(const ChainNodePath& devicePath, int macroIndex, float value) override;
    bool linkDeviceMacro(const ChainNodePath& devicePath, int macroIndex, int parameterIndex,
                         float amount, bool bipolar,
                         ParameterAccess access = ParameterAccess::SelectedForAgents) override;
    bool unlinkDeviceMacro(const ChainNodePath& devicePath, int macroIndex,
                           int parameterIndex) override;
};

}  // namespace magda
