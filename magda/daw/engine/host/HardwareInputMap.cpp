// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "HardwareInputMap.hpp"

#include "../../audio/io/HardwareChannels.hpp"

namespace magda::daw::engine_host {

HardwareInputMap resolveHardwareInputs(const std::optional<juce::BigInteger>& enabled,
                                       const std::map<int, juce::String>& namesByChannel,
                                       const juce::BigInteger& active,
                                       const juce::BigInteger& mono) {
    const auto usable = enabled.value_or(active);

    const auto open = active & usable;
    std::vector<int> physical;
    for (auto channel = open.findNextSetBit(0); channel >= 0;
         channel = open.findNextSetBit(channel + 1))
        physical.push_back(channel);
    const auto pairs = stereoPairs(open, mono);

    const auto packed = [&active](int channel) {
        auto index = 0;
        for (auto below = 0; below < channel; ++below)
            if (active[below])
                ++index;
        return index;
    };
    const auto fallbackName = [](int channel) { return "In " + juce::String(channel + 1); };
    const auto nameOf = [&](int channel) {
        const auto found = namesByChannel.find(channel);
        return found != namesByChannel.end() ? found->second : fallbackName(channel);
    };
    const auto indices = [&packed](std::initializer_list<int> channels) {
        std::vector<int> result;
        for (const auto channel : channels)
            result.push_back(packed(channel));
        return result;
    };

    HardwareInputMap resolved;

    // Wave-ins first, so a device's own name wins over a positional pair or a
    // fallback spelling the same thing.
    for (std::size_t i = 0; i < physical.size();) {
        const auto first = physical[i];
        const auto name = nameOf(first);
        const auto pair = i + 1 < physical.size() && nameOf(physical[i + 1]) == name;

        const auto channels = pair ? indices({first, physical[i + 1]}) : indices({first});
        resolved.emplace(name, channels);
        if (pair)
            resolved.emplace("stereo:" + name, channels);
        i += pair ? 2 : 1;
    }

    for (const auto& [left, right] : pairs) {
        const auto channels = indices({left, right});
        resolved.emplace("stereo:" + nameOf(left), channels);
        resolved.emplace("stereo:" + fallbackName(left), channels);
    }

    for (const auto channel : physical)
        resolved.emplace(fallbackName(channel), indices({channel}));

    if (!pairs.empty())
        resolved.emplace("default", indices({pairs.front().first, pairs.front().second}));
    else if (!physical.empty())
        resolved.emplace("default", indices({physical[0]}));

    return resolved;
}

}  // namespace magda::daw::engine_host
