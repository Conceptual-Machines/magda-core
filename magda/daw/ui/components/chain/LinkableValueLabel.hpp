// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

#include "core/ChainNodePath.hpp"
#include "core/ControlTarget.hpp"
#include "core/LinkModeManager.hpp"
#include "ui/components/common/DraggableValueLabel.hpp"

namespace magda::daw::ui {

/**
 * @brief A value field that links to macros and modifiers the way a device parameter does
 * (#3533): click or drag in link mode to set the amount, or drop a macro or modifier on it.
 * The parameter overlay shows each link's amount in link mode and its movement outside it.
 */
class LinkableValueLabel : public magda::DraggableValueLabel,
                           public juce::DragAndDropTarget,
                           public magda::LinkModeManagerListener,
                           private juce::Timer {
  public:
    explicit LinkableValueLabel(Format format = Format::Raw);
    ~LinkableValueLabel() override;

    /// @p ownerPath is the rack whose macros and modifiers, and those around it, can link here.
    void setLinkTarget(const magda::ControlTarget& target, const magda::ChainNodePath& ownerPath);

    /// Where a value sits across the field, 0 to 1, as the field draws it. Linear by default.
    std::function<float(double)> displayProportion;

    void paintOverChildren(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

    void modLinkModeChanged(bool active, const magda::ModSelection& selection) override;
    void macroLinkModeChanged(bool active, const magda::MacroSelection& selection) override;

  private:
    void timerCallback() override;
    bool inLinkMode() const {
        return linkMacro_.isValid() || linkMod_.isValid();
    }
    /// The active link's amount, or nullopt when this field is not linked to it yet.
    std::optional<float> activeLinkAmount() const;
    void setActiveLinkAmount(float amount);
    void showAmount(float amount);

    magda::ControlTarget target_;
    magda::ChainNodePath ownerPath_;
    magda::MacroSelection linkMacro_;
    magda::ModSelection linkMod_;
    bool dragOver_ = false;

    bool amountDrag_ = false;
    bool amountMoved_ = false;
    float dragStartAmount_ = 0.0f;
    float dragAmount_ = 0.0f;
    int dragStartY_ = 0;
    juce::Label amountLabel_;

    /// What the overlay last drew, so the timer repaints only when it moves.
    float paintedModulation_ = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LinkableValueLabel)
};

}  // namespace magda::daw::ui
