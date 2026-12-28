// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <span>

namespace magda::daw::ui {

class DeviceParamLayout;
struct DeviceSlotTraits;

/// @p excludedSlots leave a compiled device's grid for controls it shows elsewhere.
/// @p internalDevice is false for a hosted plug-in, whose grid is narrower (#3827).
std::unique_ptr<DeviceParamLayout> createDeviceSlotParamLayout(
    const DeviceSlotTraits& traits, bool internalDevice, std::span<const int> excludedSlots = {});

}  // namespace magda::daw::ui
