// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <vector>

#include "../../themes/ActiveTheme.hpp"
#include "NoteComponent.hpp"

namespace magda {

/**
 * @brief What a note grid paints for a time bend beside its note components (#3044, #3814).
 *
 * A component sits where the bend first strikes its note. The written position is a dim mark, and
 * a further strike is painted here too; a press on either is a press on the component.
 */
struct BentNoteMarks {
    struct Mark {
        NoteComponent* note = nullptr;
        juce::Rectangle<int> bounds;
    };

    std::vector<Mark> written;
    std::vector<Mark> repeats;

    void clear() {
        written.clear();
        repeats.clear();
    }

    /// The mark at @p position, a further strike before a written position; null when none.
    const Mark* markAt(juce::Point<int> position) const {
        for (const auto* marks : {&repeats, &written})
            for (const auto& mark : *marks)
                if (mark.note->isVisible() && !mark.note->isGhost() &&
                    mark.bounds.contains(position))
                    return &mark;
        return nullptr;
    }

    /// Presses the note whose mark is under @p e as if on the note itself; null when none is.
    NoteComponent* press(const juce::MouseEvent& e) const {
        const auto* mark = markAt(e.getPosition());
        if (mark == nullptr)
            return nullptr;
        auto* note = mark->note;
        note->press(e, e.position - mark->bounds.getPosition().toFloat(), false);
        return note;
    }

    /// Replaces @p note's marks: its written position, unless it is drawn there, and @p further
    /// strikes.
    void place(NoteComponent& note, juce::Rectangle<int> writtenBounds,
               const std::vector<juce::Rectangle<int>>& further) {
        for (auto* marks : {&written, &repeats})
            std::erase_if(*marks, [&](const Mark& mark) { return mark.note == &note; });
        if (note.getPosition() != writtenBounds.getPosition())
            written.push_back({&note, writtenBounds});
        for (const auto& bounds : further)
            repeats.push_back({&note, bounds});
    }

    /// Selects every note with a mark inside @p area.
    void selectIn(juce::Rectangle<int> area) const {
        for (const auto* marks : {&repeats, &written})
            for (const auto& mark : *marks)
                if (mark.note->isVisible() && mark.bounds.intersects(area))
                    mark.note->setSelected(true);
    }

    void paint(juce::Graphics& g) const {
        const auto draw = [&g](const Mark& mark, float fill, float outline) {
            if (!mark.note->isVisible() || !g.clipRegionIntersects(mark.bounds))
                return;
            const auto alpha = mark.note->getAlpha() * (mark.note->isGhost() ? 0.5f : 1.0f);
            const auto rect = mark.bounds.toFloat();
            const auto colour = mark.note->getColour();
            g.setColour(colour.withAlpha(fill * alpha));
            g.fillRoundedRectangle(rect, 2.0f);
            const bool selected = mark.note->isSelected();
            const auto edge =
                selected ? ActiveTheme::getColour(ActiveTheme::TEXT_BRIGHT) : colour.brighter(0.6f);
            g.setColour(edge.withAlpha(outline * alpha));
            g.drawRoundedRectangle(rect, 2.0f, selected ? 2.0f : 1.0f);
        };
        for (const auto& mark : written)
            draw(mark, 0.2f, 0.35f);
        for (const auto& mark : repeats)
            draw(mark, 0.85f, 1.0f);
    }
};

}  // namespace magda
