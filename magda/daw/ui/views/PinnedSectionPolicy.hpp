// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <span>

namespace magda::pinned_section {

/** @brief Smallest and largest the aux section can be, along the axis it shares with the tracks. */
struct SizeLimits {
    int min = 0;
    int max = 0;
};

/** @brief Limits that keep part of both sides visible. The tracks' own size plays no part, so
 * adding or resizing one never moves the aux section. */
inline SizeLimits sizeLimits(int pinnedSize, int available, int minPinned, int minTracks) {
    const int min = std::clamp(std::min(minPinned, available / 2), 0, pinnedSize);
    return {.min = min, .max = std::clamp(available - minTracks, min, pinnedSize)};
}

/** @brief Size of the aux section: the one dragged, or the view's automatic size when chosen
 * is 0. Aux strips that don't fit scroll (#3778). */
inline int visibleSize(const SizeLimits& limits, int automatic, int chosen) {
    return std::clamp(chosen > 0 ? chosen : automatic, limits.min, limits.max);
}

/** @brief A scroll offset held to what there is to scroll. */
inline int clampScroll(int offset, int pinnedSize, int visible) {
    return std::clamp(offset, 0, std::max(0, pinnedSize - visible));
}

/** @brief The aux column at @p x from the left of the visible area, or -1. A column takes the
 * gap on its right. */
inline int columnAt(std::span<const int> widths, int gap, int visible, int scroll, int x) {
    if (x < 0 || x >= visible)
        return -1;
    int right = -scroll;
    for (std::size_t i = 0; i < widths.size(); ++i) {
        right += widths[i] + gap;
        if (x < right)
            return static_cast<int>(i);
    }
    return -1;
}

}  // namespace magda::pinned_section
