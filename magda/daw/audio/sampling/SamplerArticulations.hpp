// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <vector>

#include "core/DeviceInfo.hpp"
#include "plugins/sampler/SamplerZones.hpp"

namespace magda::sampler_articulations {

/** @brief The articulations @p device holds, as its state document lists them (#3892). */
std::vector<daw::audio::SamplerArticulation> articulationsOf(const DeviceInfo& device);

/**
 * @brief Offer every sampler's articulations to the articulation lane, as NamedDeviceStates.
 *
 * Message thread, once at startup; a second call does nothing.
 */
void publish();

}  // namespace magda::sampler_articulations
