// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "params/ParamLinkResolver.hpp"

#include <algorithm>
#include <functional>
#include <ranges>

#include "core/ParameterUtils.hpp"
#include "core/RangesHelpers.hpp"

namespace magda::daw::ui {

namespace {

constexpr auto linkIsEnabled = [](const auto& link) { return link.enabled; };
constexpr auto everyLink = [](const auto&) { return true; };

/// What one level's sources add to a parameter. Left fold: the sum keeps the
/// order the sources are stacked in.
template <class Sources, class LinkCounts>
float sumLinkedOffsets(const Sources* sources, const magda::ControlTarget& target,
                       LinkCounts counts) {
    if (sources == nullptr)
        return 0.0f;

    const auto offsetOf = [&](const auto& source) {
        const auto* link = source.getLink(target);
        if (link == nullptr || !counts(*link))
            return 0.0f;
        // An extension's output is per link and only the engine has it; previewing its stored
        // value as an offset would draw a move it does not make.
        if constexpr (requires { source.extensionType; })
            if (source.type == magda::ModType::Extension)
                return 0.0f;
        return magda::ParameterUtils::modulationOffset(source.value, link->amount, link->bipolar);
    };

    return std::ranges::fold_left(*sources | std::views::transform(offsetOf), 0.0f, std::plus{});
}

}  // namespace

std::vector<ResolvedModLink> getLinkedMods(const ParamLinkContext& ctx) {
    std::vector<ResolvedModLink> linked;
    if (!targetOf(ctx).isValid()) {
        return linked;
    }

    magda::ControlTarget thisTarget = targetOf(ctx);

    // If a mod is selected, only check that specific mod
    if (ctx.selectedModIndex >= 0 && ctx.deviceMods &&
        ctx.selectedModIndex < static_cast<int>(ctx.deviceMods->size())) {
        const auto& mod = (*ctx.deviceMods)[static_cast<size_t>(ctx.selectedModIndex)];
        if (const auto* link = mod.getLink(thisTarget)) {
            linked.push_back({ctx.selectedModIndex, *link});
        }
        return linked;
    }

    // No mod selected - show all linked mods from all scopes
    if (ctx.deviceMods) {
        for (size_t i = 0; i < ctx.deviceMods->size(); ++i) {
            const auto& mod = (*ctx.deviceMods)[i];
            if (const auto* link = mod.getLink(thisTarget)) {
                linked.push_back({static_cast<int>(i), *link, ResolvedModLink::Scope::Device});
            }
        }
    }
    if (ctx.rackMods) {
        for (size_t i = 0; i < ctx.rackMods->size(); ++i) {
            const auto& mod = (*ctx.rackMods)[i];
            if (const auto* link = mod.getLink(thisTarget)) {
                linked.push_back({static_cast<int>(i), *link, ResolvedModLink::Scope::Rack});
            }
        }
    }
    if (ctx.trackMods) {
        for (size_t i = 0; i < ctx.trackMods->size(); ++i) {
            const auto& mod = (*ctx.trackMods)[i];
            if (const auto* link = mod.getLink(thisTarget)) {
                linked.push_back({static_cast<int>(i), *link, ResolvedModLink::Scope::Track});
            }
        }
    }
    return linked;
}

std::vector<ResolvedMacroLink> getLinkedMacros(const ParamLinkContext& ctx) {
    std::vector<ResolvedMacroLink> linked;
    if (!targetOf(ctx).isValid()) {
        return linked;
    }

    magda::ControlTarget thisTarget = targetOf(ctx);

    // If a macro is selected, only check that specific macro
    if (ctx.selectedMacroIndex >= 0 && ctx.deviceMacros &&
        ctx.selectedMacroIndex < static_cast<int>(ctx.deviceMacros->size())) {
        const auto& macro = (*ctx.deviceMacros)[static_cast<size_t>(ctx.selectedMacroIndex)];
        if (const auto* link = macro.getLink(thisTarget)) {
            linked.push_back({ctx.selectedMacroIndex, *link});
        }
        return linked;
    }

    // No macro selected - show all linked macros from all scopes
    if (ctx.deviceMacros) {
        for (size_t i = 0; i < ctx.deviceMacros->size(); ++i) {
            const auto& macro = (*ctx.deviceMacros)[i];
            if (const auto* link = macro.getLink(thisTarget)) {
                linked.push_back({static_cast<int>(i), *link, ResolvedMacroLink::Scope::Device});
            }
        }
    }
    if (ctx.rackMacros) {
        for (size_t i = 0; i < ctx.rackMacros->size(); ++i) {
            const auto& macro = (*ctx.rackMacros)[i];
            if (const auto* link = macro.getLink(thisTarget)) {
                linked.push_back({static_cast<int>(i), *link, ResolvedMacroLink::Scope::Rack});
            }
        }
    }
    if (ctx.trackMacros) {
        for (size_t i = 0; i < ctx.trackMacros->size(); ++i) {
            const auto& macro = (*ctx.trackMacros)[i];
            if (const auto* link = macro.getLink(thisTarget)) {
                linked.push_back({static_cast<int>(i), *link, ResolvedMacroLink::Scope::Track});
            }
        }
    }
    return linked;
}

bool hasActiveLinks(const ParamLinkContext& ctx) {
    if (!targetOf(ctx).isValid()) {
        return false;
    }

    // A mod link counts only when enabled; a macro link counts by existing.
    const auto target = targetOf(ctx);

    const auto drivesTarget = [&target](const auto& mod) {
        const auto* link = mod.getLink(target);
        return link != nullptr && link->enabled;
    };
    const auto linksTarget = [&target](const auto& macro) {
        return macro.getLink(target) != nullptr;
    };

    const auto anyEnabledMod = [&drivesTarget](const magda::ModArray* mods) {
        return mods != nullptr && std::ranges::any_of(*mods, drivesTarget);
    };
    const auto anyMacro = [&linksTarget](const magda::MacroArray* macros) {
        return macros != nullptr && std::ranges::any_of(*macros, linksTarget);
    };

    return anyEnabledMod(ctx.deviceMods) || anyEnabledMod(ctx.rackMods) ||
           anyEnabledMod(ctx.trackMods) || anyMacro(ctx.deviceMacros) || anyMacro(ctx.rackMacros) ||
           anyMacro(ctx.trackMacros);
}

float computeTotalModModulation(const ParamLinkContext& ctx) {
    if (!targetOf(ctx).isValid())
        return 0.0f;

    const auto modTarget = targetOf(ctx);

    // A mod link that is switched off contributes nothing; device, rack and
    // track levels all stack onto the same parameter.
    return sumLinkedOffsets(ctx.deviceMods, modTarget, linkIsEnabled) +
           sumLinkedOffsets(ctx.rackMods, modTarget, linkIsEnabled) +
           sumLinkedOffsets(ctx.trackMods, modTarget, linkIsEnabled);
}

float computeTotalMacroModulation(const ParamLinkContext& ctx) {
    if (!targetOf(ctx).isValid())
        return 0.0f;

    const auto macroTarget = targetOf(ctx);

    // A macro link has no switch of its own: linking one is the switch.
    return sumLinkedOffsets(ctx.deviceMacros, macroTarget, everyLink) +
           sumLinkedOffsets(ctx.rackMacros, macroTarget, everyLink) +
           sumLinkedOffsets(ctx.trackMacros, macroTarget, everyLink);
}

std::vector<LinkChip> linkChips(const ParamLinkContext& ctx) {
    auto all = ctx;
    all.selectedModIndex = -1;
    all.selectedMacroIndex = -1;

    std::vector<LinkChip> chips;
    for (const auto& macro : getLinkedMacros(all))
        chips.push_back({"M" + juce::String(macro.macroIndex + 1), true});

    for (const auto& mod : getLinkedMods(all)) {
        const auto* mods = mod.scope == ResolvedModLink::Scope::Device ? all.deviceMods
                           : mod.scope == ResolvedModLink::Scope::Rack ? all.rackMods
                                                                       : all.trackMods;
        juce::String text = "MOD" + juce::String(mod.modIndex + 1);
        if (mods != nullptr && mod.modIndex >= 0 && mod.modIndex < static_cast<int>(mods->size()))
            if (const auto name = (*mods)[static_cast<std::size_t>(mod.modIndex)]
                                      .name.removeCharacters(" ")
                                      .toUpperCase();
                name.isNotEmpty())
                text = name;
        chips.push_back({text.substring(0, 6), false});
    }
    return chips;
}

float totalLinkOffset(const magda::ControlTarget& target,
                      const std::vector<const magda::MacroArray*>& macros,
                      const std::vector<const magda::ModArray*>& mods) {
    float offset = 0.0f;
    for (const auto* scope : macros)
        offset += sumLinkedOffsets(scope, target, everyLink);
    for (const auto* scope : mods)
        offset += sumLinkedOffsets(scope, target, linkIsEnabled);
    return offset;
}

const magda::ModInfo* resolveModPtr(const magda::ModSelection& sel,
                                    const magda::ChainNodePath& devicePath,
                                    const magda::ModArray* deviceMods,
                                    const magda::ModArray* rackMods,
                                    const magda::ModArray* trackMods) {
    if (!sel.isValid() || sel.modIndex < 0) {
        return nullptr;
    }

    if (sel.parentPath == devicePath && deviceMods &&
        sel.modIndex < static_cast<int>(deviceMods->size())) {
        return &(*deviceMods)[static_cast<size_t>(sel.modIndex)];
    }

    if (rackMods && sel.modIndex < static_cast<int>(rackMods->size())) {
        // Check if parentPath is a rack path (not track-level)
        if (!sel.parentPath.isTrackLevel) {
            return &(*rackMods)[static_cast<size_t>(sel.modIndex)];
        }
    }

    if (trackMods && sel.parentPath.isTrackLevel &&
        sel.modIndex < static_cast<int>(trackMods->size())) {
        return &(*trackMods)[static_cast<size_t>(sel.modIndex)];
    }

    return nullptr;
}

const magda::MacroInfo* resolveMacroPtr(const magda::MacroSelection& sel,
                                        const magda::ChainNodePath& devicePath,
                                        const magda::MacroArray* deviceMacros,
                                        const magda::MacroArray* rackMacros,
                                        const magda::MacroArray* trackMacros) {
    if (!sel.isValid() || sel.macroIndex < 0) {
        return nullptr;
    }

    if (sel.parentPath == devicePath && deviceMacros &&
        sel.macroIndex < static_cast<int>(deviceMacros->size())) {
        return &(*deviceMacros)[static_cast<size_t>(sel.macroIndex)];
    }

    if (rackMacros && sel.macroIndex < static_cast<int>(rackMacros->size())) {
        if (!sel.parentPath.isTrackLevel) {
            return &(*rackMacros)[static_cast<size_t>(sel.macroIndex)];
        }
    }

    if (trackMacros && sel.parentPath.isTrackLevel &&
        sel.macroIndex < static_cast<int>(trackMacros->size())) {
        return &(*trackMacros)[static_cast<size_t>(sel.macroIndex)];
    }

    return nullptr;
}

bool isInScopeOf(const magda::ChainNodePath& devicePath, const magda::ChainNodePath& parentPath) {
    if (devicePath.trackId != parentPath.trackId)
        return false;

    // Track-level parent: every device on the track is in scope.
    if (parentPath.isTrackLevel)
        return true;

    // A Drum Grid reaches its pads, whose paths name it by device id instead of descending
    // through its own path.
    if (devicePath.isPadOwned() && !parentPath.isPostFx() && !parentPath.isMixerAnalysis() &&
        parentPath.getDeviceId() == devicePath.getPadOwnerDeviceId())
        return true;

    // Top-level device parent: only that exact device is in scope.
    if (parentPath.topLevelDeviceId != magda::INVALID_DEVICE_ID) {
        return devicePath.topLevelDeviceId == parentPath.topLevelDeviceId;
    }

    // Rack / Device parent: device path must start with parent's steps.
    // For a Device parent the steps already represent the deepest path, so the
    // prefix match degenerates to equality. For a Rack parent it admits any
    // descendant (longer path with matching prefix). One check covers both.
    if (parentPath.steps.empty())
        return false;
    if (devicePath.topLevelDeviceId != magda::INVALID_DEVICE_ID)
        return false;
    if (devicePath.steps.size() < parentPath.steps.size())
        return false;
    for (size_t i = 0; i < parentPath.steps.size(); ++i) {
        if (devicePath.steps[i].type != parentPath.steps[i].type ||
            devicePath.steps[i].id != parentPath.steps[i].id)
            return false;
    }
    return true;
}

}  // namespace magda::daw::ui
