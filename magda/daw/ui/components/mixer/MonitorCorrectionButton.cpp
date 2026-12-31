// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MonitorCorrectionButton.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <memory>

#include "audio/plugins/InternalPluginRegistry.hpp"
#include "audio/plugins/MonitorCorrectionPlugin.hpp"
#include "core/StringTable.hpp"
#include "core/TrackCommands.hpp"
#include "core/UndoManager.hpp"

namespace magda {

MonitorCorrectionButton::MonitorCorrectionButton(WithoutDevice withoutDevice)
    : SvgButton("Monitor Correction", BinaryData::monitor_correction_svg,
                BinaryData::monitor_correction_svgSize),
      withoutDevice_(withoutDevice) {
    setBorderColor(ActiveTheme::BORDER);
    setNormalBackgroundColor(ActiveTheme::SURFACE);
    setTintedChip(ActiveTheme::DEVICE_GREEN);
    setStateColourReplacement(juce::Colour(0xFFB3B3B3), ActiveTheme::ICON_NEUTRAL,
                              ActiveTheme::DEVICE_GREEN);
    setIconPadding(3.0f);
    setVisible(false);
    onClick = [this] { clickedByUser(); };
    TrackManager::getInstance().addListener(this);
    sync();
}

MonitorCorrectionButton::~MonitorCorrectionButton() {
    TrackManager::getInstance().removeListener(this);
}

ChainNodePath MonitorCorrectionButton::devicePath() {
    const auto* master = TrackManager::getInstance().getTrack(MASTER_TRACK_ID);
    if (master == nullptr)
        return {};
    const auto& elements = master->chain.postFxChainElements;
    const auto found = std::ranges::find_if(elements, [](const auto& element) {
        return daw::audio::internalPluginHasTag(element.device.pluginId, "monitor-correction");
    });
    return found != elements.end() ? ChainNodePath::postFxDevice(MASTER_TRACK_ID, found->device.id)
                                   : ChainNodePath{};
}

void MonitorCorrectionButton::clickedByUser() {
    auto& undo = UndoManager::getInstance();
    const auto path = devicePath();
    if (const auto* device = TrackManager::getInstance().getDeviceInChainByPath(path)) {
        undo.executeCommand(std::make_unique<SetDeviceBypassedCommand>(path, !device->bypassed));
        return;
    }
    DeviceInfo device;
    device.name = "Monitor Correction";
    device.manufacturer = "MAGDA";
    device.pluginId = daw::audio::MonitorCorrectionPlugin::xmlTypeName;
    device.deviceType = DeviceType::Effect;
    device.format = PluginFormat::Internal;
    undo.executeCommand(std::make_unique<AddDeviceByPathCommand>(
        ChainNodePath::postFxSection(MASTER_TRACK_ID), device));
}

void MonitorCorrectionButton::sync() {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath());
    const bool on = device != nullptr && !device->bypassed;
    setActive(on);
    const bool adds = device == nullptr && withoutDevice_ == WithoutDevice::Add;
    setTooltip(tr(adds ? "mixer.monitor_correction_add.tooltip"
                  : on ? "mixer.monitor_correction_on.tooltip"
                       : "mixer.monitor_correction_off.tooltip"));
    const bool shown = device != nullptr || adds;
    if (isVisible() == shown)
        return;
    setVisible(shown);
    if (onShownChanged)
        onShownChanged();
}

void MonitorCorrectionButton::tracksChanged() {
    sync();
}

void MonitorCorrectionButton::trackDevicesChanged(TrackId trackId) {
    if (trackId == MASTER_TRACK_ID)
        sync();
}

void MonitorCorrectionButton::devicePropertyChanged(const ChainNodePath& devicePath) {
    if (devicePath.trackId == MASTER_TRACK_ID)
        sync();
}

}  // namespace magda
