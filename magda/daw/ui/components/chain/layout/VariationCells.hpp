// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

namespace magda::daw::ui {

/**
 * @brief The cells of a list row that set its variation (#3916): All, the numbers, and a + that
 *        starts the next variation.
 *
 * Variation 0 is All. The numbers keep to the right of the row and scroll together in every row
 * of a list, by its VariationCellBar.
 */
class VariationCells {
  public:
    static constexpr int kHeight = 20;

    /** @brief How many numbers a list shows whose highest variation in use is @p highest. */
    static int countFor(int highest);

    /** @brief Lay out in @p area, leaving @p nameWidth at its left if five cells still fit. */
    void setArea(juce::Rectangle<int> area, int nameWidth);
    void setCount(int count) {
        count_ = count;
    }
    /// The number in the leftmost cell.
    void setFirst(int first) {
        first_ = first;
    }

    /// The numbers and the +, and how many of them fit.
    int total() const;
    int visible() const;
    /// Where the numbers and the + are.
    juce::Rectangle<int> numbersArea() const;
    /// What is left of the area for the row's name.
    juce::Rectangle<int> nameArea() const;
    /// The cell of @p variation; empty when it is scrolled out.
    juce::Rectangle<int> boundsOf(int variation) const;
    /// The variation a click at @p position sets, or -1.
    int variationAt(juce::Point<int> position) const;

    void paint(juce::Graphics& g, int variation) const;
    /** @brief Above the rows, in @p strip, name the key over each number (#3918). @p firstKey is
     *         the key of variation 1, or -1 for none; @p picked the variation to light. */
    void paintKeys(juce::Graphics& g, juce::Rectangle<int> strip, int firstKey, int picked) const;
    /// The tooltip at @p position for a row that is a @p what, or nothing.
    juce::String tooltipAt(juce::Point<int> position, const juce::String& what) const;

  private:
    juce::Rectangle<int> area_;
    int nameWidth_ = 0;
    int count_ = 0;
    int first_ = 1;
};

/**
 * @brief Scrolls the variation cells of every row of a list together, one unit a cell.
 */
class VariationCellBar : public juce::ScrollBar, private juce::ScrollBar::Listener {
  public:
    static constexpr int kHeight = 6;

    VariationCellBar();

    /// The number the leftmost cell shows now.
    std::function<void(int first)> onScroll;

    /** @brief Take the cells' range, and tell the rows where it starts. */
    void fit(const VariationCells& cells);
    /** @brief Scroll until the cell of @p variation shows. */
    void reveal(int variation);
    /** @brief Scroll by a sideways wheel, or one with shift held; false for any other. */
    bool scrollBy(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel);

  private:
    void scrollBarMoved(juce::ScrollBar* bar, double start) override;
    void notify();
};

}  // namespace magda::daw::ui
