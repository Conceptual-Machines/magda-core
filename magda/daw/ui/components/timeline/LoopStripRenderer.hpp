// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "../../themes/ActiveTheme.hpp"

namespace magda::LoopStripRenderer {

/**
 * @brief Draws the loop as a flat bar along the top of [stripTop, stripTop + stripHeight].
 *
 * Every ruler (arrangement and clip editors) calls this, so the loop's look lives here only.
 * @p xStart and @p xEnd are component-local pixels; a disabled loop draws grey.
 */
inline void draw(juce::Graphics& g, float xStart, float xEnd, int stripTop, int stripHeight,
                 int viewWidth, bool enabled) {
    const auto width = static_cast<float>(viewWidth);
    if (stripHeight <= 0 || xEnd <= xStart || xEnd < 0.0f || xStart > width)
        return;

    const auto base =
        enabled ? ActiveTheme::getColour(ActiveTheme::LOOP_MARKER) : juce::Colour(0xFF808080);
    // Clipped to the view, so extreme zoom never hands the rasteriser huge coordinates.
    const float x0 = juce::jmax(0.0f, xStart);
    const float x1 = juce::jmin(width, xEnd);
    g.setColour(base.withMultipliedAlpha(0.8f));
    g.fillRect(x0, static_cast<float>(stripTop), x1 - x0,
               static_cast<float>(juce::jmin(3, stripHeight)));
}

}  // namespace magda::LoopStripRenderer
