// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ModifierReadouts.hpp"

#include <cmath>
#include <magda/sdk/tap/ValueTap.hpp>

#include "core/ChainWalk.hpp"
#include "core/ControlTarget.hpp"
#include "core/TrackManager.hpp"
#include "exec/EngineSession.hpp"

namespace magda::daw::engine_host {

void ModifierReadouts::collect(const std::vector<TrackInfo>& tracks, const TrackInfo& master) {
    readouts_.clear();

    const auto add = [this](const std::vector<ModInfo>& mods, const ChainNodePath& path) {
        for (const auto& mod : mods) {
            if (mod.type != ModType::Envelope && mod.type != ModType::Follower)
                continue;
            const auto key = engine::modifierKeyFor(ControlTarget::modParam(path, mod.id, 0));
            if (!key.has_value())
                continue;

            Readout readout{
                .path = path, .modId = mod.id, .type = mod.type, .value = *key, .stage = *key};
            if (mod.type == ModType::Envelope) {
                readout.value.index = engine::kEnvelopeLevel;
                readout.stage.index = engine::kEnvelopeStage;
            }
            readouts_.push_back(std::move(readout));
        }
    };

    const auto addTrack = [&add](const TrackInfo& track) {
        const auto trackPath = ChainNodePath::trackLevel(track.id);
        add(track.mods, trackPath);
        chain_walk::forEachNode(
            track.chain.fxChainElements, trackPath, chain_walk::Pads::Enter,
            [&add](const DeviceInfo& device, const ChainNodePath& path) { add(device.mods, path); },
            [&add](const RackInfo& rack, const ChainNodePath& path) {
                add(rack.mods, path);
                return chain_walk::Descend::Into;
            });
    };

    for (const auto& track : tracks)
        addTrack(track);
    addTrack(master);
}

std::vector<engine::ParamKey> ModifierReadouts::keys() const {
    std::vector<engine::ParamKey> keys;
    for (const auto& readout : readouts_) {
        keys.push_back(readout.value);
        if (readout.type == ModType::Envelope)
            keys.push_back(readout.stage);
    }
    return keys;
}

void ModifierReadouts::publish(const engine::EngineSession& session, TrackManager& model) const {
    // An unwritten tap holds zero, so a modifier with none reads the same.
    const auto read = [&session](const engine::ParamKey& key) {
        const auto* tap = session.valueTap(key);
        return tap != nullptr ? tap->value() : 0.0f;
    };

    for (const auto& readout : readouts_) {
        const auto stage = readout.type == ModType::Envelope
                               ? static_cast<int>(std::lround(read(readout.stage)))
                               : 0;
        model.setModLiveValue(readout.path, readout.modId, readout.type, read(readout.value),
                              stage);
    }
}

}  // namespace magda::daw::engine_host
