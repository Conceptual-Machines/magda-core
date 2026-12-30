// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "MonitorCorrectionButton.hpp"

#include <BinaryData.h>

#include <algorithm>
#include <memory>

#include "audio/plugins/InternalPluginRegistry.hpp"
#include "core/StringTable.hpp"
#include "core/TrackCommands.hpp"
#include "core/UndoManager.hpp"

namespace magda {

MonitorCorrectionButton::MonitorCorrectionButton()
    : SvgButton("Monitor Correction", BinaryData::monitor_correction_svg,
                BinaryData::monitor_correction_svgSize) {
    setBorderColor(ActiveTheme::BORDER);
    setNormalBackgroundColor(ActiveTheme::SURFACE);
    setTintedChip(ActiveTheme::DEVICE_GREEN);
    setStateColourReplacement(juce::Colour(0xFFB3B3B3), ActiveTheme::ICON_NEUTRAL,
                              ActiveTheme::DEVICE_GREEN);
    setIconPadding(3.0f);
    setVisible(false);
    onClick = [this] { toggleBypass(); };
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

void MonitorCorrectionButton::toggleBypass() {
    const auto path = devicePath();
    if (const auto* device = TrackManager::getInstance().getDeviceInChainByPath(path))
        UndoManager::getInstance().executeCommand(
            std::make_unique<SetDeviceBypassedCommand>(path, !device->bypassed));
}

void MonitorCorrectionButton::sync() {
    const auto* device = TrackManager::getInstance().getDeviceInChainByPath(devicePath());
    if (device != nullptr) {
        setActive(!device->bypassed);
        setTooltip(tr(device->bypassed ? "mixer.monitor_correction_off.tooltip"
                                       : "mixer.monitor_correction_on.tooltip"));
    }
    if (isVisible() == (device != nullptr))
        return;
    setVisible(device != nullptr);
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
