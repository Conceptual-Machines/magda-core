// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>
#include <vector>

#include "TimeSignatureMap.hpp"

namespace magda {

using TimeSignatureChanges = std::vector<ProjectTimeSignatureChange>;

/// The change on @p bar (from 1), or null.
inline const ProjectTimeSignatureChange* changeOnBar(const TimeSignatureChanges& changes, int bar) {
    const auto found = std::ranges::find(changes, bar, &ProjectTimeSignatureChange::bar);
    return found != changes.end() ? &*found : nullptr;
}

const ProjectTimeSignatureChange* changeOnBar(TimeSignatureChanges&&, int) = delete;

inline TimeSignatureChanges withoutChange(TimeSignatureChanges changes, int bar) {
    std::erase_if(changes, [bar](const auto& change) { return change.bar == bar; });
    return changes;
}

/// @p changes with @p change on its bar, in place of any other there.
inline TimeSignatureChanges withChange(TimeSignatureChanges changes,
                                       const ProjectTimeSignatureChange& change) {
    changes = withoutChange(std::move(changes), change.bar);
    changes.push_back(change);
    return normalizedTimeSignatureChanges(std::move(changes));
}

/// Where a change dragged to @p beat lands: the bar (from 1) starting nearest to it, up to
/// @p lastBar, that is neither bar 1 nor taken. @p others are the changes that stay put.
inline std::optional<int> nearestFreeBar(int numerator, int denominator,
                                         const TimeSignatureChanges& others, double beat,
                                         int lastBar) {
    const TimeSignatureMap map(numerator, denominator, others);
    const int under = std::min(map.barAt(beat) + 1, lastBar);
    // Every taken bar can push the answer one further, so this many either way always suffices.
    const int reach = static_cast<int>(others.size()) + 2;
    std::optional<int> nearest;
    double nearestDistance = 0.0;
    for (int bar = std::max(2, under - reach); bar <= std::max(2, under) + reach; ++bar) {
        if (bar > lastBar || changeOnBar(others, bar) != nullptr)
            continue;
        const double distance = std::abs(map.barStart(bar - 1) - beat);
        if (!nearest || distance < nearestDistance) {
            nearest = bar;
            nearestDistance = distance;
        }
    }
    return nearest;
}

struct TimeSignatureValue {
    int numerator = DEFAULT_TIME_SIGNATURE_NUMERATOR;
    int denominator = DEFAULT_TIME_SIGNATURE_DENOMINATOR;

    bool operator==(const TimeSignatureValue&) const = default;
};

/// "7/8" as typed; nothing when it is no signature project.setTimeSignatureChanges would take.
inline std::optional<TimeSignatureValue> parseTimeSignature(const juce::String& text) {
    const auto parts = juce::StringArray::fromTokens(text, "/", {});
    if (parts.size() != 2)
        return std::nullopt;
    const auto value = [](const juce::String& part) {
        const auto digits = part.trim();
        const bool number =
            digits.isNotEmpty() && digits.length() <= 2 && digits.containsOnly("0123456789");
        return number ? digits.getIntValue() : 0;
    };
    const TimeSignatureValue parsed{value(parts[0]), value(parts[1])};
    if (clampTimeSignatureValue(parsed.numerator) != parsed.numerator ||
        clampTimeSignatureValue(parsed.denominator) != parsed.denominator ||
        !std::has_single_bit(static_cast<unsigned>(parsed.denominator)))
        return std::nullopt;
    return parsed;
}

}  // namespace magda
