// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file RackVariations.hpp
 * @brief The variations of a rack's chains, of which each hit plays one (#3915).
 */
#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <vector>

#include "RackInfo.hpp"

namespace magda {

/// The highest variation number any chain of @p rack has, or 0.
int variationCountOf(const RackInfo& rack);

/** @brief One variation a rack plays, and what the articulation lane calls it (#3921). */
struct NamedVariation {
    int variation = 0;
    juce::String name;

    bool operator==(const NamedVariation&) const = default;
};

/**
 * @brief The variations @p rack plays, in order, each named after its first chain.
 *
 * A name an earlier variation has gets the variation's number added, so no two are the same.
 */
std::vector<NamedVariation> namedVariationsOf(const RackInfo& rack);

/**
 * @brief Gives each round-robin chain without a variation one, and clears the switch.
 *
 * It takes the number after the earlier chains it shares notes and velocities with, so chains that
 * took turns still do, in the same order. The rack then shows the tab of the numbers.
 */
void numberRoundRobin(RackInfo& rack);

/// "forward", "backward" or "random", as projects and the Remote API write the order.
juce::String variationOrderName(VariationOrder order);
std::optional<VariationOrder> variationOrderFromName(const juce::String& name);

}  // namespace magda
