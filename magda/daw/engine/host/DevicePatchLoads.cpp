// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DevicePatchLoads.hpp"

#include <functional>
#include <set>
#include <vector>

#include "../../audio/faust/FaustModelEdits.hpp"
#include "../../audio/plugins/DevicePatchCompiler.hpp"
#include "../../audio/plugins/DeviceStateHydration.hpp"
#include "../../audio/plugins/engine/EngineDeviceFactory.hpp"
#include "../../core/TrackManager.hpp"

namespace magda::daw::engine_host {

namespace {

using audio::DevicePatchCompiler;

std::vector<ChainNodePath> loadingDevices() {
    std::vector<ChainNodePath> paths;
    TrackManager::getInstance().forEachTrackIncludingMaster([&paths](const TrackInfo& track) {
        for (const auto& found : audio::engine_adapter::devicesInTrack(track))
            if (found.device->loadState == DeviceLoadState::Loading &&
                audio::devicePatchOf(*found.device))
                paths.push_back(found.path);
    });
    return paths;
}

void complete(DeviceInfo& device, const ChainNodePath& path) {
    audio::device_state_hydration::completeReadyDevice(device);
    device.loadState = DeviceLoadState::Loaded;
    faust_edits::finishPresetPatch(path);
}

/// @p prepare runs on each loading device before it is asked whether it is ready.
void completeReadyDevices(const std::function<void(const DeviceInfo&)>& prepare) {
    auto& tracks = TrackManager::getInstance();
    std::set<TrackId> changed;
    for (const auto& path : loadingDevices()) {
        auto* device = tracks.getDeviceInChainByPath(path);
        if (device == nullptr)
            continue;

        prepare(*device);
        if (audio::waitsForPatch(*device))
            continue;

        complete(*device, path);
        changed.insert(path.trackId);
    }

    // The chain rebuilds its slots on this, and the engine publishes a plan.
    for (const auto trackId : changed)
        tracks.notifyTrackDevicesChanged(trackId);
}

}  // namespace

void reconcilePatchLoads() {
    if (DevicePatchCompiler::active() != nullptr)
        completeReadyDevices([](const DeviceInfo&) {});
}

void finishPatchLoads() {
    if (auto* compiler = DevicePatchCompiler::active())
        completeReadyDevices(
            [compiler](const DeviceInfo& device) { compiler->compileNow(device); });
}

}  // namespace magda::daw::engine_host
