// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file PitchTracker.hpp
 * @brief The notes of a monophonic line and how far each sits from equal temperament (#3750).
 */

#pragma once

#include <string>
#include <vector>

namespace magda::audio {

/** @brief One analysis frame, in seconds from the start of the audio; hz is 0 where unpitched. */
struct PitchFrame {
    double seconds = 0.0;
    double hz = 0.0;
    double clarity = 0.0;  ///< 1 minus YIN's normalised difference at the chosen period.
};

/** @brief A held note, in seconds from the start of the audio. */
struct PitchNote {
    double start = 0.0;
    double end = 0.0;
    int midi = 0;
    double hz = 0.0;
    double cents = 0.0;        ///< Median offset from the nearest note; negative is flat.
    double centsSpread = 0.0;  ///< Standard deviation inside the note: vibrato and drift.
    double clarity = 0.0;
};

/// YIN pitch frames every 5 ms over @p mono, searching @p minHz to @p maxHz.
std::vector<PitchFrame> trackPitch(const std::vector<float>& mono, double sampleRate, double minHz,
                                   double maxHz);

/// Frames joined into notes: a jump of more than 70 cents or 20 ms unpitched starts a new one.
std::vector<PitchNote> segmentNotes(const std::vector<PitchFrame>& frames, double referenceHz,
                                    double minNoteSeconds);

/// "A4" for MIDI note 69.
std::string noteName(int midi);

}  // namespace magda::audio
