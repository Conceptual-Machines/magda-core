// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "../core/EditOperation.hpp"
#include "ProjectInfo.hpp"

namespace magda {

/// The marker list as markers.setAll takes it, each marker with its id (#3526).
inline juce::var markersParam(const std::vector<ProjectTimelineMarker>& markers) {
    juce::Array<juce::var> items;
    for (const auto& marker : markers)
        items.add(editParams({{"id", marker.id},
                              {"name", marker.name},
                              {"beat", marker.positionBeats},
                              {"colourArgb", static_cast<juce::int64>(marker.colourArgb)}}));
    return editParams({{"markers", items}});
}

inline EditForm markersForm(const std::vector<ProjectTimelineMarker>& before,
                            const std::vector<ProjectTimelineMarker>& after) {
    return setterForm("markers.setAll", markersParam(after), markersParam(before));
}

}  // namespace magda
