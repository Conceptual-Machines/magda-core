// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file NamedDeviceStates.hpp
 * @brief Devices that publish states by name for the articulation lane to select (#3885).
 *
 * Message thread only. On playback the lane sends the device's number for the state: an extension
 * modulator on the device hears it as a ModulatorNote of Kind::State, and a MAGDA device finds a
 * StateSelectMessage in its MIDI input.
 */
#pragma once

#include <juce_events/juce_events.h>

#include <functional>
#include <map>
#include <vector>

#include "DeviceInfo.hpp"

namespace magda {

/** @brief One state a device can be told to go to. */
struct NamedDeviceState {
    juce::String name;
    /// What the device is sent to select it, 0-127.
    int number = 0;

    bool operator==(const NamedDeviceState&) const = default;
};

/** @brief Who publishes states, asked per device. */
class NamedDeviceStates : public juce::ChangeBroadcaster {
  public:
    /// The states of @p device, or none for one the publisher does not know.
    using Publisher = std::function<std::vector<NamedDeviceState>(const DeviceInfo& device)>;

    static NamedDeviceStates& getInstance();

    /** @brief Adds or replaces the publisher registered as @p id. */
    void add(const juce::String& id, Publisher publisher);
    void remove(const juce::String& id);
    /** @brief A publisher's states changed: lanes list them again and clips are compiled again. */
    void changed();

    /** @brief Every publisher's states for @p device, in publisher id order. */
    std::vector<NamedDeviceState> statesOf(const DeviceInfo& device) const;

  private:
    std::map<juce::String, Publisher> publishers_;
};

}  // namespace magda
