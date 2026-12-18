// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file TrackDecorationPaint.hpp
 * @brief Draws extension decorations on track headers and mixer strips (#3674).
 */
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

#include "ui/state/TrackDecorations.hpp"

namespace magda::track_decoration {

inline constexpr int kEdgeWidth = 3;  // per source
inline constexpr int kBadgeSize = 16;
inline constexpr int kBadgeGap = 3;
inline constexpr int kLockWidth = 9;
inline constexpr float kLockedAlpha = 0.4f;  // what a locked track's controls fade to

int edgesWidth(const std::vector<TrackDecoration>& decorations);
/** @brief The lock and badges side by side, as paintBadges lays them out. */
int badgesWidth(const std::vector<TrackDecoration>& decorations, bool locked);

/** @brief Stacks one bar per edge at @p area's right or left side, the first source innermost. */
void paintEdges(juce::Graphics& g, juce::Rectangle<int> area, bool rightSide,
                const std::vector<TrackDecoration>& decorations);
/** @brief The lock, then each badge, right-aligned and centred vertically in @p row. */
void paintBadges(juce::Graphics& g, juce::Rectangle<int> row,
                 const std::vector<TrackDecoration>& decorations, bool locked,
                 juce::Colour lockColour);
/** @brief A fill and a 1 px rim in @p glow, whose alpha already carries the fade. */
void paintHighlight(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour glow);

/** @brief The lines a decorated track adds below its own tooltip text. */
juce::String tooltipWith(const juce::String& own, TrackId track);

}  // namespace magda::track_decoration
