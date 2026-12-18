// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "DrawerLaneExtensions.hpp"

#include <algorithm>

namespace magda {

DrawerLaneExtensions& DrawerLaneExtensions::getInstance() {
    static DrawerLaneExtensions instance;
    return instance;
}

void DrawerLaneExtensions::addLane(const juce::String& id, DrawerLane lane) {
    const auto it = std::ranges::find(lanes_, id, &Source::id);
    if (it != lanes_.end())
        it->lane = std::move(lane);
    else
        lanes_.push_back({id, std::move(lane)});
    sendChangeMessage();
}

void DrawerLaneExtensions::removeLane(const juce::String& id) {
    if (std::erase_if(lanes_, [&](const Source& source) { return source.id == id; }) > 0)
        sendChangeMessage();
}

const DrawerLane* DrawerLaneExtensions::find(const juce::String& id) const {
    const auto it = std::ranges::find(lanes_, id, &Source::id);
    return it != lanes_.end() ? &it->lane : nullptr;
}

}  // namespace magda
