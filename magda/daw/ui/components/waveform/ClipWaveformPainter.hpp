// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <optional>

#include "core/ClipInfo.hpp"

namespace magda::daw::ui {

/**
 * @brief How to render a clip's audio waveform into a rectangle.
 *
 * Shared by the arrangement ClipComponent and the automation clip editor's
 * track ghost so the two can never drift. Handles the warp, loop-tiling,
 * and plain single-pass paths identically to the arrangement.
 */
struct ClipWaveformSpec {
    double tempo = 120.0;
    juce::Colour colour = juce::Colours::black;
    bool thick = false;  // selected-clip stroke weight

    /// Played raw by an ARA plugin (#3137): the stretch of file the clip covers, forwards and
    /// unstretched from its start, with no loop or warp.
    bool raw = false;

    // Resize-drag preview state (ClipComponent mid-ResizeLeft). When set,
    // these replace the clip's committed offset / loop phase.
    std::optional<double> previewOffset;
    std::optional<double> previewLoopStart;
};

/**
 * @brief Draw a clip's audio waveform (warp-aware, loop-tiled) into
 *        waveformArea, whose width represents displayLengthBeats project beats.
 */
void paintClipWaveform(juce::Graphics& g, const ClipInfo& clip, ClipId clipId,
                       juce::Rectangle<int> waveformArea, double displayLengthBeats,
                       const ClipWaveformSpec& spec);

}  // namespace magda::daw::ui
