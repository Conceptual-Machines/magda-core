// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>

namespace magda::daw::ui {

/** @brief The amplitude scale every scope draws on: linear, silence at the centre. */
struct ScopeScale {
    /// The levels marked on both sides of the centre, at steps that do not bunch there.
    static constexpr std::array kMarksDb{0.0f, -3.0f, -6.0f, -12.0f};
    /// How far full scale reaches towards the edge.
    static constexpr float kHeadroom = 0.9f;

    explicit ScopeScale(juce::Rectangle<float> area)
        : centre(area.getCentreY()), reach(area.getHeight() * 0.5f * kHeadroom) {}

    float yOf(float sample) const {
        return centre - juce::jlimit(-1.0f, 1.0f, sample) * reach;
    }

    float centre;
    float reach;
};

}  // namespace magda::daw::ui
