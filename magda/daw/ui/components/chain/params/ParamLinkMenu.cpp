// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "params/ParamLinkMenu.hpp"

#include <array>

#include "core/AutomationInfo.hpp"
#include "core/AutomationManager.hpp"
#include "core/TechnicalText.hpp"
#include "core/controllers/MidiLearnCoordinator.hpp"
#include "modulation/ModulationOwnerPath.hpp"
#include "params/ModulationBakeAction.hpp"
#include "ui/components/common/MagdaAlertWindow.hpp"

namespace magda::daw::ui {

namespace {

constexpr int kUnitNone = 7000;
constexpr int kUnitFirst = 7001;
constexpr int kUnitCustom = 7099;

using magda::TechnicalTextToken;
constexpr std::array kUnits{TechnicalTextToken::Hertz,        TechnicalTextToken::Kilohertz,
                            TechnicalTextToken::Decibels,     TechnicalTextToken::Percent,
                            TechnicalTextToken::Milliseconds, TechnicalTextToken::Seconds,
                            TechnicalTextToken::Semitones,    TechnicalTextToken::Cents};

/// What the menu calls the scope ctx.rackMacros belongs to.
juce::String enclosingOwnerLabel(const magda::ChainNodePath& devicePath) {
    return enclosingModulationOwner(devicePath).getType() == magda::ChainNodeType::Rack
               ? "Rack"
               : "Drum Grid";
}

juce::PopupMenu unitMenu(const juce::String& current) {
    juce::PopupMenu units;
    units.addItem(kUnitNone, "None", true, current.isEmpty());
    bool listed = current.isEmpty();
    for (size_t i = 0; i < kUnits.size(); ++i) {
        const auto unit = magda::technicalText(kUnits[i]);
        listed = listed || unit == current;
        units.addItem(kUnitFirst + static_cast<int>(i), unit, true, unit == current);
    }
    units.addSeparator();
    units.addItem(kUnitCustom, listed ? juce::String("Custom...") : "Custom (" + current + ")...",
                  true, !listed);
    return units;
}

void askForCustomUnit(const juce::String& current,
                      std::function<void(const juce::String&)> chosen) {
    auto* aw = new magda::MagdaAlertWindow(
        "Parameter Unit", "Enter the unit this parameter shows:", juce::MessageBoxIconType::NoIcon);
    aw->addTextEditor("unit", current, "Unit:");
    aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    aw->enterModalState(
        true, juce::ModalCallbackFunction::create([aw, chosen = std::move(chosen)](int result) {
            const auto unit = aw->getTextEditorContents("unit").trim();
            delete aw;
            if (result == 1)
                chosen(unit);
        }));
}

}  // namespace

void showParamLinkMenu(juce::Component* anchor, const ParamLinkContext& ctx,
                       const ParamLinkMenuCallbacks& callbacks) {
    if (ctx.devicePath.isPostFx())
        return;

    juce::PopupMenu menu;

    magda::ControlTarget thisTarget =
        magda::ControlTarget::pluginParam(ctx.devicePath, ctx.paramIndex);
    auto linkedMods = getLinkedMods(ctx);
    auto linkedMacros = getLinkedMacros(ctx);

    // Section: Currently linked mods/macros — unlink option only
    if (!linkedMods.empty() || !linkedMacros.empty()) {
        menu.addSectionHeader("Currently Linked");

        for (const auto& resolved : linkedMods) {
            juce::String modName = "Mod " + juce::String(resolved.modIndex + 1);
            if (resolved.scope == ResolvedModLink::Scope::Track) {
                if (ctx.trackMods && resolved.modIndex < static_cast<int>(ctx.trackMods->size()))
                    modName = magda::getModDisplayName(
                        (*ctx.trackMods)[static_cast<size_t>(resolved.modIndex)]);
            } else if (resolved.scope == ResolvedModLink::Scope::Rack) {
                if (ctx.rackMods && resolved.modIndex < static_cast<int>(ctx.rackMods->size()))
                    modName = magda::getModDisplayName(
                        (*ctx.rackMods)[static_cast<size_t>(resolved.modIndex)]);
            } else {
                if (ctx.deviceMods && resolved.modIndex < static_cast<int>(ctx.deviceMods->size()))
                    modName = magda::getModDisplayName(
                        (*ctx.deviceMods)[static_cast<size_t>(resolved.modIndex)]);
            }
            int currentAmountPercent = static_cast<int>(resolved.link.amount * 100);
            juce::String label = modName + " (" + juce::String(currentAmountPercent) + "%)";
            // Use different ID ranges per scope to avoid collisions
            int baseId = (resolved.scope == ResolvedModLink::Scope::Track)  ? 1700
                         : (resolved.scope == ResolvedModLink::Scope::Rack) ? 1600
                                                                            : 1500;
            menu.addItem(baseId + resolved.modIndex, "Unlink " + label);
        }

        for (const auto& resolved : linkedMacros) {
            juce::String macroName = "Macro " + juce::String(resolved.macroIndex + 1);
            juce::String scopeSuffix;
            if (resolved.scope == ResolvedMacroLink::Scope::Track) {
                if (ctx.trackMacros &&
                    resolved.macroIndex < static_cast<int>(ctx.trackMacros->size()))
                    macroName = magda::getMacroDisplayName(
                        resolved.macroIndex,
                        (*ctx.trackMacros)[static_cast<size_t>(resolved.macroIndex)].name);
                scopeSuffix = " - Global";
            } else if (resolved.scope == ResolvedMacroLink::Scope::Rack) {
                if (ctx.rackMacros &&
                    resolved.macroIndex < static_cast<int>(ctx.rackMacros->size()))
                    macroName = magda::getMacroDisplayName(
                        resolved.macroIndex,
                        (*ctx.rackMacros)[static_cast<size_t>(resolved.macroIndex)].name);
                scopeSuffix = " - " + enclosingOwnerLabel(ctx.devicePath);
            } else {
                if (ctx.deviceMacros &&
                    resolved.macroIndex < static_cast<int>(ctx.deviceMacros->size()))
                    macroName = magda::getMacroDisplayName(
                        resolved.macroIndex,
                        (*ctx.deviceMacros)[static_cast<size_t>(resolved.macroIndex)].name);
                scopeSuffix = " - Device";
            }
            int currentAmountPercent = static_cast<int>(resolved.link.amount * 100);
            juce::String label =
                macroName + " (" + juce::String(currentAmountPercent) + "%)" + scopeSuffix;
            int baseId = (resolved.scope == ResolvedMacroLink::Scope::Track)  ? 2200
                         : (resolved.scope == ResolvedMacroLink::Scope::Rack) ? 2100
                                                                              : 2000;
            menu.addItem(baseId + resolved.macroIndex, "Unlink " + label);
        }

        menu.addSeparator();
    }

    // Section: Link to Mod
    if (ctx.deviceMods && !ctx.deviceMods->empty()) {
        juce::PopupMenu modsMenu;
        for (size_t i = 0; i < ctx.deviceMods->size(); ++i) {
            const auto& mod = (*ctx.deviceMods)[i];
            bool alreadyLinked = mod.getLink(thisTarget) != nullptr;

            if (!alreadyLinked) {
                modsMenu.addItem(3000 + static_cast<int>(i), magda::getModDisplayName(mod));
            }
        }
        if (modsMenu.getNumItems() > 0) {
            menu.addSubMenu("Link to Mod", modsMenu);
        }
    }

    // Section: Link to Macro (Device / Rack / Global)
    {
        juce::PopupMenu macrosMenu;
        magda::ControlTarget thisTarget =
            magda::ControlTarget::pluginParam(ctx.devicePath, ctx.paramIndex);
        bool hasAnyMacros = false;

        if (ctx.deviceMacros && !ctx.deviceMacros->empty()) {
            macrosMenu.addSectionHeader("Device");
            for (size_t i = 0; i < ctx.deviceMacros->size(); ++i) {
                const auto& macro = (*ctx.deviceMacros)[i];
                bool alreadyLinked = macro.getLink(thisTarget) != nullptr;
                macrosMenu.addItem(4000 + static_cast<int>(i),
                                   magda::getMacroDisplayName(static_cast<int>(i), macro.name),
                                   true, alreadyLinked);
            }
            hasAnyMacros = true;
        }

        if (ctx.rackMacros && !ctx.rackMacros->empty()) {
            macrosMenu.addSectionHeader(enclosingOwnerLabel(ctx.devicePath));
            for (size_t i = 0; i < ctx.rackMacros->size(); ++i) {
                const auto& macro = (*ctx.rackMacros)[i];
                bool alreadyLinked = macro.getLink(thisTarget) != nullptr;
                macrosMenu.addItem(4100 + static_cast<int>(i),
                                   magda::getMacroDisplayName(static_cast<int>(i), macro.name),
                                   true, alreadyLinked);
            }
            hasAnyMacros = true;
        }

        if (ctx.trackMacros && !ctx.trackMacros->empty()) {
            macrosMenu.addSectionHeader("Global");
            for (size_t i = 0; i < ctx.trackMacros->size(); ++i) {
                const auto& macro = (*ctx.trackMacros)[i];
                bool alreadyLinked = macro.getLink(thisTarget) != nullptr;
                macrosMenu.addItem(4200 + static_cast<int>(i),
                                   magda::getMacroDisplayName(static_cast<int>(i), macro.name),
                                   true, alreadyLinked);
            }
            hasAnyMacros = true;
        }

        if (hasAnyMacros) {
            menu.addSubMenu("Link to Macro", macrosMenu);
        }
    }

    // Collected eagerly (copies) so the async menu callback doesn't rely on
    // the ctx array pointers staying alive.
    auto bakeable = collectBakeableModLinks(ctx, thisTarget);
    if (!ctx.devicePath.isPostFx()) {
        // Gate the destinations on existing automation DATA: points can only
        // add to a point curve, clips to a clip lane. No data at all (no
        // lane, or an empty lane of either type) offers both — the bake
        // retypes an empty lane to the chosen destination.
        auto& autoMgr = magda::AutomationManager::getInstance();
        const auto* existingLane = autoMgr.getLane(autoMgr.getLaneForTarget(thisTarget));
        const bool hasPoints = existingLane != nullptr && existingLane->isAbsolute() &&
                               !existingLane->absolutePoints.empty();
        const bool hasClips = existingLane != nullptr && existingLane->isClipBased() &&
                              !existingLane->clipIds.empty();
        const bool canBakePoints = !hasClips;
        const bool canBakeClip = !hasPoints;
        menu.addSeparator();
        menu.addItem(5000, "Show Automation Lane");
        menu.addItem(5001, "Bake Modulation to Automation", !bakeable.empty() && canBakePoints);
        menu.addItem(5002, "Bake Modulation to Automation Clip", !bakeable.empty() && canBakeClip);
    }

    if (callbacks.onUnitChosen) {
        menu.addSeparator();
        menu.addSubMenu("Unit", unitMenu(callbacks.currentUnit));
    }

    // MIDI section
    menu.addSeparator();
    {
        bool isLearning = magda::MidiLearnCoordinator::getInstance().isLearning(
            magda::ControlTarget::pluginParam(ctx.devicePath, ctx.paramIndex));
        int mappingCount = static_cast<int>(
            magda::BindingRegistry::getInstance()
                .findFor(magda::ControlTarget::pluginParam(ctx.devicePath, ctx.paramIndex))
                .size());

        juce::String learnLabel = isLearning ? "Cancel MIDI Learn" : "Learn MIDI";
        menu.addItem(6000, learnLabel);
        menu.addItem(6001,
                     "Clear MIDI Mapping" +
                         (mappingCount > 0 ? " (" + juce::String(mappingCount) + ")" : ""),
                     mappingCount > 0);
        menu.addItem(6002, "Edit MIDI Mapping...", false);  // greyed out (no-op)
    }

    // Show full menu
    auto safeAnchor = juce::Component::SafePointer<juce::Component>(anchor);
    auto paramIdx = ctx.paramIndex;
    auto devicePath = ctx.devicePath;
    const auto& cbs = callbacks;

    menu.showMenuAsync(juce::PopupMenu::Options(), [safeAnchor, paramIdx, devicePath, cbs,
                                                    bakeable](int result) {
        if (safeAnchor == nullptr || result == 0) {
            return;
        }

        magda::ControlTarget target = magda::ControlTarget::pluginParam(devicePath, paramIdx);

        if (result >= 1700 && result < 1800) {
            int modIndex = result - 1700;
            if (cbs.onTrackModUnlinked)
                cbs.onTrackModUnlinked(modIndex, target);
        } else if (result >= 1600 && result < 1700) {
            int modIndex = result - 1600;
            if (cbs.onRackModUnlinked)
                cbs.onRackModUnlinked(modIndex, target);
        } else if (result >= 1500 && result < 1600) {
            int modIndex = result - 1500;
            if (cbs.onModUnlinked)
                cbs.onModUnlinked(modIndex, target);
        } else if (result >= 2200 && result < 2300) {
            int macroIndex = result - 2200;
            magda::ControlTarget macroTarget =
                magda::ControlTarget::pluginParam(devicePath, paramIdx);
            if (cbs.onTrackMacroUnlinked)
                cbs.onTrackMacroUnlinked(macroIndex, macroTarget);
        } else if (result >= 2100 && result < 2200) {
            int macroIndex = result - 2100;
            magda::ControlTarget macroTarget =
                magda::ControlTarget::pluginParam(devicePath, paramIdx);
            if (cbs.onRackMacroUnlinked)
                cbs.onRackMacroUnlinked(macroIndex, macroTarget);
        } else if (result >= 2000 && result < 2100) {
            int macroIndex = result - 2000;
            magda::ControlTarget macroTarget =
                magda::ControlTarget::pluginParam(devicePath, paramIdx);
            if (cbs.onMacroUnlinked)
                cbs.onMacroUnlinked(macroIndex, macroTarget);
        } else if (result >= 3000 && result < 4000) {
            int modIndex = result - 3000;
            if (cbs.onModLinkedWithAmount) {
                cbs.onModLinkedWithAmount(modIndex, target, 1.0f);
            }
        } else if (result >= 4200 && result < 4300) {
            int macroIndex = result - 4200;
            magda::ControlTarget macroTarget =
                magda::ControlTarget::pluginParam(devicePath, paramIdx);
            if (cbs.onTrackMacroLinked)
                cbs.onTrackMacroLinked(macroIndex, macroTarget);
        } else if (result >= 4100 && result < 4200) {
            int macroIndex = result - 4100;
            magda::ControlTarget macroTarget =
                magda::ControlTarget::pluginParam(devicePath, paramIdx);
            if (cbs.onRackMacroLinked)
                cbs.onRackMacroLinked(macroIndex, macroTarget);
        } else if (result >= 4000 && result < 4100) {
            int macroIndex = result - 4000;
            if (cbs.onMacroLinked) {
                magda::ControlTarget macroTarget =
                    magda::ControlTarget::pluginParam(devicePath, paramIdx);
                cbs.onMacroLinked(macroIndex, macroTarget);
            }
        } else if (result == 5000) {
            if (cbs.onShowAutomationLane)
                cbs.onShowAutomationLane();
        } else if (result == 5001 || result == 5002) {
            performModulationBake(target, bakeable,
                                  result == 5002 ? BakeDestination::Clip : BakeDestination::Points);
            if (cbs.onShowAutomationLane)
                cbs.onShowAutomationLane();
        } else if (result == 6000) {
            bool isCurrentlyLearning = magda::MidiLearnCoordinator::getInstance().isLearning(
                magda::ControlTarget::pluginParam(devicePath, paramIdx));
            if (isCurrentlyLearning) {
                magda::MidiLearnCoordinator::getInstance().cancelLearn();
            } else {
                if (cbs.onMidiLearn)
                    cbs.onMidiLearn(devicePath, paramIdx, {});
            }
        } else if (result == 6001) {
            if (cbs.onMidiClear)
                cbs.onMidiClear(devicePath, paramIdx);
        } else if (result == 6002) {
            if (cbs.onMidiEdit)
                cbs.onMidiEdit(devicePath, paramIdx);
        } else if (result == kUnitNone && cbs.onUnitChosen) {
            cbs.onUnitChosen({});
        } else if (result >= kUnitFirst && result < kUnitFirst + static_cast<int>(kUnits.size()) &&
                   cbs.onUnitChosen) {
            cbs.onUnitChosen(
                magda::technicalText(kUnits[static_cast<size_t>(result - kUnitFirst)]));
        } else if (result == kUnitCustom && cbs.onUnitChosen) {
            askForCustomUnit(cbs.currentUnit, cbs.onUnitChosen);
        }

        if (safeAnchor != nullptr)
            safeAnchor->repaint();
    });
}

}  // namespace magda::daw::ui
