// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sampling/SamplerArticulations.hpp"

#include <map>

#include "core/ChainWalk.hpp"
#include "core/DeviceState.hpp"
#include "core/NamedDeviceStates.hpp"
#include "core/SamplerDevices.hpp"
#include "core/TrackManager.hpp"

namespace magda::sampler_articulations {

namespace {

using IDs = daw::audio::SamplerStateIDs;
using States = std::vector<NamedDeviceState>;

/** @brief Answers for the samplers, and tells the lane when one's articulations change. */
class Publisher : private TrackManagerListener {
  public:
    Publisher() {
        NamedDeviceStates::getInstance().add(
            "sampler", [this](const DeviceInfo& device) { return statesOf(device); });
        TrackManager::getInstance().addListener(this);
    }
    ~Publisher() override {
        TrackManager::getInstance().removeListener(this);
    }

  private:
    /// A document's states, kept with it: an instrument's is large, and the lane asks often.
    struct Read {
        juce::String document;
        States states;
    };

    const States& statesOf(const DeviceInfo& device) {
        static const States none;
        if (!sampler_devices::isSampler(device.pluginId))
            return none;
        auto& read = read_[device.id];
        // The copy keeps the text alive and unchanged, so the same address is the same text.
        if (read.document.getCharPointer().getAddress() ==
            device.pluginState.getCharPointer().getAddress())
            return read.states;
        read.document = device.pluginState;
        read.states.clear();
        for (const auto& articulation : articulationsOf(device))
            read.states.push_back({articulation.name, articulation.key});
        return read.states;
    }

    /// Tell the lane when the track's samplers no longer offer what it was last told.
    void check(TrackId trackId) {
        const auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track == nullptr)
            return;
        std::map<DeviceId, States> offered;
        chain_walk::forEachDevice(track->chain.fxChainElements, ChainNodePath::trackLevel(trackId),
                                  chain_walk::Pads::Enter,
                                  [&](const DeviceInfo& device, const ChainNodePath&) {
                                      if (const auto& states = statesOf(device); !states.empty())
                                          offered[device.id] = states;
                                      return true;
                                  });
        auto& told = told_[trackId];
        if (told == offered)
            return;
        told = std::move(offered);
        NamedDeviceStates::getInstance().changed();
    }

    void tracksChanged() override {}
    void trackDevicesChanged(TrackId trackId) override {
        check(trackId);
    }
    void devicePropertyChanged(const ChainNodePath& path) override {
        check(path.trackId);
    }

    std::map<DeviceId, Read> read_;
    std::map<TrackId, std::map<DeviceId, States>> told_;
};

}  // namespace

std::vector<daw::audio::SamplerArticulation> articulationsOf(const DeviceInfo& device) {
    std::vector<daw::audio::SamplerArticulation> found;
    if (!sampler_devices::isSampler(device.pluginId))
        return found;
    const auto doc = device_state::decode(device.pluginState);
    if (!doc)
        return found;
    for (const auto& child : doc->root.children)
        if (child.type == IDs::articulation.toString())
            found.push_back(
                {child.props[IDs::name].toString(), static_cast<int>(child.props[IDs::key])});
    return found;
}

void publish() {
    static const Publisher publisher;
}

}  // namespace magda::sampler_articulations
