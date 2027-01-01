// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ModulatorType.hpp"

#include <mutex>

#include "ArticulationModulator.hpp"

namespace magda {

namespace {

struct Registry {
    std::mutex mutex;
    std::vector<std::unique_ptr<ModulatorTypeSpec>> types;

    /// Core's own types come first, whatever order the static initialisers run in.
    Registry() {
        types.push_back(std::make_unique<ModulatorTypeSpec>(articulation_modulator::typeSpec()));
    }
};

Registry& registry() {
    static Registry instance;
    return instance;
}

}  // namespace

bool registerModulatorType(ModulatorTypeSpec spec) {
    if (spec.id.isEmpty() || !spec.compile)
        return false;

    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    for (const auto& type : r.types)
        if (type->id == spec.id)
            return false;
    r.types.push_back(std::make_unique<ModulatorTypeSpec>(std::move(spec)));
    return true;
}

const ModulatorTypeSpec* findModulatorType(const juce::String& id) {
    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    for (const auto& type : r.types)
        if (type->id == id)
            return type.get();
    return nullptr;
}

std::vector<const ModulatorTypeSpec*> modulatorTypes() {
    auto& r = registry();
    const std::scoped_lock lock(r.mutex);
    std::vector<const ModulatorTypeSpec*> out;
    out.reserve(r.types.size());
    for (const auto& type : r.types)
        out.push_back(type.get());
    return out;
}

}  // namespace magda
