// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_graphics/juce_graphics.h>

namespace magda::daw::ui {

/** @brief Appends @p text with each closed **pair** drawn bold, as models write emphasis. */
inline void appendMarkedText(juce::AttributedString& s, const juce::String& text,
                             const juce::Font& font, juce::Colour colour) {
    juce::StringArray parts;
    for (int at = 0;;) {
        const int mark = text.indexOf(at, "**");
        parts.add(text.substring(at, mark < 0 ? text.length() : mark));
        if (mark < 0)
            break;
        at = mark + 2;
    }
    // An odd count of markers leaves the last one open; it stays literal until it closes.
    const int closed = parts.size() % 2 == 1 ? parts.size() : parts.size() - 1;
    for (int i = 0; i < parts.size(); ++i) {
        const bool bold = i % 2 == 1 && i < closed;
        const auto piece = i >= closed ? "**" + parts[i] : parts[i];
        if (piece.isNotEmpty())
            s.append(piece, bold ? font.boldened() : font, colour);
    }
}

}  // namespace magda::daw::ui
