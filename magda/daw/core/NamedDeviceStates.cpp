// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "NamedDeviceStates.hpp"

#include "MidiEventGenerators.hpp"

namespace magda {

NamedDeviceStates& NamedDeviceStates::getInstance() {
    static NamedDeviceStates instance;
    return instance;
}

void NamedDeviceStates::add(const juce::String& id, Publisher publisher) {
    publishers_[id] = std::move(publisher);
    changed();
}

void NamedDeviceStates::remove(const juce::String& id) {
    if (publishers_.erase(id) > 0)
        changed();
}

void NamedDeviceStates::changed() {
    sendChangeMessage();
    MidiEventGenerators::getInstance().changed();
}

std::vector<NamedDeviceState> NamedDeviceStates::statesOf(const DeviceInfo& device) const {
    std::vector<NamedDeviceState> states;
    for (const auto& [id, publisher] : publishers_) {
        if (!publisher)
            continue;
        auto more = publisher(device);
        states.insert(states.end(), more.begin(), more.end());
    }
    return states;
}

}  // namespace magda
