// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <vector>

namespace magda {
class MagdaApi;
}

namespace magda::remote {

/** @brief One change a proposal makes, worded for the user (#3927). */
struct ChangeLine {
    enum class Kind {
        Added,
        Removed,
        Changed,
        Described  ///< No old and new value to show, so the words say what it does.
    };

    /** @brief A note for the line's picture, in beats from the clip's start. */
    struct Note {
        double beat = 0.0;
        double lengthBeats = 0.0;
        int number = 0;
        int velocity = 100;
    };

    Kind kind = Kind::Described;
    juce::String text;  ///< Names stand between ** markers, which the card draws bold.
    juce::String detail;
    juce::String before;  ///< With after, the value as it is now; empty when there is none.
    juce::String after;
    std::vector<Note> notes;
    double lengthBeats = 0.0;  ///< Of the clip the notes are in.
    double barBeats = 4.0;
};

/** @brief What a proposal's steps would do to the project as it is now. */
struct ChangePreview {
    std::vector<ChangeLine> lines;
    /// What a step needs that the project no longer has; empty while the steps apply.
    juce::String problem;

    bool applies() const {
        return problem.isEmpty();
    }
};

/** @brief Reads the project, changes nothing. Message thread. */
ChangePreview previewSteps(MagdaApi& api, const juce::var& steps);

}  // namespace magda::remote
