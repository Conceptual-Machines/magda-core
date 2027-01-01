// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "layout/VariationCells.hpp"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/VariationPicker.hpp"
#include "ui/themes/ActiveTheme.hpp"
#include "ui/themes/FontManager.hpp"

namespace magda::daw::ui {

namespace {
constexpr int kPitch = 19, kMinVisible = 5;
constexpr int kAllWidth = 24, kAllGap = 5;
}  // namespace

int VariationCells::countFor(int highest) {
    // Two at least, so a list without variations shows what the cells are for.
    return std::clamp(highest, 2, magda::VariationPicker::kMaxVariations);
}

void VariationCells::setArea(juce::Rectangle<int> area, int nameWidth) {
    area_ = area;
    nameWidth_ = nameWidth;
}

int VariationCells::total() const {
    return std::min(count_ + 1, magda::VariationPicker::kMaxVariations);
}

int VariationCells::visible() const {
    const int room = area_.getWidth() - nameWidth_ - kAllWidth - kAllGap;
    return std::min(total(), std::max(kMinVisible, room / kPitch));
}

juce::Rectangle<int> VariationCells::numbersArea() const {
    const int width = visible() * kPitch;
    return area_.withLeft(area_.getRight() - width).withSizeKeepingCentre(width, kHeight);
}

juce::Rectangle<int> VariationCells::nameArea() const {
    return area_.withRight(boundsOf(0).getX() - 4);
}

juce::Rectangle<int> VariationCells::boundsOf(int variation) const {
    const auto numbers = numbersArea();
    if (variation == 0)
        return numbers.withX(numbers.getX() - kAllGap - kAllWidth).withWidth(kAllWidth);
    const int cell = variation - first_;
    if (cell < 0 || cell >= visible())
        return {};
    return numbers.withX(numbers.getX() + cell * kPitch).withWidth(kPitch - 2);
}

int VariationCells::variationAt(juce::Point<int> position) const {
    if (boundsOf(0).contains(position))
        return 0;
    for (int variation = first_; variation < first_ + visible(); ++variation)
        if (boundsOf(variation).contains(position))
            return variation;
    return -1;
}

void VariationCells::paint(juce::Graphics& g, int variation) const {
    g.setFont(FontManager::getInstance().getMonoFont(9.5f));
    const auto paintCell = [&](int cell, const juce::String& text) {
        const auto bounds = boundsOf(cell);
        const bool lit = cell == variation;
        g.setColour(
            ActiveTheme::getColour(lit ? ActiveTheme::DEVICE_BLUE : ActiveTheme::DEVICE_GRAPH_BG));
        g.fillRoundedRectangle(bounds.toFloat(), 2.0f);
        g.setColour(ActiveTheme::getColour(lit ? ActiveTheme::DEVICE_BG : ActiveTheme::DEVICE_DIM));
        g.drawText(text, bounds, juce::Justification::centred, false);
    };
    paintCell(0, "All");
    for (int cell = first_; cell < first_ + visible(); ++cell) {
        if (cell <= count_) {
            paintCell(cell, juce::String(cell));
            continue;
        }
        g.setColour(ActiveTheme::getColour(ActiveTheme::DEVICE_DIM2));
        g.drawRoundedRectangle(boundsOf(cell).toFloat().reduced(0.5f), 2.0f, 1.0f);
        g.drawText("+", boundsOf(cell), juce::Justification::centred, false);
    }
}

void VariationCells::paintKeys(juce::Graphics& g, juce::Rectangle<int> strip, int firstKey,
                               int picked) const {
    if (firstKey < 0)
        return;
    g.setFont(FontManager::getInstance().getMonoFont(9.5f));
    for (int cell = first_; cell < first_ + visible() && cell <= count_; ++cell) {
        const int key = firstKey + cell - 1;
        if (key > 127)
            return;
        const auto bounds = boundsOf(cell).withY(strip.getY()).withHeight(strip.getHeight());
        g.setColour(ActiveTheme::getColour(cell == picked ? ActiveTheme::DEVICE_BLUE
                                                          : ActiveTheme::DEVICE_FIELD));
        g.fillRoundedRectangle(bounds.toFloat(), 2.0f);
        g.setColour(ActiveTheme::getColour(cell == picked ? ActiveTheme::DEVICE_BG
                                                          : ActiveTheme::DEVICE_DIM));
        g.drawText(juce::MidiMessage::getMidiNoteName(key, true, false, 3), bounds,
                   juce::Justification::centred, false);
    }
}

juce::String VariationCells::tooltipAt(juce::Point<int> position, const juce::String& what) const {
    const int variation = variationAt(position);
    if (variation < 0)
        return {};
    if (variation == 0)
        return "All: play the " + what + " on every note";
    if (variation > count_)
        return "Add variation: play the " + what + " in a new variation";
    return "Variation " + juce::String(variation) + ": play the " + what + " in this variation";
}

VariationCellBar::VariationCellBar() : juce::ScrollBar(false) {
    // A trackpad sends many small moves; a whole cell for each would run away.
    setSingleStepSize(0.25);
    setAutoHide(false);
    addListener(this);
}

void VariationCellBar::fit(const VariationCells& cells) {
    setRangeLimits(0.0, cells.total(), juce::dontSendNotification);
    setCurrentRange(getCurrentRangeStart(), cells.visible(), juce::dontSendNotification);
    notify();
}

void VariationCellBar::reveal(int variation) {
    if (variation < 1)
        return;
    const double cell = variation - 1, start = getCurrentRangeStart();
    const double last = cell + 1.0 - getCurrentRangeSize();
    setCurrentRangeStart(std::min(cell, std::max(start, last)), juce::dontSendNotification);
    notify();
}

bool VariationCellBar::scrollBy(const juce::MouseEvent& event,
                                const juce::MouseWheelDetails& wheel) {
    auto sideways = wheel;
    if (event.mods.isShiftDown() && wheel.deltaX == 0.0f)
        std::swap(sideways.deltaX, sideways.deltaY);
    if (std::abs(sideways.deltaX) <= std::abs(sideways.deltaY))
        return false;
    mouseWheelMove(event, sideways);
    // The bar's own notification comes a message later.
    notify();
    return true;
}

void VariationCellBar::scrollBarMoved(juce::ScrollBar*, double) {
    notify();
}

void VariationCellBar::notify() {
    if (onScroll)
        onScroll(juce::roundToInt(getCurrentRangeStart()) + 1);
}

}  // namespace magda::daw::ui
