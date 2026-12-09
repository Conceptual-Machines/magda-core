// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RackSnapshot.hpp"

#include "RackInfo.hpp"

namespace magda {

bool ElementSnapshot::operator==(const ElementSnapshot& other) const {
    return device == other.device && rack == other.rack;
}

bool ChainSnapshot::operator==(const ChainSnapshot& other) const {
    return id == other.id && name == other.name && volume == other.volume && pan == other.pan &&
           muted == other.muted && solo == other.solo && bypassed == other.bypassed &&
           noteDelay == other.noteDelay && elements == other.elements;
}

bool RackSnapshot::operator==(const RackSnapshot& other) const {
    return id == other.id && name == other.name && bypassed == other.bypassed &&
           chains == other.chains;
}

namespace {

DeviceSnapshot snapshotOf(const DeviceInfo& device) {
    DeviceSnapshot out;
    out.id = device.id;
    out.name = device.name;
    out.pluginId = device.pluginId;
    out.format = device.format;
    out.bypassed = device.bypassed;
    out.state = device.pluginState;
    out.parameters.reserve(device.parameters.size());
    for (const auto& parameter : device.parameters)
        out.parameters.push_back({parameter.paramIndex, parameter.name, parameter.currentValue});
    return out;
}

}  // namespace

RackSnapshot snapshotOf(const RackInfo& rack) {
    RackSnapshot out;
    out.id = rack.id;
    out.name = rack.name;
    out.bypassed = rack.bypassed;
    out.chains.reserve(rack.chains.size());
    for (const auto& chain : rack.chains) {
        ChainSnapshot snapshot;
        snapshot.id = chain.id;
        snapshot.name = chain.name;
        snapshot.volume = chain.volume;
        snapshot.pan = chain.pan;
        snapshot.muted = chain.muted;
        snapshot.solo = chain.solo;
        snapshot.bypassed = chain.bypassed;
        snapshot.noteDelay = chain.noteDelay;
        for (const auto& element : chain.elements) {
            ElementSnapshot step;
            if (isRack(element))
                step.rack.push_back(snapshotOf(getRack(element)));
            else
                step.device = snapshotOf(getDevice(element));
            snapshot.elements.push_back(std::move(step));
        }
        out.chains.push_back(std::move(snapshot));
    }
    return out;
}

}  // namespace magda
