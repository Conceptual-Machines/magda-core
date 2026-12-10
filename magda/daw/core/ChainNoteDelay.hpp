// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file ChainNoteDelay.hpp
 * @brief How much later a rack chain hears its MIDI (#3578). Audio is not delayed.
 */
#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "TempoUtils.hpp"

namespace magda {

struct ChainNoteDelay {
    enum class Mode { Time, Synced };

    /// Four bars of 4/4 at the slowest tempo the project allows.
    static constexpr double kMaxBeats = 16.0;
    static constexpr double kMaxMs = kMaxBeats * 60000.0 / MIN_VALID_BPM;

    /// A synced delay is one of these, in beats; index 0 is none.
    struct NoteValue {
        double beats;
        const char* label;
    };
    static constexpr std::array<NoteValue, 20> kNoteValues{{
        {0.0, "0"},           {0.0625, "1/64"},    {1.0 / 12.0, "1/32T"}, {0.125, "1/32"},
        {1.0 / 6.0, "1/16T"}, {0.1875, "1/32."},   {0.25, "1/16"},        {1.0 / 3.0, "1/8T"},
        {0.375, "1/16."},     {0.5, "1/8"},        {2.0 / 3.0, "1/4T"},   {0.75, "1/8."},
        {1.0, "1/4"},         {4.0 / 3.0, "1/2T"}, {1.5, "1/4."},         {2.0, "1/2"},
        {3.0, "1/2."},        {4.0, "1 bar"},      {8.0, "2 bars"},       {16.0, "4 bars"},
    }};

    Mode mode = Mode::Time;
    double ms = 0.0;
    /// An index into kNoteValues.
    int noteValue = 0;

    double beats() const {
        return kNoteValues[static_cast<std::size_t>(clampedNoteValue(noteValue))].beats;
    }

    bool isActive() const {
        return mode == Mode::Time ? ms > 0.0 : noteValue > 0;
    }

    static double clampMs(double value) {
        return std::isfinite(value) ? std::clamp(value, 0.0, kMaxMs) : 0.0;
    }

    /// A delay in milliseconds is kept to this step, fine enough to layer transients (#3590).
    static constexpr double kMsStep = 0.01;
    static double snapMs(double value) {
        return clampMs(std::round(value / kMsStep) * kMsStep);
    }

    static int clampedNoteValue(int index) {
        return std::clamp(index, 0, static_cast<int>(kNoteValues.size()) - 1);
    }

    /** @brief "30 ms", "0.44 ms", "1/16"; an inactive delay reads "0 ms" or "0". */
    juce::String describe() const {
        if (mode == Mode::Synced)
            return kNoteValues[static_cast<std::size_t>(clampedNoteValue(noteValue))].label;
        auto text = juce::String(snapMs(ms), 2);
        if (text.containsChar('.'))
            text = text.trimCharactersAtEnd("0").trimCharactersAtEnd(".");
        return text + " ms";
    }

    bool operator==(const ChainNoteDelay& other) const {
        return mode == other.mode && ms == other.ms && noteValue == other.noteValue;
    }
};

}  // namespace magda
