// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "../../api/view_api.hpp"

namespace magda {

/**
 * @brief Captures @p main, and with @p allWindows every other showing MAGDA window (at most 8),
 *        each scaled to at most @p maxWidth, for ui.screenshot (#3699).
 */
WindowCapture captureWindows(juce::Component& main, bool allWindows, int maxWidth);

}  // namespace magda
