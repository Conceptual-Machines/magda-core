// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace magda {

/** @brief Help text written with Mac key names, in this platform's: Cmd is Ctrl elsewhere. */
inline juce::String helpText(const char* text) {
#if JUCE_MAC
    return text;
#else
    return juce::String(text).replace("Cmd-", "Ctrl-");
#endif
}

}  // namespace magda
