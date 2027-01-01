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
#include <vector>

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
/// The first device has no gap before it: its zone is the margin left of the chain and its edge.
inline constexpr int kFirstLeadIn = 8;
inline constexpr int kFirstEdgeReach = 12;
/// The last device has no device after it: its zone runs this far past its right edge.
inline constexpr int kLastReach = 12;
/// From the last device to the strip after it.
inline constexpr int kLastLead = 3;
inline constexpr int kStripInset = 10;
}  // namespace chain_insert

/** @brief The slot after the last of @p nodes, which slides no device. */
inline ChainInsertSlot chainInsertSlotAfterLast(std::span<const juce::Rectangle<int>> nodes,
                                                int headerHeight) {
    using namespace chain_insert;
    const auto& last = nodes.back();
    const int edge = last.getRight();
    return {static_cast<int>(nodes.size()),
            juce::Rectangle<int>(edge + kLastLead, last.getY(), kOpenWidth, last.getHeight())
                .reduced(0, kStripInset),
            juce::Rectangle<int>::leftTopRightBottom(edge - kEdgeReach, last.getY() + headerHeight,
                                                     edge + kLastReach + kOpenWidth,
                                                     last.getBottom())};
}

/**
 * @brief Slot @p i among @p nodes, left to right in the container's coordinates, its gap closed.
 *
 * The strip is placed for the devices from the slot on having slid kOpenWidth to the right.
 */
inline ChainInsertSlot chainInsertSlotAt(std::span<const juce::Rectangle<int>> nodes, std::size_t i,
                                         int headerHeight) {
    using namespace chain_insert;
    if (i == nodes.size())
        return chainInsertSlotAfterLast(nodes, headerHeight);
    const auto& right = nodes[i];
    const auto& left = i == 0 ? right : nodes[i - 1];
    const int top = juce::jmax(left.getY(), right.getY());
    const int bottom = juce::jmin(left.getBottom(), right.getBottom());
    const int stripX = i == 0 ? right.getX() : (left.getRight() + right.getX()) / 2;
    const int openStart = i == 0 ? right.getX() - kFirstLeadIn : left.getRight() - kEdgeReach;
    const int openEnd = right.getX() + kOpenWidth + (i == 0 ? kFirstEdgeReach : kEdgeReach);
    return {
        static_cast<int>(i),
        juce::Rectangle<int>(stripX, top, kOpenWidth, bottom - top).reduced(0, kStripInset),
        juce::Rectangle<int>::leftTopRightBottom(openStart, top + headerHeight, openEnd, bottom)};
}

/**
 * @brief The slot under @p point among @p nodes, its gap closed.
 *
 * A gap's zone is the gap and the edges of the devices beside it; before the first device it is
 * the margin beside it and that device's left edge, and after the last device that device's right
 * edge and the space past it. The zone starts below the device headers, where
 * a drag starts.
 */
inline std::optional<ChainInsertSlot> findChainInsertSlot(
    std::span<const juce::Rectangle<int>> nodes, juce::Point<int> point, int headerHeight) {
    using namespace chain_insert;
    if (nodes.empty())
        return std::nullopt;
    for (std::size_t i = 0; i <= nodes.size(); ++i) {
        const auto slot = chainInsertSlotAt(nodes, i, headerHeight);
        const auto zone = slot.openZone.withRight(slot.openZone.getRight() - kOpenWidth);
        if (zone.contains(point))
            return slot;
    }
    return std::nullopt;
}

/**
 * @brief Whether @p point, in the container's coordinates, is on the part of it in view.
 *
 * Scrolled, the container runs on under whatever sits beside its view. The margin left of the view
 * counts only while the container's left end is in view.
 */
inline bool isChainPointInView(juce::Rectangle<int> view, juce::Point<int> containerPosition,
                               juce::Point<int> point) {
    const bool atStart = containerPosition.x >= view.getX();
    return view.withTrimmedLeft(atStart ? -chain_insert::kFirstLeadIn : 0)
        .contains(point + containerPosition);
}

/** @brief Slot @p index again, from @p nodes laid out with its gap open; none past the end. */
inline std::optional<ChainInsertSlot> openChainInsertSlot(
    std::span<const juce::Rectangle<int>> nodes, int index, int headerHeight) {
    if (nodes.empty() || index < 0 || static_cast<std::size_t>(index) > nodes.size())
        return std::nullopt;
    std::vector<juce::Rectangle<int>> closed(nodes.begin(), nodes.end());
    for (auto i = static_cast<std::size_t>(index); i < closed.size(); ++i)
        closed[i].translate(-chain_insert::kOpenWidth, 0);
    return chainInsertSlotAt(closed, static_cast<std::size_t>(index), headerHeight);
}

}  // namespace magda::daw::ui
