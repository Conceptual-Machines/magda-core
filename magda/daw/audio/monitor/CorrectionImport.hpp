// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <expected>
#include <vector>

#include "MonitorCorrection.hpp"

/**
 * @file CorrectionImport.hpp
 * @brief Reads the corrections Room EQ Wizard exports (#3831).
 */

namespace magda::daw::audio::monitor {

enum class ImportProblem {
    Unreadable,
    NoFilters,          ///< A text file with no filter switched on.
    UnsupportedFilter,  ///< The detail is the filter's type.
    IncompleteFilter,   ///< The detail is the line.
    TooManyChannels,
    StereoForOneSpeaker,
    TooLong,
    Silent,
    InvalidSamples,
    NoOutput,  ///< No output device is open to correct.
    NotSaved,  ///< The detail is the folder.
};

struct ImportError {
    ImportProblem problem = ImportProblem::Unreadable;
    juce::String detail;
};

enum class ImportTarget { Both, Left, Right };

/** @brief The bands switched on in REW's filter settings text. */
std::expected<std::vector<Band>, ImportError> parseFilterSettings(const juce::String& text);

/**
 * @brief @p current with @p file loaded into @p target: a filter impulse response WAV, or
 *        filter settings text.
 *
 * A mono file loaded into both speakers corrects both alike.
 */
std::expected<Correction, ImportError> importCorrection(const juce::File& file, ImportTarget target,
                                                        const Correction& current);

}  // namespace magda::daw::audio::monitor
