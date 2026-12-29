// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_graphics/juce_graphics.h>

namespace magda::daw::ui {

/**
 * @brief The EQ's one-band-at-a-time body: the curve, a row of band chips, and an editor for
 * the selected band.
 *
 * One spacing unit sets the gutter, the gaps between rows and cells, and the editor's padding.
 * The faceplate and the param grid both place from this, over the same bounds.
 */
struct EqBandEditorGeometry {
    juce::Rectangle<int> plot;
    juce::Rectangle<int> chips;
    juce::Rectangle<int> editor;
    juce::Rectangle<int> types;
    juce::Rectangle<int> slope;  ///< 12 / 24 dB/oct, after the types.
    juce::Rectangle<int> note;   ///< The note tile, before Freq.
    juce::Rectangle<int> noteLabel;
    juce::Rectangle<int> noteValue;
    juce::Rectangle<int> knobs;            ///< Freq, Gain and Q.
    juce::Rectangle<int> divider;          ///< The 1px rule before Output.
    juce::Rectangle<int> controlsDivider;  ///< The 1px rule between the filter and its values.
    juce::Rectangle<int> output;
    juce::Rectangle<int> close;  ///< Over the plot only: the editor's close button.

    static constexpr int kSpace = 8;
    static constexpr int kChipHeight = 26;
    static constexpr int kCellWidth = 72;
    static constexpr int kCellHeight = 48;  ///< ParamSlotComponent's text tile at its minimum.
    static constexpr int kEditorHeight = kCellHeight + 2 * kSpace;
    static constexpr int kTypesHeight = 28;
    /// The plot's own minimum, 90px, under the editor and the chips (#3205).
    static constexpr int kInlineMinHeight =
        2 * kSpace + kEditorHeight + kSpace + kChipHeight + kSpace + 90;

    /// Shorter than kInlineMinHeight, the editor lies over the plot's foot, and only while open.
    static bool overlaysEditor(juce::Rectangle<int> bounds) {
        return bounds.getHeight() < kInlineMinHeight;
    }

    /** @brief Lays out @p bounds, with the type and slope strips at their preferred widths. */
    static EqBandEditorGeometry of(juce::Rectangle<int> bounds, int typesWidth = 0,
                                   int slopeWidth = 0, bool editorOpen = true) {
        EqBandEditorGeometry g;
        auto area = bounds.reduced(kSpace);
        const bool overlay = overlaysEditor(bounds);
        if (overlay) {
            g.chips = area.removeFromBottom(kChipHeight);
            area.removeFromBottom(kSpace);
            g.plot = area;
            if (!editorOpen)
                return g;
            g.editor = area.removeFromBottom(kEditorHeight);
        } else {
            g.editor = area.removeFromBottom(kEditorHeight);
            area.removeFromBottom(kSpace);
            g.chips = area.removeFromBottom(kChipHeight);
            area.removeFromBottom(kSpace);
            g.plot = area;
        }

        auto row = g.editor.reduced(kSpace);
        if (overlay)
            g.close = row.removeFromRight(16).removeFromTop(16);
        const auto cell = [&row] { return row.removeFromRight(kCellWidth); };
        g.output = cell();
        g.divider = row.removeFromRight(2 * kSpace + 1).withSizeKeepingCentre(1, kCellHeight);
        g.knobs = row.removeFromRight(3 * kCellWidth + 2 * kSpace);
        row.removeFromRight(kSpace);
        g.note = cell();
        g.controlsDivider =
            row.removeFromRight(2 * kSpace + 1).withSizeKeepingCentre(1, kCellHeight);
        // As ParamSlotComponent's text tile: label on top, value, then its mod row.
        auto tile = g.note.reduced(8, 5);
        tile.removeFromBottom(7 + 2);
        g.noteLabel = tile.removeFromTop(13);
        g.noteValue = tile;

        const auto strip = [&row](int width) {
            width = juce::jmin(width, row.getWidth());
            return row.removeFromLeft(width).withSizeKeepingCentre(width, kTypesHeight);
        };
        g.types = strip(typesWidth);
        row.removeFromLeft(kSpace);
        g.slope = strip(slopeWidth);
        return g;
    }

    /** @brief Chip @p band of @p count, along the row @p chips. */
    static juce::Rectangle<float> chip(juce::Rectangle<int> chips, int band, int count) {
        constexpr auto kGap = static_cast<float>(kSpace);
        const auto row = chips.toFloat();
        const float width =
            (row.getWidth() - kGap * static_cast<float>(count - 1)) / static_cast<float>(count);
        return {row.getX() + static_cast<float>(band) * (width + kGap), row.getY(), width,
                row.getHeight()};
    }

    /** @brief The solo button at the right end of @p chip. */
    static juce::Rectangle<float> chipSolo(juce::Rectangle<float> chip) {
        return chip.withTrimmedRight(4.0f).removeFromRight(16.0f).withSizeKeepingCentre(16.0f,
                                                                                        16.0f);
    }

    /** @brief Knob @p index: Freq, Gain and Q, then Output. */
    juce::Rectangle<int> knob(int index) const {
        if (editor.isEmpty())
            return {};
        if (index >= 3)
            return output;
        return knobs.withWidth(kCellWidth).translated(index * (kCellWidth + kSpace), 0);
    }
};

}  // namespace magda::daw::ui
