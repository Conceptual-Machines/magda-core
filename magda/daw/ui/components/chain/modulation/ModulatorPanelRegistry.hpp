// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>

#include "core/ChainNodePath.hpp"
#include "core/ModInfo.hpp"

namespace magda::daw::ui {

/**
 * @brief A registered modulator type's controls, shown where a built-in modulator's are (#3638).
 *
 * updateFromMod() hands it the modulator as the model holds it; onStateChanged writes a new
 * state back, which is saved and compiled for the engine.
 */
class ModulatorPanel : public juce::Component {
  public:
    std::function<void(const juce::var& state)> onStateChanged;

    virtual void updateFromMod(const magda::ModInfo& mod) = 0;

    /// What the modulator's scope is, set before updateFromMod().
    magda::ChainNodePath ownerPath;
    /// On every display tick, the modulator as it is now.
    virtual void followLive(const magda::ModInfo& /*mod*/) {}
};

using ModulatorPanelFactory =
    std::function<std::unique_ptr<ModulatorPanel>(const magda::ModInfo& mod)>;

/// Adds the panel for modulator type @p typeId. False for an empty factory or an id that has
/// one already. Safe from a static initialiser.
bool registerModulatorPanel(const juce::String& typeId, ModulatorPanelFactory factory);

/// The panel for @p mod's extension type, or null when none is registered.
std::unique_ptr<ModulatorPanel> createModulatorPanel(const magda::ModInfo& mod);

}  // namespace magda::daw::ui
