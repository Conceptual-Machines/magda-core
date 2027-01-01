// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace magda::articulation_modulator {

/**
 * @brief Offer the states of the Articulations modulators on a device to the articulation lane, as
 *        NamedDeviceStates (#3922). Call once at start.
 */
void publishStates();

}  // namespace magda::articulation_modulator
