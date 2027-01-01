// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "magda/daw/core/RackVariations.hpp"
#include "magda/daw/core/TrackCommands.hpp"
#include "magda/daw/core/TrackManager.hpp"
#include "magda/daw/core/UndoManager.hpp"

// The variations of a rack's chains, and the edits that set them (#3915).

using namespace magda;

namespace {

ChainInfo roundRobin(int velocityLow, int velocityHigh) {
    ChainInfo chain;
    chain.zones.roundRobin = true;
    chain.zones.velocityLow = velocityLow;
    chain.zones.velocityHigh = velocityHigh;
    return chain;
}

std::vector<int> variationsOf(const RackInfo& rack) {
    std::vector<int> variations;
    for (const auto& chain : rack.chains)
        variations.push_back(chain.variation);
    return variations;
}

}  // namespace

TEST_CASE("Round-robin chains are numbered after those they share notes with",
          "[rack][variations][3915]") {
    RackInfo rack;
    rack.chainTabs = chain_tabs::Mix;
    rack.chains = {roundRobin(1, 127), ChainInfo{}, roundRobin(1, 127), roundRobin(1, 127)};
    numberRoundRobin(rack);
    CHECK(variationsOf(rack) == std::vector{1, 0, 2, 3});
    CHECK_FALSE(rack.chains[0].zones.roundRobin);
    CHECK(rack.chainTabs == (chain_tabs::Mix | chain_tabs::Variation));

    // Again it changes nothing.
    numberRoundRobin(rack);
    CHECK(variationsOf(rack) == std::vector{1, 0, 2, 3});

    RackInfo layered;
    layered.chains = {roundRobin(1, 64), roundRobin(65, 127), roundRobin(1, 64),
                      roundRobin(65, 127)};
    numberRoundRobin(layered);
    CHECK(variationsOf(layered) == std::vector{1, 1, 2, 2});
    CHECK(variationCountOf(layered) == 2);
}

TEST_CASE("A rack's variations are set and undone", "[rack][variations][undo][3915]") {
    auto& tracks = TrackManager::getInstance();
    auto& undo = UndoManager::getInstance();
    tracks.clearAllTracks();
    undo.clearHistory();
    const auto trackId = tracks.createTrack("Drums", TrackType::Media);
    const auto rackPath = ChainNodePath::rack(trackId, tracks.addRackToTrack(trackId, "Snare"));
    const auto chainPath = rackPath.withChain(tracks.addChainToRack(rackPath, "B"));
    const auto& rack = *tracks.getRackByPath(rackPath);
    CHECK(rack.chains.back().variation == 0);

    RackPropertyPatch rules;
    rules.variationOrder = VariationOrder::Random;
    rules.cutRepeats = true;
    rules.variationKeys = true;
    rules.variationKey = 24;
    undo.executeCommand(std::make_unique<SetRackPropertiesByPathCommand>(rackPath, rules));
    ChainPropertyPatch variation;
    variation.variation = 200;
    undo.executeCommand(std::make_unique<SetChainPropertiesByPathCommand>(chainPath, variation));
    CHECK(rack.variationOrder == VariationOrder::Random);
    CHECK(rack.cutRepeats);
    CHECK(rack.variationKeys);
    CHECK(rack.variationKey == 24);
    CHECK(rack.chains.back().variation == ChainInfo::kMaxVariation);

    undo.undo();
    CHECK(rack.chains.back().variation == 0);
    undo.undo();
    CHECK(rack.variationOrder == VariationOrder::Forward);
    CHECK_FALSE(rack.cutRepeats);
    CHECK_FALSE(rack.variationKeys);
    CHECK(rack.variationKey == 0);

    // The old switch, from a client or a script, becomes a number that undoes with it.
    ChainPropertyPatch turns;
    turns.zones = roundRobin(1, 127).zones;
    undo.executeCommand(std::make_unique<SetChainPropertiesByPathCommand>(chainPath, turns));
    CHECK(rack.chains.back().variation == 1);
    CHECK_FALSE(rack.chains.back().zones.roundRobin);
    undo.undo();
    CHECK(rack.chains.back().variation == 0);

    undo.clearHistory();
    tracks.clearAllTracks();
}
