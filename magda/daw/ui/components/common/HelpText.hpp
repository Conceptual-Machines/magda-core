// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <initializer_list>

namespace magda {

/** @brief Help text written with Mac key names, in this platform's: Cmd is Ctrl elsewhere. */
inline juce::String helpText(const char* text) {
#if JUCE_MAC
    return text;
#else
    return juce::String(text).replace("Cmd-", "Ctrl-");
#endif
}

/** @brief Gives a control and its label, or several alike, the same help text. */
inline void setHelp(std::initializer_list<juce::SettableTooltipClient*> controls,
                    const juce::String& text) {
    for (auto* control : controls)
        control->setTooltip(text);
}

}  // namespace magda
