// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>

#include "core/ClipInfo.hpp"

namespace magda::daw::ui {

/**
 * @brief The x span of [@p from, @p to) out of @p range across @p area, at least @p minWidth
 *        wide, cut @p margin outside @p visible so float keeps it exact however far @p area
 *        runs off (#3569). Shapes with edges need a margin past them, or a cut edge shows (#3768).
 * @return An empty range where the span misses @p visible.
 */
inline juce::Range<float> visibleSpan(juce::Rectangle<int> area, double from, double to,
                                      double range, juce::Rectangle<int> visible, double minWidth,
                                      double margin = 2.0) {
    const double scale = area.getWidth() / range;
    const double x0 = area.getX() + from * scale;
    const double x1 = x0 + std::max(minWidth, (to - from) * scale);
    const double lo = visible.getX() - margin;
    const double hi = visible.getRight() + margin;
    if (x1 <= lo || x0 >= hi)
        return {};
    return {static_cast<float>(std::max(x0, lo)), static_cast<float>(std::min(x1, hi))};
}

/**
 * @brief Draw a MIDI clip's notes as @p fold plays them (brightness by velocity) into noteArea,
 *        whose width is the first @p clipLengthInBeats of the clip.
 *
 * Shared by the arrangement ClipComponent and the panel's drag ghosts (#3342).
 */
void paintClipMidiNotes(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> noteArea,
                        juce::Colour noteColour, double clipLengthInBeats, const MidiFold& fold);

}  // namespace magda::daw::ui
