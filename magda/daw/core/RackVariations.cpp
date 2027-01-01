// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "RackVariations.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <utility>

namespace magda {

namespace {

constexpr std::array<std::pair<VariationOrder, const char*>, 3> kOrderNames{{
    {VariationOrder::Forward, "forward"},
    {VariationOrder::Backward, "backward"},
    {VariationOrder::Random, "random"},
}};

bool shareNotes(const ChainZones& a, const ChainZones& b) {
    return a.keyLow <= b.keyHigh && b.keyLow <= a.keyHigh && a.velocityLow <= b.velocityHigh &&
           b.velocityLow <= a.velocityHigh;
}

}  // namespace

int variationCountOf(const RackInfo& rack) {
    int count = 0;
    for (const auto& chain : rack.chains)
        count = std::max(count, chain.variation);
    return count;
}

std::vector<NamedVariation> namedVariationsOf(const RackInfo& rack) {
    std::map<int, juce::String> firstChains;
    for (const auto& chain : rack.chains)
        if (chain.outputIndex == 0 && chain.variation > 0)
            firstChains.try_emplace(chain.variation, chain.name);

    std::vector<NamedVariation> named;
    for (const auto& [variation, chainName] : firstChains) {
        auto name = chainName;
        while (name.isEmpty() || std::ranges::contains(named, name, &NamedVariation::name))
            name = (name + " " + juce::String(variation)).trim();
        named.push_back({variation, name});
    }
    return named;
}

void numberRoundRobin(RackInfo& rack) {
    for (auto chain = rack.chains.begin(); chain != rack.chains.end(); ++chain) {
        if (chain->zones.roundRobin && chain->variation == 0) {
            int before = 0;
            for (auto earlier = rack.chains.begin(); earlier != chain; ++earlier)
                if (shareNotes(chain->zones, earlier->zones))
                    before = std::max(before, earlier->variation);
            chain->variation = std::min(before + 1, ChainInfo::kMaxVariation);
            // The switch was on a tab that showed; the number's tab is newer than the choice.
            if (rack.chainTabs >= 0)
                rack.chainTabs |= chain_tabs::Variation;
        }
        chain->zones.roundRobin = false;
    }
}

juce::String variationOrderName(VariationOrder order) {
    for (const auto& [value, name] : kOrderNames)
        if (value == order)
            return name;
    return kOrderNames.front().second;
}

std::optional<VariationOrder> variationOrderFromName(const juce::String& name) {
    for (const auto& [value, text] : kOrderNames)
        if (name.equalsIgnoreCase(text))
            return value;
    return std::nullopt;
}

}  // namespace magda
