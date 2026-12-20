// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackDecorationPaint.hpp"

#include "ui/themes/FontManager.hpp"

namespace magda::track_decoration {

namespace {

constexpr float kBadgeRadius = 3.0f;
constexpr float kBadgeFontSize = 9.0f;
constexpr float kHighlightFill = 0.35f;

int badgeCount(const std::vector<TrackDecoration>& decorations) {
    int count = 0;
    for (const auto& decoration : decorations)
        count += decoration.badge ? 1 : 0;
    return count;
}

// Dark text on a light chip, light text on a dark one.
juce::Colour inkFor(juce::Colour chip) {
    return chip.getPerceivedBrightness() > 0.5f ? chip.darker(2.5f) : juce::Colours::white;
}

void paintLock(juce::Graphics& g, juce::Rectangle<float> slot, juce::Colour colour) {
    const auto body = juce::Rectangle<float>(slot.getX(), slot.getCentreY() - 3.0f, kLockWidth, 8);
    g.setColour(colour);
    g.fillRoundedRectangle(body, 1.5f);
    juce::Path shackle;
    shackle.startNewSubPath(body.getX() + 2.0f, body.getY());
    shackle.lineTo(body.getX() + 2.0f, body.getY() - 2.5f);
    shackle.addCentredArc(body.getCentreX(), body.getY() - 2.5f, 2.5f, 2.5f, 0.0f,
                          -juce::MathConstants<float>::halfPi, juce::MathConstants<float>::halfPi);
    shackle.lineTo(body.getRight() - 2.0f, body.getY());
    g.strokePath(shackle, juce::PathStrokeType(1.4f));
}

void paintBadge(juce::Graphics& g, juce::Rectangle<float> area, const TrackBadge& badge) {
    g.setColour(badge.colour);
    g.fillRoundedRectangle(area, kBadgeRadius);
    const auto ink = inkFor(badge.colour);
    if (badge.iconSvg.isNotEmpty()) {
        if (auto icon = juce::Drawable::createFromImageData(badge.iconSvg.toRawUTF8(),
                                                            badge.iconSvg.getNumBytesAsUTF8())) {
            icon->replaceColour(juce::Colours::black, ink);
            icon->drawWithin(g, area.reduced(3.0f), juce::RectanglePlacement::centred, 1.0f);
            return;
        }
    }
    g.setColour(ink);
    g.setFont(FontManager::getInstance().getUIFontBold(kBadgeFontSize));
    g.drawText(badge.text.substring(0, 2), area, juce::Justification::centred, false);
}

}  // namespace

int edgesWidth(const std::vector<TrackDecoration>& decorations) {
    int count = 0;
    for (const auto& decoration : decorations)
        count += decoration.edge ? 1 : 0;
    return count * kEdgeWidth;
}

int badgesWidth(const std::vector<TrackDecoration>& decorations, bool locked) {
    const int items = badgeCount(decorations);
    int width = items * kBadgeSize + juce::jmax(0, items - 1) * kBadgeGap;
    if (locked)
        width += kLockWidth + (items > 0 ? kBadgeGap * 2 : 0);
    return width;
}

void paintEdges(juce::Graphics& g, juce::Rectangle<int> area, bool rightSide,
                const std::vector<TrackDecoration>& decorations) {
    const int total = edgesWidth(decorations);
    int x = rightSide ? area.getRight() - total : area.getX() + total - kEdgeWidth;
    for (const auto& decoration : decorations) {
        if (!decoration.edge)
            continue;
        g.setColour(*decoration.edge);
        g.fillRect(x, area.getY(), kEdgeWidth, area.getHeight());
        x += rightSide ? kEdgeWidth : -kEdgeWidth;
    }
}

void paintBadges(juce::Graphics& g, juce::Rectangle<int> row,
                 const std::vector<TrackDecoration>& decorations, bool locked,
                 juce::Colour lockColour) {
    const int width = badgesWidth(decorations, locked);
    if (width == 0)
        return;
    auto slots =
        row.withLeft(row.getRight() - width).withSizeKeepingCentre(width, kBadgeSize).toFloat();
    if (locked) {
        paintLock(g, slots.removeFromLeft(kLockWidth), lockColour);
        slots.removeFromLeft(kBadgeGap * 2.0f);
    }
    for (const auto& decoration : decorations) {
        if (!decoration.badge)
            continue;
        paintBadge(g, slots.removeFromLeft(kBadgeSize), *decoration.badge);
        slots.removeFromLeft(static_cast<float>(kBadgeGap));
    }
}

void paintHighlight(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour glow) {
    g.setColour(glow.withMultipliedAlpha(kHighlightFill));
    g.fillRect(area);
    g.setColour(glow);
    g.drawRect(area, 1);
}

juce::String tooltipWith(const juce::String& own, TrackId track) {
    auto lines = TrackDecorations::getInstance().tooltipLines(track);
    if (own.isNotEmpty())
        lines.insert(0, own);
    return lines.joinIntoString("\n");
}

}  // namespace magda::track_decoration
