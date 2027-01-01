// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ModifierReadouts.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <magda/sdk/tap/ValueTap.hpp>
#include <span>

#include "core/ChainWalk.hpp"
#include "core/ControlTarget.hpp"
#include "core/TrackManager.hpp"
#include "exec/EngineSession.hpp"

namespace magda::daw::engine_host {

namespace {

/// What @p type's display draws, its value first.
std::span<const int> readingsOf(ModType type) {
    static constexpr std::array kEnvelope{engine::kModifierLevel, engine::kEnvelopeStage};
    static constexpr std::array kLfo{engine::kModifierLevel, engine::kLfoPhase,
                                     engine::kLfoTriggers};
    static constexpr std::array kOutput{engine::kModifierOutput};
    static constexpr std::array kReading{engine::kModulatorReading};
    switch (type) {
        case ModType::Envelope:
            return kEnvelope;
        case ModType::LFO:
            return kLfo;
        case ModType::Random:
        case ModType::Follower:
            return kOutput;
        case ModType::Extension:
            return kReading;
    }
    return {};
}

engine::ParamKey at(engine::ParamKey key, int reading) {
    key.index = reading;
    return key;
}

}  // namespace

void ModifierReadouts::collect(const std::vector<TrackInfo>& tracks, const TrackInfo& master) {
    readouts_.clear();

    const auto add = [this](const std::vector<ModInfo>& mods, const ChainNodePath& path) {
        for (const auto& mod : mods) {
            // Whatever its trigger, since a trigger change need not republish the plan.
            if (readingsOf(mod.type).empty())
                continue;
            const auto key = engine::modifierKeyFor(ControlTarget::modParam(path, mod.id, 0));
            if (key.has_value())
                readouts_.push_back({.path = path, .modId = mod.id, .type = mod.type, .key = *key});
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
    for (const auto& readout : readouts_)
        for (const int reading : readingsOf(readout.type))
            keys.push_back(at(readout.key, reading));
    return keys;
}

void ModifierReadouts::publish(const engine::EngineSession& session, TrackManager& model) const {
    // An unwritten tap holds zero, so a modifier with none reads the same.
    const auto read = [&session](const Readout& readout, int reading) {
        const auto* tap = session.valueTap(at(readout.key, reading));
        return tap != nullptr ? tap->value() : 0.0f;
    };

    for (const auto& readout : readouts_) {
        ModLiveValue live{.value = read(readout, readingsOf(readout.type).front())};
        if (readout.type == ModType::Envelope)
            live.envStage = static_cast<int>(std::lround(read(readout, engine::kEnvelopeStage)));
        if (readout.type == ModType::LFO) {
            live.phase = read(readout, engine::kLfoPhase);
            live.triggerCount =
                static_cast<std::uint32_t>(std::lround(read(readout, engine::kLfoTriggers)));
        }
        if (readout.type == ModType::Extension)
            live.reading = live.value;
        model.setModLiveValue(readout.path, readout.modId, readout.type, live);
    }
}

}  // namespace magda::daw::engine_host
