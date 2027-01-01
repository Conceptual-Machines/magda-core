// SPDX-FileCopyrightText: Conceptual Machines
// SPDX-License-Identifier: GPL-3.0-or-later

#include "ArticulationModulator.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "ModInfo.hpp"

namespace magda::articulation_modulator {

namespace {

/// Not juce::Identifier: the type is registered while statics are still being built.
constexpr const char* kFirstKey = "firstKey";
constexpr const char* kNames = "states";

/// The picks a reading can count before they wrap; with the state above them a float is exact.
constexpr std::uint32_t kPickWrap = 0x10000;

float readingOf(int state, std::uint32_t picks) {
    return static_cast<float>(state) * static_cast<float>(kPickWrap) +
           static_cast<float>(picks % kPickWrap);
}

class Program final : public ModulatorProgram {
  public:
    explicit Program(const ModInfo& mod)
        : firstKey(statesOf(mod).firstKey),
          numStates(statesOf(mod).size()),
          pickedState(articulation_modulator::pickedState(mod)),
          picks(mod.statePicks) {
        targets.reserve(mod.links.size() * static_cast<std::size_t>(numStates));
        for (const auto& link : mod.links)
            for (int state = 0; state < numStates; ++state)
                targets.push_back(targetOf(link, state));
    }

    std::unique_ptr<ModulatorVoice> createVoice(double) const override;

    int firstKey = 0;
    int numStates = 1;
    /// What the panel last picked, and how many picks it has made.
    int pickedState = 0;
    std::uint32_t picks = 0;
    /// Each link's, one per state.
    std::vector<float> targets;
};

class Voice final : public ModulatorVoice {
  public:
    explicit Voice(const Program& program) : state_(program.pickedState), picks_(program.picks) {}

    void process(const ModulatorProgram& compiled, const ModulatorBlock& block,
                 std::span<float> outputs) override {
        const auto& program = static_cast<const Program&>(compiled);
        if (program.picks != picks_) {
            picks_ = program.picks;
            state_ = program.pickedState;
        }

        for (const auto& note : block.notes) {
            const int state = note.kind == ModulatorNote::Kind::On ? note.note - program.firstKey
                              : note.kind == ModulatorNote::Kind::State ? note.note
                                                                        : -1;
            if (state >= 0 && state < program.numStates)
                state_ = state;
        }

        state_ = std::min(state_, program.numStates - 1);
        for (std::size_t link = 0; link < outputs.size(); ++link) {
            const auto at = link * static_cast<std::size_t>(program.numStates) +
                            static_cast<std::size_t>(state_);
            outputs[link] = at < program.targets.size() ? program.targets[at] : 0.0f;
        }
    }

    float reading() const override {
        return readingOf(state_, picks_);
    }

  private:
    int state_ = 0;
    std::uint32_t picks_ = 0;
};

std::unique_ptr<ModulatorVoice> Program::createVoice(double) const {
    return std::make_unique<Voice>(*this);
}

void mirrorPicked(ModInfo& mod) {
    const int state = pickedState(mod);
    for (auto& link : mod.links)
        link.amount = targetOf(link, state);
}

}  // namespace

States States::fromVar(const juce::var& state) {
    States states;
    if (const auto* names = state[kNames].getArray())
        for (const auto& name : *names)
            if (states.size() < kMaxStates)
                states.names.push_back(name.toString());
    if (states.names.empty())
        states.names.push_back(defaultName(0));
    states.firstKey = std::clamp(static_cast<int>(state[kFirstKey]), 0, 128 - states.size());
    return states;
}

juce::var States::toVar() const {
    auto* object = new juce::DynamicObject();
    object->setProperty(kFirstKey, firstKey);
    juce::Array<juce::var> list;
    for (const auto& name : names)
        list.add(name);
    object->setProperty(kNames, list);
    return {object};
}

juce::String defaultName(int state) {
    return "State " + juce::String(state + 1);
}

bool isArticulations(const ModInfo& mod) {
    return mod.type == ModType::Extension && mod.extensionType == kTypeId;
}

States statesOf(const ModInfo& mod) {
    return States::fromVar(mod.extensionState);
}

int pickedState(const ModInfo& mod) {
    return std::clamp(mod.pickedState, 0, statesOf(mod).size() - 1);
}

void pick(ModInfo& mod, int state) {
    mod.pickedState = std::clamp(state, 0, statesOf(mod).size() - 1);
    mod.statePicks = (mod.statePicks + 1) % kPickWrap;
    mirrorPicked(mod);
}

bool followEngine(ModInfo& mod, float reading) {
    const auto value = static_cast<std::uint32_t>(std::lround(std::max(reading, 0.0f)));
    const int state = static_cast<int>(value / kPickWrap);
    // The engine has not taken the last pick yet, or there is no engine.
    if (value % kPickWrap != mod.statePicks || state == mod.pickedState ||
        state >= statesOf(mod).size())
        return false;
    mod.pickedState = state;
    mirrorPicked(mod);
    return true;
}

void fillTargets(const ModInfo& mod, ModLink& link, float value) {
    link.amount = std::clamp(value, 0.0f, 1.0f);
    link.bipolar = false;
    link.stateTargets.assign(static_cast<std::size_t>(statesOf(mod).size()), link.amount);
}

void setTarget(const ModInfo& mod, ModLink& link, float value) {
    const auto state = static_cast<std::size_t>(pickedState(mod));
    if (state >= link.stateTargets.size())
        link.stateTargets.resize(static_cast<std::size_t>(statesOf(mod).size()), link.amount);
    link.amount = std::clamp(value, 0.0f, 1.0f);
    link.stateTargets[state] = link.amount;
}

float targetOf(const ModLink& link, int state) {
    const auto at = static_cast<std::size_t>(state);
    return std::clamp(at < link.stateTargets.size() ? link.stateTargets[at] : link.amount, 0.0f,
                      1.0f);
}

Taken copyOfPicked(const ModInfo& mod, const juce::String& name) {
    Taken taken{.name = name, .targets = {}};
    for (const auto& link : mod.links)
        taken.targets.emplace_back(link.target, targetOf(link, pickedState(mod)));
    return taken;
}

bool canAdd(const States& states) {
    return states.size() < kMaxStates && states.firstKey + states.size() < 128;
}

void insertState(ModInfo& mod, int state, const Taken& taken) {
    auto states = statesOf(mod);
    if (!canAdd(states) || state < 0 || state > states.size())
        return;
    for (auto& link : mod.links) {
        if (link.stateTargets.empty())
            continue;
        link.stateTargets.resize(static_cast<std::size_t>(states.size()), link.amount);
        const auto own =
            std::ranges::find(taken.targets, link.target, &std::pair<ControlTarget, float>::first);
        link.stateTargets.insert(link.stateTargets.begin() + state,
                                 own != taken.targets.end() ? own->second : link.amount);
    }
    states.names.insert(states.names.begin() + state, taken.name);
    mod.extensionState = states.toVar();
    pick(mod, state);
}

Taken removeState(ModInfo& mod, int state) {
    auto states = statesOf(mod);
    if (states.size() < 2 || state < 0 || state >= states.size())
        return {};
    Taken taken{.name = states.names[static_cast<std::size_t>(state)], .targets = {}};
    const int picked = pickedState(mod);
    for (auto& link : mod.links) {
        if (link.stateTargets.empty())
            continue;
        taken.targets.emplace_back(link.target, targetOf(link, state));
        link.stateTargets.resize(static_cast<std::size_t>(states.size()), link.amount);
        link.stateTargets.erase(link.stateTargets.begin() + state);
    }
    states.names.erase(states.names.begin() + state);
    mod.extensionState = states.toVar();
    pick(mod, picked > state ? picked - 1 : picked);
    return taken;
}

void setStates(ModInfo& mod, const States& states) {
    mod.extensionState = States::fromVar(states.toVar()).toVar();
    const auto count = static_cast<std::size_t>(statesOf(mod).size());
    for (auto& link : mod.links)
        if (!link.stateTargets.empty())
            link.stateTargets.resize(count, link.stateTargets.back());
    mod.pickedState = pickedState(mod);
    mirrorPicked(mod);
}

ModulatorTypeSpec typeSpec() {
    return {.id = kTypeId,
            .displayName = "Articulations",
            .output = ModulatorOutput::Hold,
            .defaultState =
                States{.firstKey = 0, .names = {defaultName(0), defaultName(1)}}.toVar(),
            .compile = [](const ModInfo& mod) -> std::shared_ptr<const ModulatorProgram> {
                return std::make_shared<Program>(mod);
            },
            .switchKeys =
                [](const ModInfo& mod) {
                    std::bitset<128> keys;
                    const auto states = statesOf(mod);
                    for (int state = 0; state < states.size(); ++state)
                        keys.set(static_cast<std::size_t>(states.firstKey + state));
                    return keys;
                }};
}

}  // namespace magda::articulation_modulator
