// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <vector>

#include "core/ChainNodePath.hpp"
#include "core/ModInfo.hpp"
#include "modulation/LFOCurveEditor.hpp"

namespace magda::daw::ui {

/**
 * @brief Lists the factory and user curve presets, loads them into a curve editor and saves its
 * curve.
 *
 * The modulator panel and the curve window each have one.
 */
class CurvePresetCombo : public juce::ComboBox {
  public:
    explicit CurvePresetCombo(magda::LFOCurveEditor& editor);

    /** @brief Shows the preset the curve matches, or none once the curve is edited. */
    void syncSelection();

    void loadFactoryPreset(magda::CurvePreset preset);

    /** @brief Asks for a name and a category, then saves the curve as a user preset. */
    void showSaveDialog();

    /** @brief Takes over the other combo's user preset, when both edit the same curve. */
    void followUserPreset(const CurvePresetCombo& other);

    /// After this combo loads or saves a preset.
    std::function<void()> onPresetChanged;

    /** @brief Lists the presets again, so ones saved elsewhere appear. */
    void showPopup() override;

  private:
    /// The user preset last loaded or saved, and the modulator curve it belongs to.
    struct UserPreset {
        juce::String name;
        std::vector<magda::CurvePointData> points;
        magda::CurvePreset base = magda::CurvePreset::Custom;
        magda::ChainNodePath owner;
        int modIndex = -1;
    };

    void rebuildItems();
    void loadSelected();
    void loadUserPreset(const juce::String& name);
    void saveUserPreset(UserPreset preset);
    UserPreset currentCurveAs(const juce::String& name) const;
    void dropStaleUserPreset();
    static void showError(const juce::String& title, const juce::String& message);

    static constexpr int kUserPresetIdBase = 1000;

    magda::LFOCurveEditor& editor_;
    juce::StringArray userPresets_;
    std::optional<UserPreset> userPreset_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CurvePresetCombo)
};

}  // namespace magda::daw::ui
