// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <string>

namespace magda::daw::ui {

/** How a device's parameter cells draw: today's text fields, knobs, or
 *  horizontal sliders. */
enum class ParamControlStyle : std::uint8_t { Text, Knobs, Sliders };

const char* controlStyleKey(ParamControlStyle style);
ParamControlStyle controlStyleFromKey(const juce::String& key);

/** The style a device draws with: text fields, since no plug-in picks its own. */
ParamControlStyle resolveControlStyle();

}  // namespace magda::daw::ui
