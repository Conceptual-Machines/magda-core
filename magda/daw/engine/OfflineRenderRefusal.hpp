// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../core/StringTable.hpp"
#include "AudioEngine.hpp"

namespace magda {

/** @brief Why @p engine cannot render offline now, for the user; empty when it can (#3781). */
inline juce::String offlineRenderRefusal(const AudioEngine& engine) {
    return engine.isRecording() ? tr("render.refused_recording") : juce::String();
}

}  // namespace magda
