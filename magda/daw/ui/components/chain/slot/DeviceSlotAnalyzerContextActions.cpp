// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "slot/DeviceSlotAnalyzerContextActions.hpp"

#include "ChainNodeDeletion.hpp"
#include "audio/plugins/AnalysisTelemetry.hpp"
#include "core/DeviceStateCommands.hpp"
#include "core/PluginPreferences.hpp"
#include "core/SelectionManager.hpp"
#include "core/TrackCommands.hpp"
#include "core/TrackManager.hpp"
#include "core/UndoManager.hpp"
#include "custom_ui/AnalyzerWindow.hpp"
#include "custom_ui/DeviceTelemetrySources.hpp"
#include "custom_ui/OscilloscopeUI.hpp"
#include "custom_ui/SpectrumAnalyzerUI.hpp"
#include "engine/AudioEngine.hpp"
#include "ui/components/common/SvgButton.hpp"
#include "ui/dialogs/ParameterConfigDialog.hpp"

namespace magda::daw::ui {

void toggleDeviceSlotAnalyzerWindow(std::unique_ptr<AnalyzerWindow>& analyzerWindow,
                                    const magda::DeviceInfo& device,
                                    const magda::ChainNodePath& nodePath,
                                    magda::SvgButton* uiButton) {
    if (analyzerWindow != nullptr) {
        const bool show = !analyzerWindow->isVisible();
        analyzerWindow->setVisible(show);
        if (show)
            analyzerWindow->toFront(true);
        if (uiButton != nullptr) {
            uiButton->setToggleState(show, juce::dontSendNotification);
            uiButton->setActive(show);
        }
        return;
    }

    auto* engine = magda::TrackManager::getInstance().getAudioEngine();
    if (engine == nullptr)
        return;

    // Which window to open comes from what the rendered device measures, so the
    // popout opens under either engine (#2585). The source re-resolves by path
    // on every read rather than holding this instance, so a rebuild of the
    // device behind the window is a rebind and not a dangling read.
    auto renderedNow = engine->renderedDevice(nodePath);
    if (renderedNow == nullptr)
        return;

    RenderedDeviceQuery rendered = [path = nodePath]() -> std::shared_ptr<daw::audio::MagdaDevice> {
        auto* audioEngine = magda::TrackManager::getInstance().getAudioEngine();
        return audioEngine != nullptr ? audioEngine->renderedDevice(path)
                                      : std::shared_ptr<daw::audio::MagdaDevice>{};
    };

    // The window's own controls edit the same document the slot's do (#2663).
    auto editSettings = [path = nodePath](const juce::NamedValueSet& settings) {
        magda::writeDeviceSettings(path, settings);
    };

    std::unique_ptr<juce::Component> content;
    if (renderedNow->telemetry(daw::audio::OscilloscopeTelemetry::kKey) != nullptr) {
        auto ui = std::make_unique<OscilloscopeUI>();
        ui->onSettingsEdited = editSettings;
        ui->setTelemetrySource(std::make_shared<DeviceOscilloscopeTelemetry>(rendered));
        content = std::move(ui);
    } else if (renderedNow->telemetry(daw::audio::SpectrumTelemetry::kKey) != nullptr) {
        auto ui = std::make_unique<SpectrumAnalyzerUI>();
        ui->onSettingsEdited = std::move(editSettings);
        ui->setTelemetrySource(std::make_shared<DeviceSpectrumTelemetry>(rendered));
        ui->setTrackId(nodePath.trackId);  // enables the masking overlay in the external window
        content = std::move(ui);
    }

    if (content == nullptr)
        return;

    analyzerWindow = std::make_unique<AnalyzerWindow>(device.name, std::move(content));
    if (uiButton != nullptr) {
        uiButton->setToggleState(true, juce::dontSendNotification);
        uiButton->setActive(true);
    }
}

void showDeviceSlotContextMenu(juce::Component& owner, const magda::ChainNodePath& nodePath,
                               const std::function<void()>& onDeviceDeleted) {
    juce::PopupMenu menu;
    auto& selection = magda::SelectionManager::getInstance();
    const bool hasMultiSelection =
        selection.isChainNodeSelected(nodePath) && selection.getSelectedChainNodes().size() > 1;
    menu.addItem(1, hasMultiSelection ? "Add Selection to New Rack" : "Add to New Rack");

    // The plug-in browser's dialog, for the plug-in this device hosts (#3623).
    juce::String configId, configName;
    if (const auto* device = magda::TrackManager::getInstance().getDeviceInChainByPath(nodePath)) {
        configId = magda::PluginPreferences::identifierForDevice(*device);
        configName = device->name;
    }
    menu.addItem(2, "Configure Parameters...", configId.isNotEmpty());

    menu.addSeparator();
    menu.addItem(100, "Delete");

    auto safeOwner = juce::Component::SafePointer<juce::Component>(&owner);
    auto path = nodePath;
    auto callback = onDeviceDeleted;
    auto selectedPaths = hasMultiSelection ? selection.getSelectedChainNodes()
                                           : std::vector<magda::ChainNodePath>{path};

    menu.showMenuAsync(juce::PopupMenu::Options(), [safeOwner, path, callback, selectedPaths,
                                                    configId, configName](int result) {
        if (safeOwner == nullptr || result == 0)
            return;

        if (result == 1) {
            magda::UndoManager::getInstance().executeCommand(
                std::make_unique<magda::WrapChainElementsInRackCommand>(selectedPaths));
        } else if (result == 2) {
            ParameterConfigDialog::showForPlugin(configId, configName, safeOwner.getComponent());
        } else if (result == 100) {
            deleteChainNodes(chainNodesToDelete(path));
            if (callback)
                juce::MessageManager::callAsync(callback);
        }
    });
}

}  // namespace magda::daw::ui
