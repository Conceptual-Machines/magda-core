// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>
#include <vector>

#include "TempoUtils.hpp"

namespace magda {

/// A time signature from the start of a bar until the next change (#3858). Numbered as the ruler
/// numbers bars: bar 1 has the project's own signature, so a change sits on bar 2 or later. The
/// bar is stored rather than a beat, so a change keeps its bar when an earlier one moves.
struct ProjectTimeSignatureChange {
    int bar = 2;
    int numerator = DEFAULT_TIME_SIGNATURE_NUMERATOR;
    int denominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;

    bool operator==(const ProjectTimeSignatureChange&) const = default;
};

/// @p changes in bar order with values in range; one before bar 2 or on a taken bar is dropped.
inline std::vector<ProjectTimeSignatureChange> normalizedTimeSignatureChanges(
    std::vector<ProjectTimeSignatureChange> changes) {
    std::erase_if(changes, [](const auto& change) { return change.bar < 2; });
    std::ranges::stable_sort(changes, {}, &ProjectTimeSignatureChange::bar);
    const auto repeated = std::ranges::unique(changes, {}, &ProjectTimeSignatureChange::bar);
    changes.erase(repeated.begin(), repeated.end());
    for (auto& change : changes) {
        change.numerator = clampTimeSignatureValue(change.numerator);
        change.denominator = clampTimeSignatureValue(change.denominator);
    }
    return changes;
}

/// The bars from one time signature change to the next.
struct TimeSignatureSection {
    double startBeat = 0.0;
    double endBeat = std::numeric_limits<double>::infinity();
    int firstBar = 0;  ///< Zero-based.
    int numerator = DEFAULT_TIME_SIGNATURE_NUMERATOR;
    int denominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;

    double barLength() const {
        return beatsPerBar(numerator, denominator);
    }
    double beatLength() const {
        return signatureBeatLength(denominator);
    }

    /// Where grid lines @p interval apart count from. A step of whole bars keeps to the bars it
    /// takes from bar 1 (1, 5, 9, ...); any other restarts at the change.
    double gridOrigin(double interval) const {
        const double bars = interval / barLength();
        const double whole = std::round(bars);
        if (whole < 1.0 || std::abs(bars - whole) > 1.0e-6)
            return startBeat;
        const int step = static_cast<int>(whole);
        return startBeat + (step - firstBar % step) % step * barLength();
    }

    bool operator==(const TimeSignatureSection&) const = default;
};

/// Bars over the whole timeline: where each one starts, and which one a beat falls in. The first
/// section also counts the bars before beat zero.
class TimeSignatureMap {
  public:
    /// @p changes as normalizedTimeSignatureChanges leaves them.
    explicit TimeSignatureMap(int numerator = DEFAULT_TIME_SIGNATURE_NUMERATOR,
                              int denominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR,
                              const std::vector<ProjectTimeSignatureChange>& changes = {})
        : sections_{{.numerator = numerator, .denominator = denominator}} {
        for (const auto& change : changes) {
            auto& last = sections_.back();
            const int bar = change.bar - 1;
            last.endBeat = last.startBeat + (bar - last.firstBar) * last.barLength();
            sections_.push_back({.startBeat = last.endBeat,
                                 .firstBar = bar,
                                 .numerator = change.numerator,
                                 .denominator = change.denominator});
        }
    }

    const std::vector<TimeSignatureSection>& sections() const {
        return sections_;
    }

    const TimeSignatureSection& at(double beat) const {
        return lastSection([beat](const auto& s) { return s.startBeat <= beat + kTolerance; });
    }

    const TimeSignatureSection& atBar(int bar) const {
        return lastSection([bar](const auto& s) { return s.firstBar <= bar; });
    }

    /// The zero-based bar @p beat falls in, negative before beat zero.
    int barAt(double beat) const {
        const auto& section = at(beat);
        return section.firstBar +
               static_cast<int>(
                   std::floor((beat - section.startBeat) / section.barLength() + kTolerance));
    }

    double barStart(int bar) const {
        const auto& section = atBar(bar);
        return section.startBeat + (bar - section.firstBar) * section.barLength();
    }

    /// The first bar that starts at @p beat or after it.
    int firstBarFrom(double beat) const {
        const int bar = barAt(beat);
        return barStart(bar) < beat - kTolerance ? bar + 1 : bar;
    }

    /// The beat @p bars from @p beat, as far into its bar; the last beat of one too short for that.
    double offsetByBars(double beat, int bars) const {
        const int from = barAt(beat);
        const auto& target = atBar(from + bars);
        const double into = beat - barStart(from);
        return barStart(from + bars) +
               (into < target.barLength() ? into : target.barLength() - target.beatLength());
    }

    BarsBeatsTicks toBarsBeatsTicks(double beat) const {
        const auto& section = at(beat);
        auto position = magda::toBarsBeatsTicks(beat - section.startBeat, section.numerator,
                                                section.denominator);
        position.bars += section.firstBar;
        return position;
    }

    double fromBarsBeatsTicks(BarsBeatsTicks position) const {
        const auto& section = atBar(position.bars);
        position.bars -= section.firstBar;
        return section.startBeat +
               magda::fromBarsBeatsTicks(position, section.numerator, section.denominator);
    }

    bool operator==(const TimeSignatureMap&) const = default;

  private:
    /// A change after bars of an odd length starts a rounding error away from its exact beat.
    static constexpr double kTolerance = 1.0e-9;

    template <typename Starts> const TimeSignatureSection& lastSection(const Starts& starts) const {
        const auto next = std::ranges::partition_point(sections_, starts);
        return next == sections_.begin() ? sections_.front() : *std::prev(next);
    }

    std::vector<TimeSignatureSection> sections_;
};

}  // namespace magda
