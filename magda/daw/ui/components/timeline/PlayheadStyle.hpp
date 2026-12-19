// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <optional>

#include "../../themes/ActiveTheme.hpp"

namespace magda::daw::ui {

/** @brief The playback line, shared by the arrangement and every clip editor. */
inline void paintPlayheadLine(juce::Graphics& g, float x, float top, float bottom) {
    g.setColour(ActiveTheme::getColour(ActiveTheme::TEXT_PRIMARY).withAlpha(0.6f));
    g.drawLine(x, top, x, bottom, 1.5f);
}

/** @brief Repaints the playhead line where it was drawn and at @p newX, the only pixels a move
 *         changes. */
inline void repaintPlayheadMove(juce::Component& c, std::optional<int> drawnX,
                                std::optional<int> newX) {
    if (drawnX == newX)
        return;
    for (const auto x : {drawnX, newX})
        if (x)
            c.repaint(*x - 2, 0, 5, c.getHeight());
}

/** @brief Records in @p drawnX what a paint left of the line: drawn at @p x, or gone when @p x is
 *         empty. A paint whose clip misses the line leaves it where it was. */
inline void notePlayheadDrawn(juce::Graphics& g, std::optional<int> x, std::optional<int>& drawnX) {
    const auto clip = g.getClipBounds();
    const auto at = x ? x : drawnX;
    if (!at || clip.intersects(juce::Rectangle<int>(*at - 2, clip.getY(), 5, 1)))
        drawnX = x;
}

}  // namespace magda::daw::ui
