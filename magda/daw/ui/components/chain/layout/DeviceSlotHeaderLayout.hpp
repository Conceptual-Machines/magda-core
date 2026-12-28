// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/themes/ActiveTheme.hpp"

namespace magda::daw::ui {

/** Standard arrow size for all page navigation buttons across the app. */
static constexpr int kNavArrowSize = 9;

/**
 * Creates a left or right ArrowButton with the standard app style.
 * direction: 0.5f = left, 0.0f = right (juce::ArrowButton convention)
 */
inline std::unique_ptr<juce::ArrowButton> makeNavArrowButton(const juce::String& name,
                                                             float direction) {
    return std::make_unique<juce::ArrowButton>(name, direction,
                                               ActiveTheme::getColour(ActiveTheme::TEXT_DIM));
}

/** @brief A sidebar page arrow: a small triangle in a button that takes clicks on all its bounds.
 */
class PageArrowButton final : public juce::Button {
  public:
    PageArrowButton(const juce::String& name, bool pointsUp)
        : juce::Button(name), pointsUp_(pointsUp) {}

    void paintButton(juce::Graphics& g, bool highlighted, bool /*down*/) override {
        const auto area =
            getLocalBounds().withSizeKeepingCentre(kNavArrowSize - 3, kNavArrowSize - 3).toFloat();
        const float tip = pointsUp_ ? area.getY() : area.getBottom();
        const float base = pointsUp_ ? area.getBottom() : area.getY();
        juce::Path arrow;
        arrow.addTriangle(area.getX(), base, area.getRight(), base, area.getCentreX(), tip);
        const auto colour = ActiveTheme::getColour(highlighted ? ActiveTheme::TEXT_PRIMARY
                                                               : ActiveTheme::DEVICE_DIM2);
        g.setColour(isEnabled() ? colour : colour.withMultipliedAlpha(0.35f));
        g.fillPath(arrow);
    }

  private:
    bool pointsUp_;
};

/**
 * Places a nav arrow button centred within a slice removed from the given area.
 * Takes 16 px from the specified side and centres the arrow within it.
 */
inline void placeNavArrow(juce::ArrowButton& btn, juce::Rectangle<int>& area, bool fromLeft) {
    constexpr int slot = 16;
    auto slice = fromLeft ? area.removeFromLeft(slot) : area.removeFromRight(slot);
    btn.setBounds(slice.withSizeKeepingCentre(kNavArrowSize, kNavArrowSize));
}

/**
 * Lays out the right-side buttons in a device slot header.
 *
 * Visual order (left to right): [ui?] [multiOut?] [sc?] [slider?] [power?] [delete?]
 *
 * Pass nullptr for buttons that don't apply. Invisible components are skipped.
 * Each component's visibility must be set before calling this.
 */
inline void layoutDeviceSlotHeaderRight(juce::Rectangle<int>& area, int buttonSize, int gap,
                                        juce::Component* deleteButton, juce::Component* powerButton,
                                        juce::Component* multiOutButton, juce::Component* scButton,
                                        juce::Component* gainSlider, int sliderWidth,
                                        juce::Component* uiButton) {
    auto place = [&](juce::Component* c, int size) {
        if (c == nullptr || !c->isVisible())
            return;
        c->setBounds(area.removeFromRight(size));
        area.removeFromRight(gap);
    };

    place(deleteButton, buttonSize);
    place(powerButton, buttonSize);

    if (gainSlider != nullptr) {
        gainSlider->setBounds(area.removeFromRight(sliderWidth));
        area.removeFromRight(gap);
    }

    place(scButton, buttonSize);
    place(multiOutButton, buttonSize);
    place(uiButton, buttonSize);
}

}  // namespace magda::daw::ui
