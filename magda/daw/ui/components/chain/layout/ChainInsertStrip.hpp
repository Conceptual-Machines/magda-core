// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <optional>
#include <vector>

#include "ChainInsertSlot.hpp"

namespace magda::daw::ui {

/**
 * @brief The + strip that shows on a device's edge after the pointer rests there (#3635).
 *
 * It lives in the chain's container. As it fades in, the owner slides the devices from its slot on
 * to the right to make room. It never shows while a mouse button is down or while the owner says
 * a drag is under way.
 */
class ChainInsertStrip : public juce::Component, private juce::Timer {
  public:
    /// The devices' bounds in signal order, in the container's coordinates.
    using NodeBounds = std::function<std::vector<juce::Rectangle<int>>()>;

    /** @brief @p hoverArea holds the container's view and the margin left of it. */
    ChainInsertStrip(juce::Component& hoverArea, juce::Component& container, NodeBounds nodeBounds);
    ~ChainInsertStrip() override;

    /// Called on a click with the chain index to insert at; the strip stays until release().
    std::function<void(int index)> onInsert;
    /// True while a reorder or a drop is under way.
    std::function<bool()> isSuppressed;
    /// The slot whose gap the owner opens, or none once the strip goes.
    std::function<void(std::optional<int> index)> onGapChanged;

    /** @brief Hides the strip, once whatever its click opened is done. */
    void release();

    /** @brief Follows the devices after a layout that moved them, as a zoom does. */
    void devicesMoved();

    void paint(juce::Graphics& g) override;
    void mouseUp(const juce::MouseEvent& e) override;

    static constexpr int kDwellMs = 400;
    static constexpr int kSlideMs = 150;

    /** @brief Moves @p component to @p bounds, sliding at the strip's pace when @p slide is set. */
    static void place(juce::Component& component, juce::Rectangle<int> bounds, bool slide);

    /** @brief Whether the pointer is on a button when it is over @p component. */
    static bool isOverButton(juce::Component& component);

    /** @brief Where @p component is, or where its slide ends. */
    static juce::Rectangle<int> restingBounds(juce::Component& component);

  private:
    class Tracker;

    void pointerMoved(juce::Point<int> containerPoint, bool buttonDown, bool overStrip);
    void pointerLeft();
    /// A gap opening or closing now would slide the button out from under the click (#3827).
    void pointerOnButton();
    bool inReach(juce::Point<int> containerPoint) const;
    std::optional<ChainInsertSlot> slotAt(juce::Point<int> containerPoint) const;
    void show(const ChainInsertSlot& slot);
    void hide();
    void timerCallback() override;

    juce::Component& hoverArea_;
    juce::Component& container_;
    NodeBounds nodeBounds_;
    std::unique_ptr<Tracker> tracker_;
    std::optional<int> pendingIndex_;
    std::optional<ChainInsertSlot> shown_;
    bool held_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChainInsertStrip)
};

}  // namespace magda::daw::ui
