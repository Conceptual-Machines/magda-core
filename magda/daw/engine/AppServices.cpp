// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AppServices.hpp"

#include <juce_events/juce_events.h>

#include <cstdlib>

#include "../audio/DeviceParameterDisplayTextProvider.hpp"
#include "../audio/sampling/SamplerArticulations.hpp"
#include "../core/ArticulationModulatorStates.hpp"
#include "../core/ChainWalk.hpp"
#include "../core/ClipArticulations.hpp"
#include "../core/Config.hpp"
#include "../core/SamplerDevices.hpp"
#include "../core/TrackManager.hpp"
#include "../core/ViewModeController.hpp"
#include "../core/controllers/BindingRegistry.hpp"
#include "../core/controllers/ControllerProfileRegistry.hpp"
#include "../project/ProjectManager.hpp"
#include "../ui/state/TimelineController.hpp"
#include "../ui/state/TimelineEvents.hpp"
#include "AudioEngine.hpp"
#include "PluginService.hpp"

namespace magda::app_services {

namespace {

/// The address of every device whose state is read from its instance; a device with pads is read
/// with them, so they are not entered.
std::vector<ChainNodePath> hostedPluginPaths() {
    std::vector<ChainNodePath> paths;
    TrackManager::getInstance().forEachTrackIncludingMaster([&paths](const TrackInfo& track) {
        const auto visit = [&paths](const DeviceInfo& device, const ChainNodePath& path) {
            if (device.format != PluginFormat::Internal || device.pads ||
                sampler_devices::isSampler(device.pluginId))
                paths.push_back(path);
        };
        chain_walk::forEachDevice(track.chain.fxChainElements, ChainNodePath::trackLevel(track.id),
                                  chain_walk::Pads::Skip, visit);
        for (const auto& slot : track.chain.postFxChainElements)
            visit(slot.device, ChainNodePath::postFxDevice(track.id, slot.device.id));
    });
    return paths;
}

/// What a save records beside the model, reading no plugin.
void captureSessionState() {
    // Capture zoom/scroll state
    if (auto* tc = TimelineController::getCurrent()) {
        const auto& timelineState = tc->getState();
        const auto& zoom = timelineState.zoom;
        auto& proj = ProjectManager::getInstance().getMutableProjectInfo();
        proj.horizontalZoom = zoom.horizontalZoom;
        proj.verticalZoom = zoom.verticalZoom;
        proj.scrollX = zoom.scrollX;
        proj.scrollY = zoom.scrollY;

        proj.markers.clear();
        proj.markers.reserve(timelineState.markers.size());
        for (const auto& marker : timelineState.markers) {
            ProjectTimelineMarker projectMarker;
            projectMarker.id = marker.id;
            projectMarker.positionBeats = marker.positionBeats;
            projectMarker.name = marker.name;
            projectMarker.colourArgb = marker.colour.getARGB();
            proj.markers.push_back(projectMarker);
        }
    }

    // Capture active view mode
    auto viewMode = ViewModeController::getInstance().getViewMode();
    ProjectManager::getInstance().getMutableProjectInfo().activeView = static_cast<int>(viewMode);

    // Capture project-scoped bindings
    ProjectManager::getInstance().getMutableProjectInfo().projectBindings =
        BindingRegistry::getInstance().saveProject();
}

void hookProjectState() {
    // Wire up state capture before project save
    ProjectManager::getInstance().onBeforeSave = []() {
        // The service is fed by whichever engine renders: only that instance
        // holds the chunk a project saves (#2758).
        PluginService::getInstance().captureAllPluginStates();
        captureSessionState();
    };

    // The timer's autosave reads the plugins itself, one per message-loop turn.
    ProjectManager::getInstance().onBeforeAutosave = captureSessionState;
    ProjectManager::getInstance().pluginStateCaptures = []() {
        std::vector<std::function<void()>> steps;
        for (const auto& path : hostedPluginPaths())
            steps.emplace_back([path] { PluginService::getInstance().capturePluginStateAt(path); });
        return steps;
    };
    ProjectManager::getInstance().isTransportRunning = []() {
        const auto* engine = TrackManager::getInstance().getAudioEngine();
        return engine != nullptr && (engine->isPlaying() || engine->isRecording());
    };

    // Wire up state restore after project load
    ProjectManager::getInstance().onAfterLoad = [](const ProjectInfo& info) {
        // Restore active view mode
        auto viewMode = static_cast<ViewMode>(info.activeView);
        ViewModeController::getInstance().setViewMode(viewMode);

        // Restore project-scoped bindings
        BindingRegistry::getInstance().loadProject(info.projectBindings);

        // Restore zoom/scroll state
        const auto restoreView = [] {
            auto* tc = TimelineController::getCurrent();
            if (tc == nullptr)
                return;
            const auto& view = ProjectManager::getInstance().getCurrentProjectInfo();
            tc->dispatch(SetVerticalZoomEvent{view.verticalZoom});
            if (view.horizontalZoom > 0.0) {
                tc->dispatch(SetZoomEvent{view.horizontalZoom});
                tc->dispatch(SetScrollPositionEvent{view.scrollX, view.scrollY});
            }
        };
        restoreView();
        // Also deferred, for a UI that isn't ready yet. Another project may be open by then.
        juce::MessageManager::callAsync(restoreView);
    };
}

}  // namespace

bool isHeadless(bool asked) {
    if (asked)
        return true;

    if (const auto* value = std::getenv("MAGDA_HEADLESS")) {
        const auto flag = juce::String(value).trim().toLowerCase();
        return flag.isNotEmpty() && flag != "0" && flag != "false" && flag != "off" && flag != "no";
    }
    return false;
}

void bringUp() {
    static bool done = false;
    if (std::exchange(done, true))
        return;

    // Asked of whichever engine renders a device, so registered with nothing tied to one.
    installDeviceParameterDisplayTextProviderFactory();

    juce::Logger::writeToLog("[Init] Loading config...");
    Config::getInstance().load();

    juce::Logger::writeToLog("[Init] Loading controller profiles...");
    ControllerProfileRegistry::getInstance().load();

    sampler_articulations::publish();
    articulation_modulator::publishStates();
    articulations::followRacks();

    hookProjectState();
}

}  // namespace magda::app_services
