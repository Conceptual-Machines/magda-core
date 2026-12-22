// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>

namespace magda::pinned_section {

/** Width of the aux section beside the master. It takes the room the tracks leave free, and at
 * least half when they would fill more; aux strips that don't fit scroll (#3778). */
inline int visibleWidth(int pinnedWidth, int tracksWidth, int availableWidth) {
    const int besideTracks = availableWidth - tracksWidth;
    return std::clamp(std::max(availableWidth / 2, besideTracks), 0, pinnedWidth);
}

}  // namespace magda::pinned_section
