// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "ActiveTheme.hpp"
#include "FontManager.hpp"

namespace magda::themed_combo_box {

/** @brief A rounded box in the box's colours with a chevron, as the theme draws a dropdown. */
inline void draw(juce::Graphics& g, int width, int height, juce::ComboBox& box) {
    const auto bounds = juce::Rectangle<int>(0, 0, width, height).toFloat();
    constexpr float cornerRadius = 2.0f;

    g.setColour(box.findColour(juce::ComboBox::backgroundColourId));
    g.fillRoundedRectangle(bounds, cornerRadius);

    g.setColour(box.findColour(juce::ComboBox::outlineColourId));
    g.drawRoundedRectangle(bounds.reduced(0.5f), cornerRadius, 1.0f);

    constexpr float arrowHeight = 4.0f;
    constexpr float arrowWidth = 6.0f;
    const float arrowX = static_cast<float>(width) - arrowWidth - 8.0f;
    const float arrowY = static_cast<float>(height) / 2.0f;

    juce::Path arrow;
    arrow.startNewSubPath(arrowX, arrowY - arrowHeight / 2.0f);
    arrow.lineTo(arrowX + arrowWidth / 2.0f, arrowY + arrowHeight / 2.0f);
    arrow.lineTo(arrowX + arrowWidth, arrowY - arrowHeight / 2.0f);

    g.setColour(ActiveTheme::getSecondaryTextColour());
    g.strokePath(arrow, juce::PathStrokeType(1.2f));
}

inline juce::Font font() {
    return FontManager::getInstance().getUIFont(13.0f);
}

inline void positionText(juce::ComboBox& box, juce::Label& label) {
    constexpr int arrowSpace = 18;
    label.setBounds(6, 0, box.getWidth() - arrowSpace, box.getHeight());
    label.setFont(font());
}

}  // namespace magda::themed_combo_box
