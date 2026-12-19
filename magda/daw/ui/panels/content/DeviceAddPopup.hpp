// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "core/DeviceInfo.hpp"

namespace magda::daw::ui {

/** @brief Which entries a chain's add popup offers. */
struct DeviceAddFilter {
    bool instruments = true;
    bool racks = true;
};

/**
 * @brief Opens a chain's add popup beside @p anchor: the device browser in picker mode (#3635).
 *
 * @p onPick gets the device clicked; @p onClose runs when the popup goes, picked or not.
 */
void showDeviceAddPopup(DeviceAddFilter filter, juce::Component& anchor,
                        std::function<void(const magda::DeviceInfo&)> onPick,
                        std::function<void()> onClose = {});

}  // namespace magda::daw::ui
