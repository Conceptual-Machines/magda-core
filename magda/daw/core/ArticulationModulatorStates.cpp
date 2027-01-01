// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArticulationModulatorStates.hpp"

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

#include "ArticulationModulator.hpp"
#include "ChainWalk.hpp"
#include "NamedDeviceStates.hpp"
#include "TrackManager.hpp"

namespace magda::articulation_modulator {

namespace {

using Named = std::vector<NamedDeviceState>;

/// A state number names the same state of every modulator on @p device; the first one's name wins.
Named namedStatesOf(const DeviceInfo& device) {
    Named named;
    for (const auto& mod : device.mods) {
        if (!mod.enabled || !isArticulations(mod))
            continue;
        const auto states = statesOf(mod);
        for (int state = static_cast<int>(named.size()); state < states.size(); ++state) {
            auto name = states.names[static_cast<std::size_t>(state)];
            // The lane finds a state by its name, so no two may be the same.
            while (name.isEmpty() || std::ranges::contains(named, name, &NamedDeviceState::name))
                name = (name + " " + juce::String(state + 1)).trim();
            named.push_back({name, state});
        }
    }
    return named;
}

/** @brief Answers for the modulators, and tells the lane when what they offer changes. */
class Publisher : private TrackManagerListener {
  public:
    Publisher() {
        NamedDeviceStates::getInstance().add("articulations-modulator", namedStatesOf);
        TrackManager::getInstance().addListener(this);
    }
    ~Publisher() override {
        TrackManager::getInstance().removeListener(this);
    }

  private:
    using Offered = std::map<DeviceId, Named>;

    void check(TrackId trackId) {
        const auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track == nullptr)
            return;
        Offered offered;
        chain_walk::forEachDevice(track->chain.fxChainElements, ChainNodePath::trackLevel(trackId),
                                  chain_walk::Pads::Enter,
                                  [&](const DeviceInfo& device, const ChainNodePath&) {
                                      if (auto named = namedStatesOf(device); !named.empty())
                                          offered[device.id] = std::move(named);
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
    void deviceModifiersChanged(TrackId trackId) override {
        check(trackId);
    }

    std::map<TrackId, Offered> told_;
};

}  // namespace

void publishStates() {
    static const Publisher publisher;
}

}  // namespace magda::articulation_modulator
