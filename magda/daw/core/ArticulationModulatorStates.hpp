// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "ModInfo.hpp"
#include "NamedDeviceStates.hpp"

namespace magda::articulation_modulator {

/// The first Articulations modulator of @p mods that is switched on, or nullptr.
const ModInfo* firstIn(const ModArray& mods);

/**
 * @brief The states of the Articulations modulators among @p mods, as the lane names them (#3922).
 *
 * A number means the same state of every one of them; the first one's name for it is used.
 */
std::vector<NamedDeviceState> namedStatesOf(const ModArray& mods);

/**
 * @brief Offer a device's modulator states as NamedDeviceStates, and tell the lane when those of a
 *        device, rack or track change. Call once at start.
 */
void publishStates();

}  // namespace magda::articulation_modulator
