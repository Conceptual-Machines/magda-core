// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file RackVariations.hpp
 * @brief The variations of a rack's chains, of which each hit plays one (#3915).
 */
#pragma once

#include <juce_core/juce_core.h>

#include <optional>

#include "RackInfo.hpp"

namespace magda {

/// The highest variation number any chain of @p rack has, or 0.
int variationCountOf(const RackInfo& rack);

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
