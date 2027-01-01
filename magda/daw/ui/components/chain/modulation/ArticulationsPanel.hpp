// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

#include "ModulatorPanelRegistry.hpp"
#include "core/ArticulationModulator.hpp"
#include "ui/components/common/DraggableValueLabel.hpp"

namespace magda::daw::ui {

/**
 * @brief The Articulations modulator's controls (#3922): its first key, and the states its keys
 *        pick, the picked one lit.
 *
 * A click picks a state as its key would; a double click renames it.
 */
class ArticulationsPanel final : public ModulatorPanel {
  public:
    ArticulationsPanel();
    ~ArticulationsPanel() override;

    void updateFromMod(const magda::ModInfo& mod) override;
    void followLive(const magda::ModInfo& mod) override;

    void paint(juce::Graphics& g) override;
    void resized() override;

  private:
    class StateList;

    void show(const magda::ModInfo& mod);
    void commitFirstKey();
    void rename(int state, const juce::String& name);
    void addState();
    void removeState(int state);
    using Change = std::function<void(magda::ModInfo&)>;
    void edit(const juce::String& description, Change change, Change undo);

    int modIndex_ = magda::INVALID_MOD_ID;
    magda::articulation_modulator::States states_;
    int picked_ = 0;
    magda::DraggableValueLabel firstKey_;
    juce::Viewport viewport_;
    std::unique_ptr<StateList> list_;
};

}  // namespace magda::daw::ui
