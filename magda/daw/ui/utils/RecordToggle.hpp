// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../components/common/Toast.hpp"
#include "../state/TimelineController.hpp"
#include "../state/TimelineEvents.hpp"
#include "api/magda_api.hpp"
#include "api/transport_api.hpp"
#include "engine/AudioEngine.hpp"

namespace magda {

/** @brief The user pressed Record: start or stop it, and say why when it would not start (#3797).
 */
inline void toggleRecord(TimelineController& timeline, AudioEngine* engine) {
    const auto wasRecording = timeline.getState().playhead.isRecording;
    timeline.dispatch(StartRecordEvent{});
    if (wasRecording || engine == nullptr || engine->isRecording())
        return;
    if (const auto reason = engine->getMagdaApi().transport().recordingBlocker(); !reason.empty())
        daw::ui::Toast::showGlobal(juce::String::fromUTF8(reason.c_str()), 5000);
}

}  // namespace magda
