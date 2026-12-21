// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ClipNotePainter.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <vector>

namespace magda::daw::ui {

void paintClipMidiNotes(juce::Graphics& g, const ClipInfo& clip, juce::Rectangle<int> noteArea,
                        juce::Colour noteColour, double clipLengthInBeats, const MidiFold& fold) {
    if (clip.midiNotes.empty() || noteArea.getHeight() <= 5)
        return;

    // Each note as it plays: a held note from where its pass begins, cut where the pass ends.
    struct Placed {
        const MidiNote* note;
        double start;
        double end;
    };
    std::vector<Placed> placed;
    forEachPlayedRange(fold, clipLengthInBeats,
                       [&](const MidiFoldPass& pass, double from, double to) {
                           for (const auto& note : clip.midiNotes) {
                               const double start = std::max(note.startBeat, from);
                               const double end = std::min(note.startBeat + note.lengthBeats, to);
                               if (start < end)
                                   placed.push_back({&note, pass.timelineOfContentZero + start,
                                                     pass.timelineOfContentZero + end});
                           }
                       });
    if (placed.empty())
        return;

    // The clip's own pitch span, at least an octave, so a few notes still spread out.
    const auto [lowest, highest] = std::ranges::minmax(
        clip.midiNotes | std::views::transform([](const MidiNote& n) { return n.noteNumber; }));
    const int span = juce::jmax(12, highest - lowest);
    const int maxNote = lowest - (span - (highest - lowest)) / 2 + span;
    const double beatRange = juce::jmax(1.0, clipLengthInBeats);
    const auto visible = g.getClipBounds();
    const float noteHeight =
        juce::jmax(2.0f, static_cast<float>(noteArea.getHeight()) / (span + 1));

    for (const auto& [note, start, end] : placed) {
        const auto x = visibleSpan(noteArea, start, end, beatRange, visible, 2.0);
        if (x.isEmpty())
            continue;

        // Brightness follows velocity; a muted note is a faint trace.
        const float v = static_cast<float>(juce::jlimit(1, 127, note->velocity)) / 127.0f;
        g.setColour(note->muted ? noteColour.withMultipliedAlpha(0.15f)
                                : noteColour.withMultipliedAlpha(0.35f + 0.65f * v));
        const float y = noteArea.getY() + static_cast<float>(maxNote - note->noteNumber) /
                                              (span + 1) * noteArea.getHeight();
        g.fillRoundedRectangle(x.getStart(), y, x.getLength(), noteHeight, 1.0f);
    }
}

}  // namespace magda::daw::ui
