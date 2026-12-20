// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DeviceFaceplateRegistry.hpp"

#include <map>
#include <mutex>

#include "audio/plugins/MagdaDevice.hpp"

namespace magda::daw::ui {

std::shared_ptr<magda::sdk::DeviceTelemetry> DeviceFaceplate::telemetry(
    std::string_view key) const {
    auto device = renderedDevice ? renderedDevice() : nullptr;
    if (device == nullptr)
        return {};
    auto* surface = device->telemetry(key);
    return surface != nullptr
               ? std::shared_ptr<magda::sdk::DeviceTelemetry>{std::move(device), surface}
               : nullptr;
}

namespace {

struct Registry {
    std::mutex mutex;
    std::map<juce::String, DeviceFaceplateFactory> factories;  // keyed lower case
};

// Built on first use, so an extension's static initialiser can register before main().
Registry& registry() {
    static Registry instance;
    return instance;
}

}  // namespace

bool registerDeviceFaceplate(const juce::String& pluginId, DeviceFaceplateFactory factory) {
    if (pluginId.isEmpty() || !factory)
        return false;
    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    return r.factories.emplace(pluginId.toLowerCase(), std::move(factory)).second;
}

bool hasDeviceFaceplate(const juce::String& pluginId) {
    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    return r.factories.contains(pluginId.toLowerCase());
}

std::unique_ptr<DeviceFaceplate> createDeviceFaceplate(const magda::DeviceInfo& device) {
    DeviceFaceplateFactory factory;
    {
        auto& r = registry();
        const std::scoped_lock lock(r.mutex);
        const auto found = r.factories.find(device.pluginId.toLowerCase());
        if (found == r.factories.end())
            return nullptr;
        factory = found->second;
    }
    return factory(device);
}

}  // namespace magda::daw::ui
