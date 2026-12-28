// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <functional>

#include "../components/common/ResizeSeam.hpp"
#include "core/Config.hpp"
#include "core/StringTable.hpp"

namespace magda {

/** @brief Drag handle in the gap beside the aux section, drawn only while in use.
 *
 * The Mixer and the Session View share the width it sets; a double-click makes it automatic. */
class PinnedSectionDivider : public juce::Component, public juce::SettableTooltipClient {
  public:
    PinnedSectionDivider() {
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        setRepaintsOnMouseActivity(true);
        setTooltip(tr("mixer.aux_width.tooltip"));
    }

    std::function<int()> currentWidth;
    std::function<void()> relayout;

    void paint(juce::Graphics& g) override {
        if (isMouseOverOrDragging())
            daw::ui::paintResizeSeam(g, *this, true);
    }

    void mouseDown(const juce::MouseEvent& event) override {
        // Screen position, because the handle moves with the drag.
        dragStartX_ = event.getScreenX();
        dragStartWidth_ = currentWidth();
        dragged_ = false;
    }

    void mouseDrag(const juce::MouseEvent& event) override {
        if (!event.mouseWasDraggedSinceMouseDown())
            return;
        dragged_ = true;
        // 0 means automatic, so a drag never stores less than 1.
        const int width = dragStartWidth_ - (event.getScreenX() - dragStartX_);
        Config::getInstance().setAuxSectionWidth(std::max(1, width));
        relayout();
        Config::getInstance().setAuxSectionWidth(currentWidth());
    }

    void mouseUp(const juce::MouseEvent&) override {
        if (dragged_)
            Config::getInstance().save();
        dragged_ = false;
    }

    void mouseDoubleClick(const juce::MouseEvent&) override {
        Config::getInstance().setAuxSectionWidth(0);
        Config::getInstance().save();
        relayout();
    }

  private:
    int dragStartX_ = 0;
    int dragStartWidth_ = 0;
    bool dragged_ = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PinnedSectionDivider)
};

}  // namespace magda
