// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <vector>

#include "core/MacroInfo.hpp"
#include "core/ModInfo.hpp"
#include "core/SelectionManager.hpp"
#include "core/TypeIds.hpp"

namespace magda::daw::ui {

/**
 * @brief Context for resolving mod/macro links to a specific parameter.
 *
 * Built once from ParamSlotComponent state, then passed to pure query functions
 * that don't need access to the component itself.
 */
struct ParamLinkContext {
    magda::DeviceId deviceId = magda::INVALID_DEVICE_ID;
    int paramIndex = -1;
    magda::ChainNodePath devicePath;
    const magda::ModArray* deviceMods = nullptr;
    const magda::ModArray* rackMods = nullptr;
    const magda::MacroArray* deviceMacros = nullptr;
    const magda::MacroArray* rackMacros = nullptr;
    const magda::ModArray* trackMods = nullptr;
    const magda::MacroArray* trackMacros = nullptr;
    int selectedModIndex = -1;    // -1 = show all
    int selectedMacroIndex = -1;  // -1 = show all
    /// A target other than the device parameter above, such as a rack chain's volume (#3533).
    std::optional<magda::ControlTarget> target;
};

/// What the links in @p ctx point at: its target, or the device parameter.
inline magda::ControlTarget targetOf(const ParamLinkContext& ctx) {
    return ctx.target ? *ctx.target
                      : magda::ControlTarget::pluginParam(ctx.devicePath, ctx.paramIndex);
}

/**
 * @brief A resolved mod link returned by value (no static temporaries).
 */
struct ResolvedModLink {
    enum class Scope { Device, Rack, Track };
    int modIndex;
    magda::ModLink link;  // Copied by value — safe across threads
    Scope scope = Scope::Device;
};

/**
 * @brief A resolved macro link returned by value.
 */
struct ResolvedMacroLink {
    enum class Scope { Device, Rack, Track };
    int macroIndex;
    magda::MacroLink link;
    Scope scope = Scope::Device;
};

// Pure query functions — no side effects, no Component access
std::vector<ResolvedModLink> getLinkedMods(const ParamLinkContext& ctx);
std::vector<ResolvedMacroLink> getLinkedMacros(const ParamLinkContext& ctx);
bool hasActiveLinks(const ParamLinkContext& ctx);
float computeTotalModModulation(const ParamLinkContext& ctx);
float computeTotalMacroModulation(const ParamLinkContext& ctx);

/** @brief One source linked to a parameter, as a cell's chip names it: M1, LFO1, ENV1. */
struct LinkChip {
    juce::String text;
    bool isMacro = false;
};

/// Every macro and modifier linked to the context's parameter, macros first.
std::vector<LinkChip> linkChips(const ParamLinkContext& ctx);

/// The normalised offset every macro in @p macros and enabled modifier in @p mods puts on
/// @p target; for targets that are not a device parameter.
float totalLinkOffset(const magda::ControlTarget& target,
                      const std::vector<const magda::MacroArray*>& macros,
                      const std::vector<const magda::ModArray*>& mods);

/**
 * @brief Resolve a ModSelection to a concrete ModInfo pointer.
 *
 * Uses the parentPath in the selection to decide whether the mod is
 * device-level or rack-level, then validates the index.
 */
const magda::ModInfo* resolveModPtr(const magda::ModSelection& sel,
                                    const magda::ChainNodePath& devicePath,
                                    const magda::ModArray* deviceMods,
                                    const magda::ModArray* rackMods,
                                    const magda::ModArray* trackMods = nullptr);

/**
 * @brief Resolve a MacroSelection to a concrete MacroInfo pointer.
 */
const magda::MacroInfo* resolveMacroPtr(const magda::MacroSelection& sel,
                                        const magda::ChainNodePath& devicePath,
                                        const magda::MacroArray* deviceMacros,
                                        const magda::MacroArray* rackMacros,
                                        const magda::MacroArray* trackMacros = nullptr);

/**
 * @brief Check if a device path is within the scope of a parent path.
 *
 * Used to determine whether a parameter should respond to link-mode
 * events from a given mod/macro parent.
 */
bool isInScopeOf(const magda::ChainNodePath& devicePath, const magda::ChainNodePath& parentPath);

}  // namespace magda::daw::ui
