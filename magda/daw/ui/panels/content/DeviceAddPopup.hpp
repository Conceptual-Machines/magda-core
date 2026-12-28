// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>

#include "core/ChainNodePath.hpp"
#include "core/DeviceInfo.hpp"

namespace magda::daw::ui {

/**
 * @brief Opens a chain's add popup beside @p anchor: the device browser in picker mode (#3635).
 *
 * It lists only what the chain at @p chainPath takes (#3802). A rack preset holding an instrument
 * still shows where instruments are refused, and picking it warns.
 * @p onPick gets the device clicked; @p onClose runs when the popup goes, picked or not.
 */
void showDeviceAddPopup(const magda::ChainNodePath& chainPath, juce::Component& anchor,
                        std::function<void(const magda::DeviceInfo&)> onPick,
                        std::function<void()> onClose = {});

}  // namespace magda::daw::ui
