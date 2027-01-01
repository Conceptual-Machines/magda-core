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

const ModInfo* firstIn(const ModArray& mods) {
    const auto found = std::ranges::find_if(
        mods, [](const ModInfo& mod) { return mod.enabled && isArticulations(mod); });
    return found != mods.end() ? &*found : nullptr;
}

std::vector<NamedDeviceState> namedStatesOf(const ModArray& mods) {
    std::vector<NamedDeviceState> named;
    for (const auto& mod : mods) {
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

namespace {

/** @brief Answers for the modulators, and tells the lane when what they offer changes. */
class Publisher : private TrackManagerListener {
  public:
    Publisher() {
        NamedDeviceStates::getInstance().add(
            "articulations-modulator",
            [](const DeviceInfo& device) { return namedStatesOf(device.mods); });
        TrackManager::getInstance().addListener(this);
    }
    ~Publisher() override {
        TrackManager::getInstance().removeListener(this);
    }

  private:
    /// By whether a rack or a device offers them, and its id; the track's own are a rack's of none.
    using Offered = std::map<std::pair<bool, int>, std::vector<NamedDeviceState>>;

    void check(TrackId trackId) {
        const auto* track = TrackManager::getInstance().getTrack(trackId);
        if (track == nullptr)
            return;
        Offered offered;
        const auto offer = [&offered](bool isDevice, int id, const ModArray& mods) {
            if (auto named = namedStatesOf(mods); !named.empty())
                offered[{isDevice, id}] = std::move(named);
        };
        offer(false, INVALID_RACK_ID, track->mods);
        chain_walk::forEachNode(
            track->chain.fxChainElements, ChainNodePath::trackLevel(trackId),
            chain_walk::Pads::Enter,
            [&](const DeviceInfo& device, const ChainNodePath&) {
                offer(true, device.id, device.mods);
            },
            [&](const RackInfo& rack, const ChainNodePath&) {
                offer(false, rack.id, rack.mods);
                return chain_walk::Descend::Into;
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
