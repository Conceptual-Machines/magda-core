// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "clip/MidiEventList.hpp"

#include <algorithm>

namespace magda::engine {

std::size_t MidiEventList::lowerBound(double beat) const {
    const auto found =
        std::lower_bound(events.begin(), events.end(), beat,
                         [](const MidiClipEvent& event, double b) { return event.beat < b; });
    return static_cast<std::size_t>(std::distance(events.begin(), found));
}

void MidiEventList::notesSoundingAt(double beat, std::vector<std::int32_t>& out) const {
    if (longestNoteBeats <= 0.0)
        return;

    // No note-on further back than the longest note can still be sounding, so
    // the walk is bounded by the material rather than by the clip's length.
    auto index = lowerBound(beat - longestNoteBeats);
    const auto end = lowerBound(beat);

    for (; index < end; ++index) {
        const auto& event = events[index];
        if (!event.isNoteOn())
            continue;

        if (event.endBeat > beat)
            out.push_back(static_cast<std::int32_t>(index));
    }
}

}  // namespace magda::engine
