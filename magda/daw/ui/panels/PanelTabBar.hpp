// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>

#include "../components/common/SvgButton.hpp"
#include "content/PanelContent.hpp"
#include "state/PanelState.hpp"

namespace magda::daw::ui {

/**
 * @brief Tab bar component for TabbedPanel
 *
 * Displays horizontal row of icon buttons for switching between panel content,
 * plus an optional collapse button at one edge.
 * Sits at the bottom of the panel (footer position).
 *
 * A side panel's bar unlocks on right-click (#3550): its icons can then be dragged,
 * within the bar or onto the other side panel's bar, and + lists every side tab.
 */
class PanelTabBar : public juce::Component, public juce::DragAndDropTarget {
  public:
    static constexpr int MAX_TABS = 4;
    static constexpr int BUTTON_SIZE = 24;
    static constexpr int BUTTON_SPACING = 8;
    static constexpr int UNLOCKED_BUTTON_SPACING = 4;  // room for + and done in a 200 px panel
    static constexpr int BAR_HEIGHT = 32;
    static constexpr int COLLAPSE_BUTTON_SIZE = 20;

    explicit PanelTabBar(PanelLocation location = PanelLocation::Bottom);
    ~PanelTabBar() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    bool keyPressed(const juce::KeyPress& key) override;

    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragMove(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;

    /**
     * @brief Unlock or lock the bar for moving tabs (side panels only)
     */
    void setUnlocked(bool unlocked);

    bool isUnlocked() const {
        return unlocked_;
    }

    /**
     * @brief Set the tabs to display
     */
    void setTabs(const std::vector<PanelContentType>& tabs);

    /**
     * @brief Set the active tab index
     */
    void setActiveTab(int index);

    /**
     * @brief Get the current active tab index
     */
    int getActiveTab() const {
        return activeTabIndex_;
    }

    /**
     * @brief Update the collapse button icon for collapsed/expanded state
     */
    void setCollapseState(bool collapsed);

    /**
     * @brief Callback when a tab is clicked
     */
    std::function<void(int)> onTabClicked;

    /**
     * @brief Callback when collapse button is clicked
     */
    std::function<void()> onCollapseClicked;

  private:
    PanelLocation location_;
    bool collapsed_ = false;

    std::array<std::unique_ptr<SvgButton>, MAX_TABS> tabButtons_;
    std::unique_ptr<SvgButton> collapseButton_;
    std::unique_ptr<SvgButton> addButton_;
    std::unique_ptr<SvgButton> doneButton_;
    std::vector<PanelContentType> currentTabs_;
    int activeTabIndex_ = 0;

    bool unlocked_ = false;
    bool suppressNextClick_ = false;  // the right-click that unlocks must not also switch tabs
    int dropIndex_ = -1;              // insertion point under a tab drag, -1 when none

    void setupButton(size_t index, PanelContentType type);
    void setupCollapseButton();
    void updateCollapseIcon();
    void updateButtonStates();
    void setupUnlockButtons();
    void showAddMenu();
    int tabIndexOf(const juce::Component* component) const;
    int dropIndexAt(int x) const;
    int dropMarkerX() const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PanelTabBar)
};

}  // namespace magda::daw::ui
