// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ModulatorPanelRegistry.hpp"

#include <map>

#include "ArticulationsPanel.hpp"

namespace magda::daw::ui {

namespace {

// Registered before main and read on the message thread, so it needs no lock.
std::map<juce::String, ModulatorPanelFactory>& factories() {
    static std::map<juce::String, ModulatorPanelFactory> instance{
        {magda::articulation_modulator::kTypeId,
         [](const magda::ModInfo&) { return std::make_unique<ArticulationsPanel>(); }}};
    return instance;
}

}  // namespace

bool registerModulatorPanel(const juce::String& typeId, ModulatorPanelFactory factory) {
    if (typeId.isEmpty() || !factory)
        return false;
    return factories().emplace(typeId, std::move(factory)).second;
}

std::unique_ptr<ModulatorPanel> createModulatorPanel(const magda::ModInfo& mod) {
    if (mod.type != magda::ModType::Extension)
        return nullptr;
    const auto found = factories().find(mod.extensionType);
    return found != factories().end() ? found->second(mod) : nullptr;
}

}  // namespace magda::daw::ui
