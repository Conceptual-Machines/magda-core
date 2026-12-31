// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <optional>
#include <vector>

namespace magda {

/** @brief What an instrument is sent to switch to an articulation. */
enum class ArticulationSwitch { KeySwitch, Controller, Program };

/** @brief One way an instrument plays, and what selects it (#3885). */
struct Articulation {
    juce::String name = {};
    ArticulationSwitch kind = ArticulationSwitch::KeySwitch;
    /// The key, controller or program number, 0-127.
    int number = 0;
    /// The key's velocity or the controller's value; unused for a program change.
    int value = 100;

    bool operator==(const Articulation&) const = default;
};

/** @brief The articulations of a track's instrument, by name. */
struct ArticulationSet {
    juce::String name;
    std::vector<Articulation> articulations;

    bool empty() const {
        return name.isEmpty() && articulations.empty();
    }
    /** @brief The first articulation called @p wanted, or null. */
    const Articulation* find(const juce::String& wanted) const;

    juce::var toVar() const;
    /** @brief The set @p json describes, without entries that have no name or an unknown kind. */
    static std::optional<ArticulationSet> fromVar(const juce::var& json);

    /** @brief Writes the set as JSON; false when the file cannot be written. */
    bool save(const juce::File& file) const;
    /** @brief The set in @p file, or nullopt when it holds none. */
    static std::optional<ArticulationSet> load(const juce::File& file);

    static constexpr const char* kFileExtension = ".magdaarticulations";

    bool operator==(const ArticulationSet&) const = default;
};

/** @brief What selects @p articulation, in short: "C#0", "CC 32 = 64" or "PC 12". */
juce::String articulationSwitchLabel(const Articulation& articulation);

/** @brief The key @p text names, as "C#0", "Db0" or "25"; middle C is C3. */
std::optional<int> parseKeyName(const juce::String& text);

}  // namespace magda
