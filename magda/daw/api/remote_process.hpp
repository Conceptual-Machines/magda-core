// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

namespace magda::remote {

/** @brief This process's id, as discovery records and `Magda-Client-Pid` carry it. */
juce::int64 currentProcessId();

/** @brief Whether a process with this id exists. A recycled pid reads as alive. */
bool isProcessAlive(juce::int64 processId);

}  // namespace magda::remote
