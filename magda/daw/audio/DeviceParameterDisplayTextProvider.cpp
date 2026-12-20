// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DeviceParameterDisplayTextProvider.hpp"

#include "core/DeviceInfo.hpp"
#include "core/ParameterInfo.hpp"
#include "core/TrackManager.hpp"

namespace magda {

namespace {

DeviceParameterFormatter& deviceParameterFormatter() {
    static DeviceParameterFormatter formatter;
    return formatter;
}

DeviceParameterParser& deviceParameterParser() {
    static DeviceParameterParser parser;
    return parser;
}

juce::String formatParameterDisplayTextFromDevice(
    const ParameterInfo::DisplayTextProvider& provider, float normalizedValue) {
    const auto& formatter = deviceParameterFormatter();
    if (!formatter)
        return {};

    auto path = provider.devicePath;
    if (!path.isValid() && provider.deviceId != INVALID_DEVICE_ID)
        path = TrackManager::getInstance().findDevicePath(provider.deviceId);
    if (!path.isValid())
        return {};

    return formatter(path, provider.paramIndex, normalizedValue);
}

std::shared_ptr<ParameterInfo::DisplayTextProvider> makeDeviceParameterDisplayTextProvider(
    const ChainNodePath& devicePath, int deviceId, int paramIndex) {
    auto provider = std::make_shared<ParameterInfo::DisplayTextProvider>();
    provider->devicePath = devicePath;
    provider->deviceId = deviceId;
    provider->paramIndex = paramIndex;
    provider->formatter = formatParameterDisplayTextFromDevice;
    return provider;
}

}  // namespace

void setDeviceParameterFormatter(DeviceParameterFormatter formatter, DeviceParameterParser parser) {
    deviceParameterFormatter() = std::move(formatter);
    deviceParameterParser() = std::move(parser);
}

void forgetDeviceParameterFormatter() {
    deviceParameterFormatter() = nullptr;
    deviceParameterParser() = nullptr;
}

std::optional<float> parseDeviceParameterText(const ChainNodePath& devicePath, int paramIndex,
                                              const juce::String& text) {
    const auto& parser = deviceParameterParser();
    return parser ? parser(devicePath, paramIndex, text) : std::nullopt;
}

void attachParameterTextProviders(DeviceInfo& device, const ChainNodePath& devicePath) {
    if (!devicePath.isValid())
        return;

    for (auto& parameter : device.parameters)
        parameter.displayText =
            makeParameterDisplayTextProvider(devicePath, device.id, parameter.paramIndex);
}

void installDeviceParameterDisplayTextProviderFactory() {
    const bool registered =
        registerParameterDisplayTextProviderFactory(makeDeviceParameterDisplayTextProvider);
    jassert(registered);
    juce::ignoreUnused(registered);
}

}  // namespace magda
