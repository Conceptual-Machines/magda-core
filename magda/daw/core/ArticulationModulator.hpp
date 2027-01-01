// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <juce_core/juce_core.h>

#include <bitset>
#include <utility>
#include <vector>

#include "ControlTarget.hpp"
#include "ModulatorType.hpp"

/**
 * @file ArticulationModulator.hpp
 * @brief The modulator whose keys each hold a value for every parameter linked to it (#3922).
 *
 * A ModulatorType of core's own. Its states are in ModInfo::extensionState and each link's
 * targets in ModLink::stateTargets, so a link that moves or is remapped takes them along.
 * ModLink::amount mirrors the target of the picked state, which is what link controls show.
 */

namespace magda {

struct ModInfo;
struct ModLink;

namespace articulation_modulator {

inline constexpr const char* kTypeId = "magda.articulations";
constexpr int kMaxStates = 32;

/** @brief The keys and their names, as ModInfo::extensionState keeps them. */
struct States {
    /// Picks the first state; the keys above it pick the next ones.
    int firstKey = 0;
    std::vector<juce::String> names;

    int size() const {
        return static_cast<int>(names.size());
    }
    bool operator==(const States&) const = default;

    /// Always one state at least, on keys that exist.
    static States fromVar(const juce::var& state);
    juce::var toVar() const;
};

/// "State 1" for the first.
juce::String defaultName(int state);

bool isArticulations(const ModInfo& mod);
States statesOf(const ModInfo& mod);

/// The state picked now, within the states there are.
int pickedState(const ModInfo& mod);

/** @brief Pick @p state, for the engine to follow. */
void pick(ModInfo& mod, int state);

/** @brief Take what the engine plays (ModulatorVoice::reading); true when the state changed. */
bool followEngine(ModInfo& mod, float reading);

/** @brief Give every state of @p link the target @p value, as a new link has. */
void fillTargets(const ModInfo& mod, ModLink& link, float value);

/** @brief Set the picked state's target of @p link, 0 to 1. */
void setTarget(const ModInfo& mod, ModLink& link, float value);

/// What state @p state sets @p link's parameter to, 0 to 1.
float targetOf(const ModLink& link, int state);

/** @brief One state taken out of a modulator, to be put back. */
struct Taken {
    juce::String name;
    std::vector<std::pair<ControlTarget, float>> targets;
};

/// The picked state's targets under @p name.
Taken copyOfPicked(const ModInfo& mod, const juce::String& name);
bool canAdd(const States& states);
/** @brief Put @p taken in as state @p state, and pick it. A link it has no target for keeps the
 *         picked state's. */
void insertState(ModInfo& mod, int state, const Taken& taken);
/** @brief Remove @p state and its targets; the last one left stays. */
Taken removeState(ModInfo& mod, int state);
/** @brief Replace the keys and names, and fit every link's targets to them. */
void setStates(ModInfo& mod, const States& states);

/** @brief The type core registers. */
ModulatorTypeSpec typeSpec();

}  // namespace articulation_modulator
}  // namespace magda
