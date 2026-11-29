// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file FileDropImport.hpp
 * @brief Audio and MIDI files dropped on the arrangement or the track headers become clips (#3477).
 */

#pragma once

#include <juce_core/juce_core.h>

#include <vector>

#include "core/TypeIds.hpp"

namespace magda {

/** @brief One clip a file drop would make, previewed while dragging. */
struct FileDropGhost {
    juce::String name;
    double durationSeconds = 4.0;
};

/** @brief Whether @p files holds an audio or MIDI file. */
bool hasClipFiles(const juce::StringArray& files);

/** @brief One ghost per clip a drop of @p files makes: per audio file and per MIDI track. */
std::vector<FileDropGhost> clipFileDropGhosts(const juce::StringArray& files, double tempoBPM);

/**
 * @brief Makes clips from the audio and MIDI among @p files, starting at @p dropBeat.
 *
 * On @p targetTrackId the clips go in one after another; with INVALID_TRACK_ID each audio file
 * and each MIDI track gets a new track. A kind the target refuses is reported and left out.
 */
void importClipFiles(const juce::StringArray& files, TrackId targetTrackId, double dropBeat);

}  // namespace magda
