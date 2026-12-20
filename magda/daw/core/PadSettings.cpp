// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "PadSettings.hpp"

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "DrumGridPads.hpp"
#include "PadCommands.hpp"
#include "RackInfo.hpp"
#include "RestoreCommands.hpp"
#include "SamplerDevices.hpp"
#include "TrackCommands.hpp"
#include "TrackManager.hpp"
#include "UndoManager.hpp"

namespace magda::pad_settings {

namespace {

/** @brief A pad's first device, where its sound comes from, and that device's path. */
struct Voice {
    DeviceInfo* device = nullptr;
    ChainNodePath path;
};

Voice voiceOf(ChainInfo& pad, const ChainNodePath& gridPath) {
    if (pad.elements.empty() || !isDevice(pad.elements.front()))
        return {};
    auto& device = getDevice(pad.elements.front());
    return {&device, TrackManager::padChainPath(gridPath, pad.id).withDevice(device.id)};
}

bool targetsDevice(const ControlTarget& target, DeviceId deviceId) {
    using Kind = ControlTarget::Kind;
    return (target.kind == Kind::PluginParam || target.kind == Kind::DeviceMacro ||
            target.kind == Kind::ModParam) &&
           target.devicePath.getDeviceId() == deviceId;
}

/// A link to @p voice that places its sample, which a pad tool leaves where it is.
bool isRegionLink(const ControlTarget& target, const DeviceInfo& voice) {
    return targetsDevice(target, voice.id) && target.kind == ControlTarget::Kind::PluginParam &&
           isRegionParameter(voice.pluginId, target.paramIndex);
}

/// @p links with those to @p from pointed at @p to; links elsewhere and to @p from's region go.
template <typename Link>
std::vector<Link> retargeted(const std::vector<Link>& links, const DeviceInfo& from,
                             const ChainNodePath& to) {
    std::vector<Link> out;
    for (auto link : links) {
        if (!targetsDevice(link.target, from.id) || isRegionLink(link.target, from))
            continue;
        link.target.devicePath = to;
        out.push_back(std::move(link));
    }
    return out;
}

/// @p voice's own macros or modulators become @p source's, keeping the links to its region: one
/// past the end of @p source stays, with only those.
template <typename Array>
void replaceOwn(Array& own, const Array& source, const DeviceInfo& from, const DeviceInfo& voice,
                const ChainNodePath& voicePath) {
    auto replaced = source;
    for (auto& slot : replaced)
        slot.links = retargeted(slot.links, from, voicePath);
    for (size_t i = 0; i < own.size(); ++i) {
        auto region = own[i].links;
        std::erase_if(region, [&](const auto& link) { return !isRegionLink(link.target, voice); });
        if (region.empty())
            continue;
        while (replaced.size() <= i) {
            auto kept = own[replaced.size()];
            kept.links.clear();
            replaced.push_back(std::move(kept));
        }
        replaced[i].links.insert(replaced[i].links.end(), region.begin(), region.end());
    }
    own = std::move(replaced);
}

/// Each of @p owners' links into @p voice becomes their links into @p from, pointed at it.
/// Null @p from takes them all away. True when a link changed.
template <typename Array>
bool relinkFrom(Array& owners, const DeviceInfo* from, const DeviceInfo& voice,
                const ChainNodePath& voicePath) {
    bool changed = false;
    for (auto& owner : owners) {
        const auto copied =
            from != nullptr ? retargeted(owner.links, *from, voicePath) : decltype(owner.links){};
        const auto before = owner.links.size();
        std::erase_if(owner.links, [&](const auto& link) {
            return targetsDevice(link.target, voice.id) && !isRegionLink(link.target, voice);
        });
        changed = changed || before != owner.links.size() || !copied.empty();
        owner.links.insert(owner.links.end(), copied.begin(), copied.end());
    }
    return changed;
}

/// Runs @p change on a copy of the grid and applies what it changed, as one undo step.
template <typename Change>
void applyToGrid(const ChainNodePath& gridPath, const juce::String& description, Change change) {
    auto& tracks = TrackManager::getInstance();
    const auto* live = tracks.getDeviceInChainByPath(gridPath);
    if (live == nullptr || !live->pads)
        return;
    auto after = *live;
    const auto changed = change(after);
    if (!changed.pads && !changed.gridModulation)
        return;

    CompoundOperationScope scope(description);
    if (changed.pads)
        editPads(gridPath, description, [gridPath, pads = after.pads] {
            TrackManager::getInstance().setPads(gridPath, pads);
        });
    // The grid's own macros and modulators are not its pads; a preset apply carries them.
    if (changed.gridModulation)
        UndoManager::getInstance().executeCommand(
            std::make_unique<ApplyDevicePresetCommand>(gridPath, std::move(after)));
}

}  // namespace

bool isRegionParameter(const juce::String& pluginId, int paramIndex) {
    const auto* layout = sampler_devices::layoutOf(pluginId);
    if (layout == nullptr)
        return false;
    return std::ranges::any_of(sampler_devices::kRegionParameters,
                               [&](int index) { return layout->slot(index) == paramIndex; });
}

Changed copySettings(DeviceInfo& grid, const ChainNodePath& gridPath, int fromPad) {
    Changed changed;
    if (!grid.pads)
        return changed;
    auto* fromChain = findPadChain(*grid.pads.get(), fromPad);
    if (fromChain == nullptr)
        return changed;
    const auto source = voiceOf(*fromChain, gridPath);
    if (source.device == nullptr)
        return changed;
    const auto from = *source.device;

    for (auto& pad : grid.pads->chains) {
        if (pad.id == fromChain->id)
            continue;
        const auto voice = voiceOf(pad, gridPath);
        if (voice.device == nullptr || voice.device->pluginId != from.pluginId)
            continue;
        auto& device = *voice.device;
        for (auto& parameter : device.parameters) {
            if (isRegionParameter(device.pluginId, parameter.paramIndex))
                continue;
            if (const auto* own = from.findParameterByIndex(parameter.paramIndex))
                parameter.currentValue = own->currentValue;
        }
        replaceOwn(device.macros, from.macros, from, device, voice.path);
        replaceOwn(device.mods, from.mods, from, device, voice.path);
        changed.pads = true;

        const bool macros = relinkFrom(grid.macros, &from, device, voice.path);
        const bool mods = relinkFrom(grid.mods, &from, device, voice.path);
        changed.gridModulation = changed.gridModulation || macros || mods;
    }
    return changed;
}

Changed resetSettings(DeviceInfo& grid, const ChainNodePath& gridPath, int pad) {
    Changed changed;
    if (!grid.pads)
        return changed;
    auto* chain = findPadChain(*grid.pads.get(), pad);
    const auto voice = chain != nullptr ? voiceOf(*chain, gridPath) : Voice{};
    if (voice.device == nullptr)
        return changed;
    auto& device = *voice.device;
    for (auto& parameter : device.parameters)
        if (!isRegionParameter(device.pluginId, parameter.paramIndex))
            parameter.currentValue = parameter.defaultValue;

    const DeviceInfo defaults;
    replaceOwn(device.macros, defaults.macros, device, device, voice.path);
    replaceOwn(device.mods, defaults.mods, device, device, voice.path);
    changed.pads = true;

    const bool macros = relinkFrom(grid.macros, nullptr, device, voice.path);
    const bool mods = relinkFrom(grid.mods, nullptr, device, voice.path);
    changed.gridModulation = macros || mods;
    return changed;
}

void copySettingsToSiblings(const ChainNodePath& gridPath, int fromPad) {
    applyToGrid(gridPath, "Copy Pad Settings",
                [&](DeviceInfo& grid) { return copySettings(grid, gridPath, fromPad); });
}

void resetPadSettings(const ChainNodePath& gridPath, int pad) {
    applyToGrid(gridPath, "Reset Pad Settings",
                [&](DeviceInfo& grid) { return resetSettings(grid, gridPath, pad); });
}

bool copyEffectsToSiblings(const ChainNodePath& gridPath, int fromPad) {
    auto& tracks = TrackManager::getInstance();
    const auto* pads = tracks.getPads(gridPath);
    const auto* fromChain = pads != nullptr ? findPadChain(*pads, fromPad) : nullptr;
    if (fromChain == nullptr || fromChain->elements.size() < 2)
        return false;

    std::vector<ChainId> siblings;
    for (const auto& pad : pads->chains)
        if (pad.id != fromChain->id && padHasDevices(pad))
            siblings.push_back(pad.id);
    if (siblings.empty())
        return false;
    // Read now: the edit runs on the pads it is replacing.
    const ChainInfo from = *fromChain;

    editPads(gridPath, "Copy Pad Effects", [gridPath, siblings, from] {
        auto& tm = TrackManager::getInstance();
        for (const auto chainId : siblings) {
            const auto chainPath = TrackManager::padChainPath(gridPath, chainId);
            const auto* pads = tm.getPads(gridPath);
            const auto* pad = pads != nullptr ? findPadChainById(*pads, chainId) : nullptr;
            if (pad == nullptr)
                continue;
            std::vector<ChainNodePath> effects;
            for (size_t i = 1; i < pad->elements.size(); ++i)
                effects.push_back(elementPathIn(chainPath, pad->elements[i]));
            for (const auto& path : effects) {
                if (path.getType() == ChainNodeType::Rack)
                    tm.removeRackFromChainByPath(path);
                else
                    tm.removeDeviceFromChainByPath(path);
            }
            auto moved = from;
            movePadLinks(moved, gridPath.getDeviceId(), from.id, chainId);
            std::vector<ChainElement> copies;
            for (size_t i = 1; i < moved.elements.size(); ++i)
                copies.push_back(deepCopyElement(moved.elements[i]));
            if (!copies.empty())
                tm.insertChainElementsByPath(chainPath, std::move(copies), 1);
        }
    });
    return true;
}

}  // namespace magda::pad_settings
