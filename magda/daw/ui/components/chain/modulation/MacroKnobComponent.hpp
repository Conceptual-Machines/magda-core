// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <map>

#include "core/LinkModeManager.hpp"
#include "core/MacroInfo.hpp"
#include "core/SelectionManager.hpp"
#include "core/controllers/BindingRegistry.hpp"
#include "core/controllers/ControllerRegistry.hpp"
#include "ui/components/common/SvgButton.hpp"
#include "ui/components/common/TextSlider.hpp"

namespace magda::daw::ui {

/**
 * @brief A single macro knob with label, value slider, and link button
 *
 * Supports drag-and-drop: drag from this knob onto a ParamSlotComponent to create a link.
 *
 * Layout (vertical, ~60px wide):
 * +-----------+
 * | Macro 1   |  <- name label (editable on double-click)
 * |   0.50    |  <- value slider (0.0 to 1.0)
 * |   [Link]  |  <- link button (toggle link mode)
 * +-----------+
 *
 * Clicking the main area opens the macro editor side panel.
 * Clicking the link button enters link mode for this macro.
 */
class MacroKnobComponent : public juce::Component,
                           public juce::TooltipClient,
                           public magda::LinkModeManagerListener,
                           public magda::BindingRegistryListener,
                           public magda::ControllerRegistryListener,
                           public magda::SelectionManagerListener {
  public:
    explicit MacroKnobComponent(int macroIndex);
    ~MacroKnobComponent() override;

    // Set macro info from data model
    void setMacroInfo(const magda::MacroInfo& macro);

    // Lightweight value-only update — avoids the full setMacroInfo teardown so
    // high-rate controller writes don't congest the message thread rebuilding
    // name labels, link menus, etc. Use when only the knob position changed.
    void setValueOnly(float value);

    // Set available devices for linking (name and deviceId pairs)
    void setAvailableTargets(const std::vector<std::pair<magda::DeviceId, juce::String>>& devices);

    // Set parameter names per device (for the link menu)
    void setDeviceParamNames(
        const std::map<magda::DeviceId, std::vector<juce::String>>& paramNames);

    // Set the modifiers (LFOs etc.) the macro can target via the "Modulators"
    // submenu in the link picker. Same scope as the macro itself — the parent
    // that owns this knob populates this from its track/rack/device mods list.
    void setAvailableModifiers(const std::vector<std::pair<magda::ModId, juce::String>>& mods);

    // Set parent path for drag-and-drop identification
    void setParentPath(const magda::ChainNodePath& path) {
        parentPath_ = path;
        refreshAutomapState();     // compute initial dot visibility now that path is known
        updateAutomationTarget();  // wire valueSlider_ to AutomationManager for the highlight
    }
    const magda::ChainNodePath& getParentPath() const {
        return parentPath_;
    }
    int getMacroIndex() const {
        return macroIndex_;
    }

    // Selection state
    void setSelected(bool selected);
    bool isSelected() const {
        return selected_;
    }

    // Callbacks
    std::function<void(float)> onValueChanged;
    std::function<void(magda::ControlTarget)> onTargetChanged;
    std::function<void(magda::ControlTarget)>
        onLinkRemoved;                        // Called when individual link is removed
    std::function<void()> onAllLinksCleared;  // Called when "Clear All Links" clears all links
    std::function<void(juce::String)> onNameChanged;
    std::function<void()> onClicked;  // Selection callback

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    juce::String getTooltip() override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    // Drag-and-drop description prefix
    static constexpr const char* DRAG_PREFIX = "macro_drag:";

  private:
    // LinkModeManagerListener implementation
    void macroLinkModeChanged(bool active, const magda::MacroSelection& selection) override;

    // BindingRegistryListener
    void bindingRegistryChanged(magda::BindingScope) override {
        refreshAutomapState();
    }

    // ControllerRegistryListener — a controller's enabled state flip changes
    // which bindings count as active, so the indicator must refresh.
    void controllerRegistryChanged() override {
        refreshAutomapState();
    }

    // SelectionManagerListener (only care about chain-node focus changes)
    void selectionTypeChanged(magda::SelectionType) override {}
    void chainNodeSelectionChanged(const magda::ChainNodePath&) override {
        refreshAutomapState();
    }
    void chainNodeReselected(const magda::ChainNodePath&) override {
        refreshAutomapState();
    }

    void refreshAutomapState();
    void updateAutomationTarget();
    magda::AutomationTarget makeAutomationTarget() const;
    void beginAutomationGesture();
    void endAutomationGesture();

    void showLinkMenu();
    void onNameLabelEdited();
    void onLinkButtonClicked();

    int macroIndex_;
    bool hasAutomap_ = false;
    bool automapShadowed_ = false;    // automap binding exists but a Learn
                                      // override on the same CC is in effect —
                                      // dot paints grey instead of green.
    bool hasLearnedBinding_ = false;  // user-mapped (ControlTarget DeviceMacro)
                                      // binding for this macro — paints orange
                                      // instead of green to flag "your mapping,
                                      // not a profile default".
    juce::Label nameLabel_;
    TextSlider valueSlider_{TextSlider::Format::Decimal};
    std::unique_ptr<magda::SvgButton> linkButton_;
    magda::MacroInfo currentMacro_;
    std::vector<std::pair<magda::DeviceId, juce::String>> availableTargets_;
    std::map<magda::DeviceId, std::vector<juce::String>> deviceParamNames_;
    std::vector<std::pair<magda::ModId, juce::String>> availableModifiers_;
    bool selected_ = false;
    magda::ChainNodePath parentPath_;  // For drag-and-drop identification

    // Drag state
    juce::Point<int> dragStartPos_;
    bool isDragging_ = false;
    bool isKnobDragging_ = false;    // True while a click on the knob is in progress
    bool knobValueDragged_ = false;  // True once a drag has actually changed the value;
                                     // distinguishes a pure click-on-knob (selects) from
                                     // a value drag (suppresses selection).
    float dragStartValue_ = 0.0f;    // Value when knob drag started
    static constexpr int DRAG_THRESHOLD = 5;

    // Helper to get knob bounds for hit testing
    juce::Rectangle<int> getKnobBounds() const;

    juce::Rectangle<int> valueArea() const;

    static constexpr int CARD_PADDING = 8;
    static constexpr int NAME_LABEL_HEIGHT = 15;
    static constexpr int VALUE_SLIDER_HEIGHT = 14;
    static constexpr int LINK_BUTTON_HEIGHT = 11;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MacroKnobComponent)
};

}  // namespace magda::daw::ui
