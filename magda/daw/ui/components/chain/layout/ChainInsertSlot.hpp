// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ChainInsertSlot.hpp
 * @brief Where a chain's insert strip shows, from the pointer and the device bounds (#3635).
 */

#pragma once

#include <juce_graphics/juce_graphics.h>

#include <optional>
#include <span>

namespace magda::daw::ui {

/** @brief An insert position: the chain index, and the strip's bounds once its gap is open. */
struct ChainInsertSlot {
    int index = 0;
    juce::Rectangle<int> strip;
    /// Where the pointer keeps the strip showing once the gap is open.
    juce::Rectangle<int> openZone;

    bool operator==(const ChainInsertSlot&) const = default;
};

namespace chain_insert {
inline constexpr int kStripWidth = 12;
/// How far the devices after the slot slide to make room, and the strip's full width with its knob.
inline constexpr int kOpenWidth = 16;
/// How far past a gap into each device the gap's hover zone reaches.
inline constexpr int kEdgeReach = 6;
/// The hover zone along the first device's left edge, where there is no gap.
inline constexpr int kFirstEdgeReach = 8;
inline constexpr int kStripInset = 10;
}  // namespace chain_insert

/**
 * @brief The slot under @p point among @p nodes, left to right in the container's coordinates.
 *
 * A gap's zone is the gap and the edges of the devices beside it; before the first device it is
 * that device's left edge. The zone starts below the device headers, where a drag starts. The
 * strip is placed for the devices from the slot on having slid kOpenWidth to the right.
 */
inline std::optional<ChainInsertSlot> findChainInsertSlot(
    std::span<const juce::Rectangle<int>> nodes, juce::Point<int> point, int headerHeight) {
    using namespace chain_insert;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto& right = nodes[i];
        const auto& left = i == 0 ? right : nodes[i - 1];
        const int top = juce::jmax(left.getY(), right.getY());
        const int bottom = juce::jmin(left.getBottom(), right.getBottom());
        if (point.y < top + headerHeight || point.y >= bottom)
            continue;

        const int zoneStart = i == 0 ? right.getX() : left.getRight() - kEdgeReach;
        const int zoneEnd = i == 0 ? right.getX() + kFirstEdgeReach : right.getX() + kEdgeReach;
        if (point.x < zoneStart || point.x >= zoneEnd)
            continue;

        const int stripX = i == 0 ? right.getX() : (left.getRight() + right.getX()) / 2;
        const auto strip =
            juce::Rectangle<int>(stripX, top, kOpenWidth, bottom - top).reduced(0, kStripInset);
        const int openStart = i == 0 ? right.getX() : zoneStart;
        const int openEnd = zoneEnd + kOpenWidth;
        const auto openZone = juce::Rectangle<int>::leftTopRightBottom(
            openStart, top + headerHeight, openEnd, bottom);
        return ChainInsertSlot{static_cast<int>(i), strip, openZone};
    }
    return std::nullopt;
}

}  // namespace magda::daw::ui
