// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace magda::interaction {

/**
 * @brief Alt pressed during a drag ignores the grid (#3870).
 *
 * Alt held at the press already means copy, so there it counts only once released and pressed
 * again.
 */
class SnapBypass {
  public:
    void press(const juce::ModifierKeys& mods) {
        armed_ = !mods.isAltDown();
    }

    /** @brief Feed the drag's current modifiers; true while the grid is to be ignored. */
    bool update(const juce::ModifierKeys& mods) {
        if (!mods.isAltDown())
            armed_ = true;
        return armed_ && mods.isAltDown();
    }

  private:
    bool armed_ = false;
};

/** @brief Repeats the drag at the pointer: a modifier change alone sends no drag event. */
inline void replayDrag() {
    if (juce::Component::isMouseButtonDownAnywhere())
        juce::Desktop::getInstance().getMainMouseSource().triggerFakeMove();
}

}  // namespace magda::interaction
