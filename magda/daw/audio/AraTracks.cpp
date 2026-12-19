// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "AraTracks.hpp"

#include <functional>

#include "core/ChainWalk.hpp"
#include "core/ClipManager.hpp"
#include "core/TrackManager.hpp"
#include "engine/PluginService.hpp"

namespace magda {

namespace {

/** @brief The installed plugin @p device names, if the scan says it offers ARA. */
std::optional<AraPluginType> araType(const DeviceInfo& device) {
    if (device.format == PluginFormat::Internal || device.uniqueId.isEmpty())
        return std::nullopt;
    // Clip paints ask this per clip: matching against the whole known list was 92% of a
    // zoom step's paint time.
    for (const auto& type : PluginService::getInstance().araTypes())
        if (type.matchesIdentifierString(device.uniqueId))
            return AraPluginType{.name = type.name, .format = type.pluginFormatName};
    return std::nullopt;
}

}  // namespace

namespace {

/** @brief Calls @p visit with each ARA plugin on @p trackId, in chain order, until it returns
 * false. */
void forEachAraPlugin(TrackId trackId, const std::function<bool(AraPluginType)>& visit) {
    const auto* track = TrackManager::getInstance().getTrack(trackId);
    if (track == nullptr)
        return;

    bool going = true;
    const auto check = [&](const DeviceInfo& device) {
        if (auto type = araType(device))
            going = visit(std::move(*type));
        return going;
    };
    chain_walk::forEachDevice(
        track->chain.fxChainElements, ChainNodePath::trackLevel(trackId), chain_walk::Pads::Skip,
        [&check](const DeviceInfo& device, const ChainNodePath&) { return check(device); });
    for (const auto& element : track->chain.postFxChainElements)
        if (going)
            check(element.device);
}

}  // namespace

bool hasAraPlugin(TrackId trackId, const AraPluginType& plugin) {
    bool found = false;
    forEachAraPlugin(trackId, [&](const AraPluginType& type) {
        found = type.name == plugin.name && type.format == plugin.format;
        return !found;
    });
    return found;
}

std::optional<juce::String> araPluginOnTrack(TrackId trackId) {
    std::optional<juce::String> found;
    forEachAraPlugin(trackId, [&found](AraPluginType type) {
        found = std::move(type.name);
        return false;
    });
    return found;
}

std::optional<juce::String> araPluginForClip(ClipId clipId) {
    const auto* clip = ClipManager::getInstance().getClip(clipId);
    if (clip == nullptr || !clip->isAudio())
        return std::nullopt;
    return araPluginOnTrack(clip->trackId);
}

}  // namespace magda
