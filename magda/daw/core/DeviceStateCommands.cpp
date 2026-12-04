// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DeviceStateCommands.hpp"

#include <utility>

#include "../audio/plugins/MagdaDevice.hpp"
#include "../engine/AudioEngine.hpp"
#include "DeviceState.hpp"
#include "ProjectManager.hpp"
#include "RestoreCommands.hpp"
#include "TrackManager.hpp"
#include "audio/plugins/DeviceStateDocument.hpp"

namespace magda {

AuthoredStateCommand::AuthoredStateCommand(ChainNodePath devicePath)
    : devicePath_(std::move(devicePath)) {}

std::optional<EditForm> AuthoredStateCommand::editForm() const {
    if (!didMutate())
        return EditForm{};
    const auto path = devicePathParam(devicePath_);
    if (path.isVoid())
        return std::nullopt;
    return setterForm("devices.setAuthoredState",
                      editParams({{"devicePath", path}, {"state", afterState()}}),
                      editParams({{"devicePath", path}, {"state", beforeState()}}));
}

juce::String AuthoredStateCommand::captureState() {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath_);
    return device != nullptr ? device->pluginState : juce::String();
}

void AuthoredStateCommand::restoreState(const juce::String& state) {
    TrackManager::getInstance().setDeviceAuthoredState(devicePath_, state);
    ProjectManager::getInstance().markDirty();
}

SetDeviceAuthoredStateCommand::SetDeviceAuthoredStateCommand(ChainNodePath devicePath,
                                                             juce::String state)
    : AuthoredStateCommand(std::move(devicePath)), state_(std::move(state)) {}

bool SetDeviceAuthoredStateCommand::canExecute() const {
    return TrackManager::getInstance().getDeviceInChainByPath(devicePath_) != nullptr;
}

void SetDeviceAuthoredStateCommand::performAction() {
    restoreState(state_);
}

LoadImpulseResponseCommand::LoadImpulseResponseCommand(ChainNodePath devicePath,
                                                       juce::String irName,
                                                       juce::MemoryBlock irData)
    : AuthoredStateCommand(std::move(devicePath)),
      irName_(std::move(irName)),
      irData_(std::move(irData)) {}

juce::String LoadImpulseResponseCommand::getDescription() const {
    return "Load Impulse Response";
}

bool LoadImpulseResponseCommand::canExecute() const {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath_);
    if (device == nullptr || irData_.getSize() == 0)
        return false;

    // The same preconditions updateDeviceAuthoredState() enforces, checked
    // here so a refused edit is refused BEFORE SnapshotCommand marks the
    // command executed and the UndoManager records a dirty no-op undo step.
    // The device id is a literal for the same layering reason as the property
    // names below: core must not include a concrete device header.
    if (device->format != PluginFormat::Internal || device->pluginId != "magda_convolution")
        return false;
    return !device_state::isFutureDeviceState(device->pluginState);
}

void LoadImpulseResponseCommand::performAction() {
    // The convolution device's own state property names
    // (MagdaConvolutionPlugin::StateIDs). Spelled out here because core must
    // not include a concrete device header; the spellings are a frozen
    // persistence surface either way - they are the retired device's,
    // and saved projects carry them.
    static const juce::Identifier irNameProp("name");
    static const juce::Identifier irFileDataProp("irFileData");

    TrackManager::getInstance().updateDeviceAuthoredState(
        devicePath_, [this](device_state::Doc& doc) {
            doc.root.props.set(irNameProp, irName_);
            doc.root.props.set(irFileDataProp, juce::var(irData_));
        });
    ProjectManager::getInstance().markDirty();
}

void projectAuthoredStateToDevice(daw::audio::MagdaDevice& device, const juce::String& docText,
                                  const juce::String& deviceType) {
    // An empty snapshot is still a state: "nothing authored". Project a bare
    // root so a device whose contract reads absence as none (a convolution's
    // impulse response) actually unloads, rather than the model saying the edit
    // was undone while the engine keeps playing it.
    const auto state = daw::audio::normaliseDeviceState(docText);
    const auto result = device.restoreState(state ? state->document.root : sdk::StateNode{});
    if (!result.ok)
        juce::Logger::writeToLog("[device] " + deviceType +
                                 " refused its saved state: " + juce::String(result.message));
}

void projectAuthoredStateToRenderedDevice(const AudioEngine& engine,
                                          const ChainNodePath& devicePath) {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath);
    if (auto rendered = engine.renderedDevice(devicePath); rendered != nullptr && device != nullptr)
        projectAuthoredStateToDevice(*rendered, device->pluginState, device->pluginId);
}

bool writeDeviceSettings(const ChainNodePath& devicePath, const juce::NamedValueSet& settings) {
    const bool changed = TrackManager::getInstance().updateDeviceAuthoredState(
        devicePath, [&settings](device_state::Doc& doc) {
            for (int i = 0; i < settings.size(); ++i)
                doc.root.props.set(settings.getName(i), settings.getValueAt(i));
        });
    if (changed)
        ProjectManager::getInstance().markDirty();

    return changed;
}

}  // namespace magda
