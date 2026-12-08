// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "TrackRowExtensions.hpp"

namespace magda {

TrackRowExtensions& TrackRowExtensions::getInstance() {
    static TrackRowExtensions instance;
    return instance;
}

void TrackRowExtensions::addAccessory(const juce::String& id, HeaderAccessory accessory) {
    overlays_.erase(id);
    accessories_[id] = {std::move(accessory), nextSerial_++};
    sendChangeMessage();
}

void TrackRowExtensions::addOverlay(const juce::String& id, LaneOverlay overlay) {
    accessories_.erase(id);
    overlays_[id] = {std::move(overlay), nextSerial_++};
    sendChangeMessage();
}

void TrackRowExtensions::remove(const juce::String& id) {
    if (accessories_.erase(id) + overlays_.erase(id) == 0)
        return;
    hidden_.erase(id);
    sendChangeMessage();
}

void TrackRowExtensions::setShown(const juce::String& id, bool shown) {
    const bool changed = shown ? hidden_.erase(id) > 0 : hidden_.insert(id).second;
    if (changed)
        sendChangeMessage();
}

bool TrackRowExtensions::isShown(const juce::String& id) const {
    return !hidden_.contains(id);
}

void TrackRowExtensions::heightsChanged() {
    sendChangeMessage();
}

int TrackRowExtensions::accessoryHeight(TrackId track) const {
    int total = 0;
    for (const auto& [id, entry] : accessories_)
        if (isShown(id) && entry.registration.height && entry.registration.create)
            total += juce::jmax(0, entry.registration.height(track));
    return total;
}

std::vector<TrackRowSource<TrackHeaderAccessory>> TrackRowExtensions::accessorySources() const {
    std::vector<TrackRowSource<TrackHeaderAccessory>> sources;
    for (const auto& [id, entry] : accessories_) {
        if (!isShown(id) || !entry.registration.height || !entry.registration.create)
            continue;
        sources.push_back({id, entry.serial, entry.registration.height, entry.registration.create});
    }
    return sources;
}

std::vector<TrackRowSource<TrackLaneOverlay>> TrackRowExtensions::overlaySources() const {
    std::vector<TrackRowSource<TrackLaneOverlay>> sources;
    for (const auto& [id, entry] : overlays_) {
        if (!isShown(id) || !entry.registration.create)
            continue;
        auto make = [create = entry.registration.create,
                     intercepts = entry.registration.interceptsMouse](TrackId track) {
            auto overlay = create(track);
            if (overlay != nullptr)
                overlay->setInterceptsMouseClicks(intercepts, intercepts);
            return overlay;
        };
        sources.push_back({id, entry.serial, {}, std::move(make)});
    }
    return sources;
}

}  // namespace magda
