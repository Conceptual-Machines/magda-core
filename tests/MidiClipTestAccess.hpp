// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "magda/daw/core/MidiClipEdit.hpp"

/**
 * @file MidiClipTestAccess.hpp
 * @brief Sets a MIDI clip's start or loop region as a fixture states it, bypassing the
 *        edit rules, so a test can build any clip.
 */

namespace magda::test {

inline void setMidiStart(ClipInfo& clip, double startBeats) {
    const auto fold = clip.midiFold();
    MidiClipEdit::restore(clip, startBeats, fold.loopStartBeats, fold.loopLengthBeats);
}

inline void setMidiLoopStart(ClipInfo& clip, double loopStartBeats) {
    const auto fold = clip.midiFold();
    MidiClipEdit::restore(clip, fold.anchorBeats, loopStartBeats, fold.loopLengthBeats);
}

inline void setMidiLoopLength(ClipInfo& clip, double loopLengthBeats) {
    const auto fold = clip.midiFold();
    MidiClipEdit::restore(clip, fold.anchorBeats, fold.loopStartBeats, loopLengthBeats);
}

}  // namespace magda::test
