// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <vector>

#include "ChainNoteDelay.hpp"
#include "DeviceInfo.hpp"
#include "TypeIds.hpp"

namespace magda {

struct RackInfo;
struct RackSnapshot;

/** @brief A device as a rack view reads it (#3579). */
struct DeviceSnapshot {
    struct Parameter {
        int index = -1;
        juce::String name;
        float value = 0.0f;

        bool operator==(const Parameter&) const = default;
    };

    DeviceId id = INVALID_DEVICE_ID;
    juce::String name;
    /// The device's type: its plugin id.
    juce::String pluginId;
    PluginFormat format = PluginFormat::Internal;
    bool bypassed = false;
    std::vector<Parameter> parameters;
    /// The device's saved state, as the project keeps it.
    juce::String state;

    bool operator==(const DeviceSnapshot&) const = default;
};

/** @brief One step of a chain: a device, or a nested rack. */
struct ElementSnapshot {
    DeviceSnapshot device;
    /// The nested rack, when the step is one: one entry, else none.
    std::vector<RackSnapshot> rack;

    bool isRack() const {
        return !rack.empty();
    }
    bool operator==(const ElementSnapshot&) const;
};

/** @brief A chain as a rack view reads it. Volume is in dB. */
struct ChainSnapshot {
    ChainId id = INVALID_CHAIN_ID;
    juce::String name;
    float volume = 0.0f;
    float pan = 0.0f;
    bool muted = false;
    bool solo = false;
    bool bypassed = false;
    ChainNoteDelay noteDelay;
    std::vector<ElementSnapshot> elements;

    bool operator==(const ChainSnapshot&) const;
};

/** @brief A rack's chains and devices, in order, read-only: edits go through the commands. */
struct RackSnapshot {
    RackId id = INVALID_RACK_ID;
    juce::String name;
    bool bypassed = false;
    std::vector<ChainSnapshot> chains;

    bool operator==(const RackSnapshot&) const;
};

RackSnapshot snapshotOf(const RackInfo& rack);

}  // namespace magda
